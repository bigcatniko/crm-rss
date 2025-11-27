
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <stdbool.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>

#include "config.h"
#include "core/error.h"
#include "core/arena.h"
#include "core/session.h"
#include "core/thread.h"
#include "db/sqlite.h"
#include "db/pool.h"
#include "db/migrations.h"
#include "http/server.h"
#include "http/ratelimit.h"
#include "handlers/dashboard.h"
#include "handlers/contacts.h"
#include "handlers/work.h"
#include "handlers/hobbies.h"
#include "handlers/feeds.h"
#include "handlers/static.h"
#include "handlers/auth.h"
#include "handlers/health.h"
#include "render/html.h"
#include "util/log.h"
#include "util/string.h"
#include "db/crypto.h"
#include "feeds/feed_scheduler.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define CRM_PATH_MAX 4096

static volatile sig_atomic_t g_shutdown_requested = 0;
static uint8_t g_arena_storage[CRM_GLOBAL_ARENA_SIZE];
static Arena g_arena;
static RateLimiter *g_rate_limiter = NULL;

static char g_resolved_db_path[CRM_PATH_MAX];
static char g_resolved_static_dir[CRM_PATH_MAX];
static char g_resolved_sql_schema_path[CRM_PATH_MAX];
static char g_resolved_sql_migrations_dir[CRM_PATH_MAX];

#if CRM_THREADING_ENABLED
static DbPool g_db_pool;
static WorkQueue g_work_queue;
static ThreadPool g_thread_pool;
static HttpServer *g_server_for_workers = NULL;

static void worker_process_connection(WorkItem *item, void *context)
{
    (void)context;
    CRM_ASSERT(item != NULL);

    HttpServer *server = (HttpServer *)item->user_data;
    CRM_ASSERT(server != NULL);

    http_server_handle_connection(server, item->client_fd);
}
#endif

static void signal_handler(int signum)
{
    (void)signum;
    g_shutdown_requested = 1;
}

static CrmError resolve_path(const char *relative_path, char *out_buf, size_t buf_size)
{
    CRM_ASSERT(relative_path != NULL);
    CRM_ASSERT(out_buf != NULL);
    CRM_ASSERT(buf_size > 0);


    if (relative_path[0] == '/') {
        size_t path_len = strlen(relative_path);
        if (path_len >= buf_size) {
            return CRM_ERR_OVERFLOW;
        }
        strncpy(out_buf, relative_path, buf_size - 1);
        out_buf[buf_size - 1] = '\0';
        return CRM_OK;
    }


    if (getcwd(out_buf, buf_size) == NULL) {
        return CRM_ERR_IO_FAILED;
    }

    size_t cwd_len = strlen(out_buf);
    size_t rel_len = strlen(relative_path);


    if (cwd_len + 1 + rel_len >= buf_size) {
        return CRM_ERR_OVERFLOW;
    }


    out_buf[cwd_len] = '/';
    strcpy(out_buf + cwd_len + 1, relative_path);

    return CRM_OK;
}

static CrmError path_exists(const char *path, bool *is_dir)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(path[0] != '\0');

    struct stat st;
    if (stat(path, &st) != 0) {
        return CRM_ERR_NOT_FOUND;
    }

    if (is_dir != NULL) {
        *is_dir = S_ISDIR(st.st_mode);
    }

    return CRM_OK;
}

static CrmError validate_directory(const char *path, const char *description)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(description != NULL);

    bool is_dir = false;
    CrmError err = path_exists(path, &is_dir);
    if (err != CRM_OK) {
        log_error("%s not found: %s", description, path);
        log_error("Create it or run from correct working directory");
        return CRM_ERR_NOT_FOUND;
    }
    if (!is_dir) {
        log_error("%s is not a directory: %s", description, path);
        return CRM_ERR_INVALID_ARG;
    }
    return CRM_OK;
}

static CrmError validate_file(const char *path, const char *description)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(description != NULL);

    bool is_dir = false;
    CrmError err = path_exists(path, &is_dir);
    if (err != CRM_OK) {
        log_error("%s not found: %s", description, path);
        log_error("Create it or run from correct working directory");
        return CRM_ERR_NOT_FOUND;
    }
    if (is_dir) {
        log_error("%s is a directory, not a file: %s", description, path);
        return CRM_ERR_INVALID_ARG;
    }
    return CRM_OK;
}

static CrmError resolve_config_paths(const char *db_path)
{
    CRM_ASSERT(db_path != NULL);

    CrmError err;


    err = resolve_path(db_path, g_resolved_db_path, sizeof(g_resolved_db_path));
    if (err != CRM_OK) {
        log_error("Failed to resolve database path: %s", db_path);
        return err;
    }


    err = resolve_path(CRM_STATIC_DIR, g_resolved_static_dir, sizeof(g_resolved_static_dir));
    if (err != CRM_OK) {
        log_error("Failed to resolve static directory path: %s", CRM_STATIC_DIR);
        return err;
    }


    err = resolve_path("sql/schema.sql", g_resolved_sql_schema_path,
                       sizeof(g_resolved_sql_schema_path));
    if (err != CRM_OK) {
        log_error("Failed to resolve SQL schema path: sql/schema.sql");
        return err;
    }


    err = resolve_path("sql/migrations", g_resolved_sql_migrations_dir,
                       sizeof(g_resolved_sql_migrations_dir));
    if (err != CRM_OK) {
        log_error("Failed to resolve SQL migrations directory: sql/migrations");
        return err;
    }


    log_info("=== Resolved Configuration Paths ===");
    log_info("  Database:        %s", g_resolved_db_path);
    log_info("  Static files:    %s", g_resolved_static_dir);
    log_info("  SQL schema:      %s", g_resolved_sql_schema_path);
    log_info("  SQL migrations:  %s", g_resolved_sql_migrations_dir);


    CRM_CHECK(validate_directory(g_resolved_static_dir, "Static directory"));
    CRM_CHECK(validate_file(g_resolved_sql_schema_path, "SQL schema file"));
    CRM_CHECK(validate_directory(g_resolved_sql_migrations_dir, "SQL migrations directory"));


    err = path_exists(g_resolved_db_path, NULL);
    if (err == CRM_OK) {
        log_info("  Database exists: yes");
    } else {
        log_info("  Database exists: no (will be created)");
    }

    log_info("====================================");

    return CRM_OK;
}

static void print_usage(const char *prog_name)
{
    CRM_ASSERT(prog_name != NULL);

    printf("LifeCRM - Personal Life Management System\n\n");
    printf("Usage: %s [OPTIONS]\n\n", prog_name);
    printf("Options:\n");
    printf("  -p, --port PORT       Listen port (default: %d)\n", CRM_DEFAULT_PORT);
    printf("  -d, --db PATH         Database path (default: %s)\n", CRM_DB_PATH);
#if CRM_THREADING_ENABLED
    printf("  -t, --threads N       Worker threads (1-%d, default: %d)\n",
           CRM_THREAD_COUNT, CRM_THREAD_COUNT);
    printf("  --single-threaded     Disable threading (run in single-thread mode)\n");
#endif
    printf("  -h, --help            Show this help\n");
    printf("  -v, --version         Show version\n");
}

static CrmError parse_args(int argc, char **argv, int *out_port, const char **out_db_path,
                           int *out_thread_count, bool *out_single_threaded)
{
    CRM_ASSERT(argv != NULL);
    CRM_ASSERT(out_port != NULL);
    CRM_ASSERT(out_db_path != NULL);
    CRM_ASSERT(out_thread_count != NULL);
    CRM_ASSERT(out_single_threaded != NULL);

    *out_port = CRM_DEFAULT_PORT;
    *out_db_path = CRM_DB_PATH;
    *out_thread_count = CRM_THREAD_COUNT;
    *out_single_threaded = false;


    for (int i = 1; i < argc && i < 100; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            exit(0);
        }
        else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("LifeCRM version 0.1.0\n");
            exit(0);
        }
        else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) && i + 1 < argc) {
            CrmError parse_err = str_parse_int(argv[++i], out_port);
            if (parse_err != CRM_OK || *out_port <= 0 || *out_port > 65535) {
                fprintf(stderr, "Invalid port: %s\n", argv[i]);
                return CRM_ERR_INVALID_ARG;
            }
        }
        else if ((strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--db") == 0) && i + 1 < argc) {
            *out_db_path = argv[++i];
        }
#if CRM_THREADING_ENABLED
        else if ((strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--threads") == 0) && i + 1 < argc) {
            CrmError parse_err = str_parse_int(argv[++i], out_thread_count);
            if (parse_err != CRM_OK || *out_thread_count < 1 || *out_thread_count > CRM_THREAD_COUNT) {
                fprintf(stderr, "Invalid thread count: %s (must be 1-%d)\n", argv[i], CRM_THREAD_COUNT);
                return CRM_ERR_INVALID_ARG;
            }
        }
        else if (strcmp(argv[i], "--single-threaded") == 0) {
            *out_single_threaded = true;
        }
#endif
        else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return CRM_ERR_INVALID_ARG;
        }
    }

    return CRM_OK;
}

static CrmError init_global_arena(void)
{
    CRM_CHECK(arena_init(&g_arena, g_arena_storage, sizeof(g_arena_storage)));
    return CRM_OK;
}

static CrmError init_database(Database **out_db)
{
    CRM_CHECK_NULL(out_db);


    CRM_ASSERT(g_resolved_db_path[0] != '\0');


    CRM_CHECK(db_open(g_resolved_db_path, out_db));


    int needs_init = 0;
    int needs_migration = 0;
    CRM_CHECK(migrations_check(*out_db, &needs_init, &needs_migration));

    if (needs_init) {
        log_info("Initializing database schema...");
        CRM_ASSERT(g_resolved_sql_schema_path[0] != '\0');
        CRM_CHECK(migrations_init_schema(*out_db, g_resolved_sql_schema_path));
    }


    log_info("Checking for database migrations...");
    CRM_ASSERT(g_resolved_sql_migrations_dir[0] != '\0');
    CRM_CHECK(migrations_run(*out_db, g_resolved_sql_migrations_dir));

    CRM_ASSERT(*out_db != NULL);
    return CRM_OK;
}

#if CRM_THREADING_ENABLED
static CrmError init_threading(HttpServer *server, int thread_count)
{
    CRM_CHECK_NULL(server);
    CRM_ASSERT(thread_count >= 1 && thread_count <= CRM_THREAD_COUNT);
    CRM_ASSERT(g_resolved_db_path[0] != '\0');

    log_info("Initializing multi-threaded infrastructure...");
    log_info("  Workers: %d, DB Pool: %d, Queue Size: %d",
             thread_count, CRM_DB_POOL_SIZE, CRM_WORK_QUEUE_SIZE);


    CRM_CHECK(db_pool_init(&g_db_pool, g_resolved_db_path, CRM_DB_POOL_SIZE));


    CRM_CHECK(work_queue_init(&g_work_queue));


    http_server_set_work_queue(server, &g_work_queue);
    g_server_for_workers = server;


    CRM_CHECK(thread_pool_create(&g_thread_pool, &g_work_queue,
                                  worker_process_connection, server));

    log_info("Threading infrastructure ready");
    return CRM_OK;
}

static void shutdown_threading(void)
{
    log_info("Shutting down threading infrastructure...");


    thread_pool_destroy(&g_thread_pool);


    work_queue_destroy(&g_work_queue);


    db_pool_destroy(&g_db_pool);

    log_info("Threading infrastructure shutdown complete");
}
#endif

static DashboardCtx *g_dashboard_ctx = NULL;
static ContactsCtx *g_contacts_ctx = NULL;
static WorkCtx *g_work_ctx = NULL;
static HobbiesCtx *g_hobbies_ctx = NULL;
static FeedsCtx *g_feeds_ctx = NULL;
static AuthCtx *g_auth_ctx = NULL;

static CrmError alloc_handler_contexts(DashboardCtx **dashboard_ctx,
                                       ContactsCtx **contacts_ctx,
                                       WorkCtx **work_ctx,
                                       HobbiesCtx **hobbies_ctx,
                                       FeedsCtx **feeds_ctx,
                                       AuthCtx **auth_ctx)
{
    CRM_ASSERT(dashboard_ctx != NULL);
    CRM_ASSERT(contacts_ctx != NULL);

    *dashboard_ctx = ARENA_ALLOC(&g_arena, DashboardCtx);
    *contacts_ctx = ARENA_ALLOC(&g_arena, ContactsCtx);
    *work_ctx = ARENA_ALLOC(&g_arena, WorkCtx);
    *hobbies_ctx = ARENA_ALLOC(&g_arena, HobbiesCtx);
    *feeds_ctx = ARENA_ALLOC(&g_arena, FeedsCtx);
    *auth_ctx = ARENA_ALLOC(&g_arena, AuthCtx);

    if (!*dashboard_ctx || !*contacts_ctx || !*work_ctx || !*hobbies_ctx ||
        !*feeds_ctx || !*auth_ctx) {
        return CRM_ERR_ALLOC_FAILED;
    }

    return CRM_OK;
}

static CrmError init_handler_contexts(Database *db,
                                      DashboardCtx *dashboard_ctx,
                                      ContactsCtx *contacts_ctx,
                                      WorkCtx *work_ctx,
                                      HobbiesCtx *hobbies_ctx,
                                      FeedsCtx *feeds_ctx,
                                      AuthCtx *auth_ctx)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(dashboard_ctx != NULL);

    dashboard_ctx->db = db;
    contacts_ctx->db = db;
    work_ctx->db = db;
    hobbies_ctx->db = db;
    feeds_ctx->db = db;
    auth_ctx->db = db;

    dashboard_ctx->session_store = NULL;
    contacts_ctx->session_store = NULL;
    work_ctx->session_store = NULL;
    hobbies_ctx->session_store = NULL;
    feeds_ctx->session_store = NULL;
    auth_ctx->session_store = NULL;
    auth_ctx->auth_limiter = NULL;

    CRM_CHECK(auth_init_rate_limiter(auth_ctx));

    g_auth_ctx = auth_ctx;
    g_dashboard_ctx = dashboard_ctx;
    g_contacts_ctx = contacts_ctx;
    g_work_ctx = work_ctx;
    g_hobbies_ctx = hobbies_ctx;
    g_feeds_ctx = feeds_ctx;

#if CRM_THREADING_ENABLED
    dashboard_ctx->db_pool = NULL;
    contacts_ctx->db_pool = NULL;
    work_ctx->db_pool = NULL;
    hobbies_ctx->db_pool = NULL;
    feeds_ctx->db_pool = NULL;
#endif

    return CRM_OK;
}

static CrmError register_routes(HttpServer *server, Database *db)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(db);

    DashboardCtx *dashboard_ctx = NULL;
    ContactsCtx *contacts_ctx = NULL;
    WorkCtx *work_ctx = NULL;
    HobbiesCtx *hobbies_ctx = NULL;
    FeedsCtx *feeds_ctx = NULL;
    AuthCtx *auth_ctx = NULL;

    CRM_CHECK(alloc_handler_contexts(&dashboard_ctx, &contacts_ctx, &work_ctx,
                                     &hobbies_ctx, &feeds_ctx, &auth_ctx));

    CRM_CHECK(init_handler_contexts(db, dashboard_ctx, contacts_ctx, work_ctx,
                                    hobbies_ctx, feeds_ctx, auth_ctx));

    CRM_CHECK(health_register_routes(server));
    CRM_CHECK(dashboard_register_routes(server, dashboard_ctx));
    CRM_CHECK(contacts_register_routes(server, contacts_ctx));
    CRM_CHECK(work_register_routes(server, work_ctx));
    CRM_CHECK(hobbies_register_routes(server, hobbies_ctx));
    CRM_CHECK(feeds_register_routes(server, feeds_ctx));
    CRM_CHECK(auth_register_routes(server, auth_ctx));

    CRM_ASSERT(g_resolved_static_dir[0] != '\0');
    CRM_CHECK(static_register_routes(server, g_resolved_static_dir));

    return CRM_OK;
}

#if CRM_THREADING_ENABLED
static void set_handler_db_pools(DbPool *pool)
{
    CRM_ASSERT(pool != NULL);
    if (g_dashboard_ctx) g_dashboard_ctx->db_pool = pool;
    if (g_contacts_ctx) g_contacts_ctx->db_pool = pool;
    if (g_work_ctx) g_work_ctx->db_pool = pool;
    if (g_hobbies_ctx) g_hobbies_ctx->db_pool = pool;
    if (g_feeds_ctx) g_feeds_ctx->db_pool = pool;
}
#endif

static CrmError parse_cli_args(int argc, char **argv, int *out_port,
                               const char **out_db_path, int *out_thread_count,
                               bool *out_single_threaded)
{
    CRM_ASSERT(argv != NULL);
    CRM_ASSERT(out_port != NULL);
    CRM_ASSERT(out_db_path != NULL);
    CRM_ASSERT(out_thread_count != NULL);
    CRM_ASSERT(out_single_threaded != NULL);


    log_init(LOG_INFO);


    CrmError err = parse_args(argc, argv, out_port, out_db_path,
                             out_thread_count, out_single_threaded);
    if (err != CRM_OK) {
        return err;
    }


    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    return CRM_OK;
}

static void log_startup_info(int port, int thread_count, bool single_threaded)
{
    CRM_ASSERT(port > 0);
    CRM_ASSERT(thread_count >= 0);

    log_info("LifeCRM starting on port %d", port);
    log_info("Global arena: %zu MB allocated", sizeof(g_arena_storage) / (1024 * 1024));
#if CRM_THREADING_ENABLED
    if (single_threaded) {
        log_info("Threading mode: DISABLED (--single-threaded)");
    } else {
        log_info("Threading mode: ENABLED (%d workers)", thread_count);
    }
#else
    (void)single_threaded;
    (void)thread_count;
    log_info("Threading mode: DISABLED (single-threaded build)");
#endif
}

static CrmError init_encryption(Database *db)
{
    CRM_ASSERT(db != NULL);

    const char *db_password = getenv("LIFECRM_DB_KEY");
    if (db_password != NULL && *db_password != '\0') {
        CRM_CHECK(db_crypto_init(db_password));
        log_info("Database field-level encryption enabled");
    } else {
        log_info("Database encryption disabled (no LIFECRM_DB_KEY set)");
    }

    return CRM_OK;
}

static CrmError init_server_and_sessions(Database *db, HttpServer **out_server)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(out_server != NULL);

    CRM_CHECK(http_server_create(&g_arena, out_server));

    CRM_CHECK(http_server_init_sessions(*out_server, db));

    return CRM_OK;
}

static CrmError init_rate_limiter(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    CRM_CHECK(ratelimit_create(&g_rate_limiter,
                              CRM_RATELIMIT_REQUESTS_PER_SEC,
                              CRM_RATELIMIT_BURST_SIZE,
                              CRM_RATELIMIT_MAX_CLIENTS));

    http_server_set_rate_limiter(server, g_rate_limiter);

    return CRM_OK;
}

static CrmError init_subsystems(const char *db_path, int port, int thread_count,
                                bool single_threaded, Database **out_db,
                                HttpServer **out_server)
{
    CRM_CHECK_NULL(db_path);
    CRM_CHECK_NULL(out_db);
    CRM_CHECK_NULL(out_server);

    CrmError err = init_global_arena();
    if (err != CRM_OK) {
        log_error("Failed to initialize memory arena");
        return err;
    }

    log_startup_info(port, thread_count, single_threaded);

    err = resolve_config_paths(db_path);
    if (err != CRM_OK) {
        log_error("Failed to resolve configuration paths");
        return err;
    }

    err = init_database(out_db);
    if (err != CRM_OK) {
        log_error("Failed to initialize database");
        return err;
    }

    err = init_encryption(*out_db);
    if (err != CRM_OK) {
        log_error("Failed to initialize database encryption");
        db_close(*out_db);
        *out_db = NULL;
        return err;
    }

    err = init_server_and_sessions(*out_db, out_server);
    if (err != CRM_OK) {
        log_error("Failed to create HTTP server or sessions");
        db_close(*out_db);
        *out_db = NULL;
        return err;
    }

    err = init_rate_limiter(*out_server);
    if (err != CRM_OK) {
        log_error("Failed to create rate limiter");
        db_close(*out_db);
        *out_db = NULL;
        return err;
    }

    return CRM_OK;
}

static CrmError setup_routes(HttpServer *server, Database *db,
                             int thread_count, bool single_threaded)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(db);


    CrmError err = register_routes(server, db);
    if (err != CRM_OK) {
        log_error("Failed to register routes");
        return err;
    }


    SessionStore *session_store = http_server_get_session_store(server);
    if (g_dashboard_ctx) g_dashboard_ctx->session_store = session_store;
    if (g_contacts_ctx) g_contacts_ctx->session_store = session_store;
    if (g_work_ctx) g_work_ctx->session_store = session_store;
    if (g_hobbies_ctx) g_hobbies_ctx->session_store = session_store;
    if (g_feeds_ctx) g_feeds_ctx->session_store = session_store;
    if (g_auth_ctx) g_auth_ctx->session_store = session_store;

#if CRM_THREADING_ENABLED

    if (!single_threaded) {
        err = init_threading(server, thread_count);
        if (err != CRM_OK) {
            log_error("Failed to initialize threading");
            return err;
        }


        set_handler_db_pools(&g_db_pool);
    }
#else
    (void)thread_count;
    (void)single_threaded;
#endif


    Scheduler *sched = scheduler_get_global();
    err = feed_scheduler_init(db, sched, CRM_FEED_CHECK_INTERVAL_MS);
    if (err != CRM_OK) {
        log_warn("Feed scheduler init failed (feeds won't auto-refresh): %d", err);
    } else {
#if CRM_THREADING_ENABLED
        feed_scheduler_set_db_pool(&g_db_pool);
#endif
        err = feed_scheduler_start();
        if (err != CRM_OK) {
            log_warn("Feed scheduler start failed: %d", err);
        } else {
            log_info("Feed auto-refresh scheduler started");
        }
    }

    return CRM_OK;
}

static CrmError run_server(HttpServer *server, int port)
{
    CRM_CHECK_NULL(server);


    CrmError err = http_server_listen(server, port);
    if (err != CRM_OK) {
        log_error("Failed to start server");
        return err;
    }

    log_info("Server ready at http://localhost:%d", port);
    log_info("Press Ctrl+C to stop.");


    SessionStore *session_store = http_server_get_session_store(server);
    int cleanup_counter = 0;


    int iteration_count = 0;
    while (!g_shutdown_requested && iteration_count < INT32_MAX) {
        err = http_server_poll(server, 1000);
        if (err != CRM_OK && err != CRM_ERR_TIMEOUT) {
            log_warn("Poll error: %s", crm_error_str(err));
        }


        cleanup_counter++;
        if (cleanup_counter >= CRM_SESSION_CLEANUP_INTERVAL_S && session_store != NULL) {
            int removed = session_cleanup_expired(session_store, CRM_SESSION_TIMEOUT_MS);
            if (removed > 0) {
                log_debug("Cleaned up %d expired sessions", removed);
            }
            cleanup_counter = 0;
        }

        iteration_count++;
    }

    log_info("Shutting down...");
    return CRM_OK;
}

static void cleanup_resources(HttpServer *server, Database *db, bool single_threaded)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(db != NULL);


    (void)feed_scheduler_stop();

    http_server_stop(server);

#if CRM_THREADING_ENABLED
    if (!single_threaded) {
        shutdown_threading();
    }
#else
    (void)single_threaded;
#endif

    db_close(db);


    ratelimit_destroy(g_rate_limiter);
    g_rate_limiter = NULL;


    db_crypto_shutdown();

    log_info("Goodbye!");
}

int main(int argc, char **argv)
{
    int port = 0;
    const char *db_path = NULL;
    int thread_count = CRM_THREAD_COUNT;
    bool single_threaded = false;
    Database *db = NULL;
    HttpServer *server = NULL;
    CrmError err;


    err = parse_cli_args(argc, argv, &port, &db_path, &thread_count, &single_threaded);
    if (err != CRM_OK) {
        return 1;
    }


    err = init_subsystems(db_path, port, thread_count, single_threaded, &db, &server);
    if (err != CRM_OK) {
        return 1;
    }


    err = setup_routes(server, db, thread_count, single_threaded);
    if (err != CRM_OK) {
        db_close(db);
        return 1;
    }


    err = run_server(server, port);
    if (err != CRM_OK) {
        cleanup_resources(server, db, single_threaded);
        return 1;
    }


    cleanup_resources(server, db, single_threaded);

    return 0;
}
