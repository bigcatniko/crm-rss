/*
 * LifeCRM - Dashboard Handler
 *
 * Main dashboard showing overview of all domains.
 * Thread Safety: Uses db_pool_acquire/release in multi-threaded mode.
 */

#include "handlers/dashboard.h"
#include "auth/middleware.h"
#include "render/html.h"
#include "util/log.h"
#include "db/crypto.h"

#include <stdlib.h>
#include <string.h>

/*
 * Database connection helper macros for thread-safe access.
 */
#if CRM_THREADING_ENABLED
#define DB_ACQUIRE(ctx, db_ptr) \
    Database *db_ptr = NULL; \
    CrmError _db_err = (ctx)->db_pool ? db_pool_acquire((ctx)->db_pool, &db_ptr) : CRM_OK; \
    if (_db_err != CRM_OK) return _db_err; \
    if (db_ptr == NULL) db_ptr = (ctx)->db

#define DB_RELEASE(ctx, db_ptr) \
    do { if ((ctx)->db_pool && db_ptr != (ctx)->db) db_pool_release((ctx)->db_pool, db_ptr); } while(0)
#else
#define DB_ACQUIRE(ctx, db_ptr) Database *db_ptr = (ctx)->db
#define DB_RELEASE(ctx, db_ptr) ((void)0)
#endif

/* Context for recent contacts callback */
typedef struct {
    HtmlBuilder *hb;
    int count;
} ContactsWidgetCtx;

/* Callback for rendering recent contact items */
static CrmError contacts_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ContactsWidgetCtx *ctx = (ContactsWidgetCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 3);

    /* Extract columns: id, name, email */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *name = col_values[1] ? col_values[1] : "";
    const char *email = col_values[2];

    /* NASA Rule 2: Fixed buffer for decrypted email */
    char email_decrypted[512];
    const char *email_to_render = email;

    /* Decrypt email if encryption is enabled */
    if (db_crypto_is_enabled() && email && *email) {
        size_t decrypted_len;
        CrmError decrypt_err = db_decrypt_field(email, strlen(email),
                                                email_decrypted, sizeof(email_decrypted),
                                                &decrypted_len);
        if (decrypt_err == CRM_OK) {
            email_to_render = email_decrypted;
        } else {
            log_warn("Failed to decrypt email for contact id=%ld, may be plaintext", (long)id);
            /* Keep original value (might be legacy plaintext) */
        }
    }

    /* Render clickable list item */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item\">\n"
        "  <a href=\"/contacts/%l\" hx-get=\"/contacts/%l\" hx-target=\"#main-content\">\n"
        "    <strong>%s</strong>\n",
        id, id, name));

    if (email_to_render && *email_to_render) {
        CRM_CHECK(html_writef(ctx->hb, "    <div class=\"text-sm text-muted\">%s</div>\n", email_to_render));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "  </a>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/* Dashboard widget: Recent contacts */
static CrmError render_recent_contacts(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    CRM_CHECK(html_card_start(hb, "Recent Contacts"));

    /* Query last 5 contacts ordered by updated_at */
    ContactsWidgetCtx ctx = { .hb = hb, .count = 0 };
    const char *sql = "SELECT id, name, email FROM contacts ORDER BY updated_at DESC LIMIT 5";
    CrmError err = db_query(db, sql, contacts_callback, &ctx);

    if (err != CRM_OK || ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No contacts yet", "/contacts/new", "Add Contact"));
    }

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* Context for active tasks callback */
typedef struct {
    HtmlBuilder *hb;
    int count;
} TasksWidgetCtx;

/* Callback for rendering active task items */
static CrmError tasks_callback(void *user_data, int col_count,
                                const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    TasksWidgetCtx *ctx = (TasksWidgetCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 3);

    /* Extract columns: id, title, project_name */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *project_name = col_values[2];

    /* Render task item with checkbox */
    CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"list-item\">\n  <label>\n"));

    CRM_CHECK(html_writef(ctx->hb,
        "    <input type=\"checkbox\" hx-post=\"/work/tasks/%l/toggle\" "
        "hx-target=\"closest .list-item\" hx-swap=\"outerHTML\">\n"
        "    %s\n",
        id, title));

    CRM_CHECK(html_write_raw(ctx->hb, "  </label>\n"));

    if (project_name && *project_name) {
        CRM_CHECK(html_writef(ctx->hb, "  <span class=\"text-sm text-muted\">%s</span>\n", project_name));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/* Dashboard widget: Active tasks */
static CrmError render_active_tasks(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    CRM_CHECK(html_card_start(hb, "Active Tasks"));

    /* Query pending tasks ordered by due date, then created date */
    TasksWidgetCtx ctx = { .hb = hb, .count = 0 };
    const char *sql =
        "SELECT t.id, t.title, p.name as project_name "
        "FROM tasks t "
        "LEFT JOIN projects p ON t.project_id = p.id "
        "WHERE t.done = 0 "
        "ORDER BY t.due_at ASC NULLS LAST, t.created_at DESC "
        "LIMIT 5";
    CrmError err = db_query(db, sql, tasks_callback, &ctx);

    if (err != CRM_OK || ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No active tasks", "/work/new", "Create Task"));
    }

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* Context for hobby activity callback */
typedef struct {
    HtmlBuilder *hb;
    int count;
} HobbiesWidgetCtx;

/* Callback for rendering hobby activity items */
static CrmError hobbies_callback(void *user_data, int col_count,
                                  const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    HobbiesWidgetCtx *ctx = (HobbiesWidgetCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 2);

    /* Extract columns: name, minutes */
    const char *name = col_values[0] ? col_values[0] : "";
    int minutes = col_values[1] ? atoi(col_values[1]) : 0;

    /* Calculate hours and remaining minutes */
    int hours = minutes / 60;
    int mins = minutes % 60;

    /* Render hobby activity item */
    CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"list-item\">\n  <div>\n"));
    CRM_CHECK(html_writef(ctx->hb, "    <strong>%s</strong>\n", name));
    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n  <div class=\"text-sm\">\n"));

    if (hours > 0) {
        CRM_CHECK(html_writef(ctx->hb, "    %dh %dm\n", hours, mins));
    } else {
        CRM_CHECK(html_writef(ctx->hb, "    %dm\n", mins));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/* Dashboard widget: Recent hobby activity */
static CrmError render_hobby_activity(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    CRM_CHECK(html_card_start(hb, "Hobby Activity"));

    /* Query this week's hobby activity (week starting Sunday) */
    HobbiesWidgetCtx ctx = { .hb = hb, .count = 0 };
    const char *sql =
        "SELECT h.name, SUM(hl.duration_minutes) as minutes "
        "FROM hobby_logs hl "
        "JOIN hobbies h ON hl.hobby_id = h.id "
        "WHERE hl.logged_at >= strftime('%s', 'now', 'weekday 0', '-7 days') "
        "GROUP BY h.id "
        "ORDER BY minutes DESC "
        "LIMIT 5";
    CrmError err = db_query(db, sql, hobbies_callback, &ctx);

    if (err != CRM_OK || ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No activity logged", "/hobbies", "Track Hobbies"));
    }

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* Context for unread feeds callback */
typedef struct {
    HtmlBuilder *hb;
    int count;
} FeedsWidgetCtx;

/* Callback for rendering unread feed items */
static CrmError feeds_callback(void *user_data, int col_count,
                                const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    FeedsWidgetCtx *ctx = (FeedsWidgetCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 3);

    /* Extract columns: id, title, feed_title */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *feed_title = col_values[2];

    /* Render clickable feed item */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item\">\n"
        "  <a href=\"/feeds/items/%l\" hx-get=\"/feeds/items/%l\" hx-target=\"#main-content\">\n"
        "    <strong>%s</strong>\n",
        id, id, title));

    if (feed_title && *feed_title) {
        CRM_CHECK(html_writef(ctx->hb, "    <div class=\"text-sm text-muted\">%s</div>\n", feed_title));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "  </a>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/* Dashboard widget: Unread feed items */
static CrmError render_unread_feeds(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    CRM_CHECK(html_card_start(hb, "Unread Articles"));

    /* Query recent unread feed items */
    FeedsWidgetCtx ctx = { .hb = hb, .count = 0 };
    const char *sql =
        "SELECT fi.id, fi.title, f.title as feed_title "
        "FROM feed_items fi "
        "JOIN feeds f ON fi.feed_id = f.id "
        "WHERE fi.read = 0 "
        "ORDER BY fi.published_at DESC "
        "LIMIT 5";
    CrmError err = db_query(db, sql, feeds_callback, &ctx);

    if (err != CRM_OK || ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No unread articles", "/feeds", "Manage Feeds"));
    }

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* Helper: Render all dashboard widgets */
static CrmError render_dashboard_widgets(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(render_recent_contacts(hb, db));
    CRM_CHECK(render_active_tasks(hb, db));
    CRM_CHECK(render_hobby_activity(hb, db));
    CRM_CHECK(render_unread_feeds(hb, db));

    return CRM_OK;
}

/* Helper: Initialize HTML builder for dashboard */
static CrmError init_dashboard_html(HtmlBuilder *hb, const HttpRequest *req,
                                    HttpResponse *resp, DashboardCtx *ctx)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);

    CRM_CHECK(html_builder_init(hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(hb, "Dashboard", "/"));
    }

    CRM_CHECK(html_write_raw(hb, "<h1>Dashboard</h1>\n"));
    CRM_CHECK(html_write_raw(hb, "<div class=\"grid grid-2\">\n"));

    return CRM_OK;
}

CrmError handler_dashboard(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    DashboardCtx *ctx = (DashboardCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError err = init_dashboard_html(&hb, req, resp, ctx);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    err = render_dashboard_widgets(&hb, db);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    err = html_write_raw(&hb, "</div>\n");
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    DB_RELEASE(ctx, db);

    CRM_CHECK(html_send(resp, &hb));

    return CRM_OK;
}

CrmError dashboard_register_routes(HttpServer *server, DashboardCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);

    HttpRoute route = {
        .method = HTTP_GET,
        .pattern = "/",
        .handler = handler_dashboard,
        .user_data = ctx
    };

    CRM_CHECK(http_server_add_route(server, &route));

    return CRM_OK;
}
