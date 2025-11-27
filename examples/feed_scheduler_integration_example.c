/*
 * Example: Feed Scheduler Integration into main.c
 *
 * This file demonstrates how to integrate the feed auto-refresh scheduler
 * into the LifeCRM main.c file. It shows the key changes needed.
 *
 * DO NOT COMPILE THIS FILE DIRECTLY - it's for reference only.
 */

#include "config.h"
#include "core/error.h"
#include "core/scheduler.h"     /* ADD THIS */
#include "feeds/feed_scheduler.h"  /* ADD THIS */
#include "db/sqlite.h"
#include "http/server.h"
#include "util/log.h"

/* ========================================================================
 * STEP 1: Add global scheduler instance
 * ======================================================================== */

/* After line 42 in main.c (after g_rate_limiter declaration): */
static RateLimiter *g_rate_limiter = NULL;
static Scheduler g_global_scheduler;  /* ADD THIS LINE */


/* ========================================================================
 * STEP 2: Initialize scheduler in init_subsystems()
 * ======================================================================== */

static CrmError init_subsystems(const char *db_path, int port, int thread_count,
                                bool single_threaded, Database **out_db,
                                HttpServer **out_server)
{
    /* ... existing initialization code ... */

    /* Set rate limiter on server */
    http_server_set_rate_limiter(*out_server, g_rate_limiter);

    /* ADD THIS BLOCK - Initialize global scheduler */
    err = scheduler_init(&g_global_scheduler);
    if (err != CRM_OK) {
        log_error("Failed to initialize scheduler");
        ratelimit_destroy(g_rate_limiter);
        g_rate_limiter = NULL;
        db_close(*out_db);
        *out_db = NULL;
        return err;
    }
    log_info("Background scheduler initialized");

    return CRM_OK;
}


/* ========================================================================
 * STEP 3: Initialize feed scheduler in setup_routes()
 * ======================================================================== */

static CrmError setup_routes(HttpServer *server, Database *db, const char *db_path,
                             int thread_count, bool single_threaded)
{
    /* ... existing route setup code ... */

#if CRM_THREADING_ENABLED
    /* Initialize threading infrastructure (after server created) */
    if (!single_threaded) {
        err = init_threading(db_path, server, thread_count);
        if (err != CRM_OK) {
            log_error("Failed to initialize threading");
            return err;
        }
        set_handler_db_pools(&g_db_pool);
    }
#endif

    /* ADD THIS BLOCK - Initialize feed scheduler */
    err = feed_scheduler_init(db, &g_global_scheduler, 60000);  /* 60 second checks */
    if (err != CRM_OK) {
        log_error("Failed to initialize feed scheduler");
        return err;
    }
    log_info("Feed auto-refresh scheduler initialized");

    return CRM_OK;
}


/* ========================================================================
 * STEP 4: Start scheduler in run_server()
 * ======================================================================== */

static CrmError run_server(HttpServer *server, int port)
{
    CRM_CHECK_NULL(server);

    /* Start listening */
    CrmError err = http_server_listen(server, port);
    if (err != CRM_OK) {
        log_error("Failed to start server");
        return err;
    }

    log_info("Server ready at http://localhost:%d", port);

    /* ADD THIS BLOCK - Start background scheduler */
    err = scheduler_start(&g_global_scheduler);
    if (err != CRM_OK) {
        log_error("Failed to start background scheduler");
        return err;
    }
    log_info("Background scheduler started");

    /* ADD THIS BLOCK - Start feed auto-refresh */
    err = feed_scheduler_start();
    if (err != CRM_OK) {
        log_warn("Failed to start feed auto-refresh (non-fatal): error %d", err);
    } else {
        log_info("Feed auto-refresh started");
    }

    log_info("Press Ctrl+C to stop.");

    /* ... existing event loop code ... */

    return CRM_OK;
}


/* ========================================================================
 * STEP 5: Stop schedulers in cleanup_resources()
 * ======================================================================== */

static void cleanup_resources(HttpServer *server, Database *db, bool single_threaded)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(db != NULL);

    log_info("Shutting down...");

    /* ADD THIS BLOCK - Stop feed scheduler */
    if (feed_scheduler_is_running()) {
        (void)feed_scheduler_stop();
        log_info("Feed scheduler stopped");
    }

    /* ADD THIS BLOCK - Stop background scheduler */
    (void)scheduler_stop(&g_global_scheduler);
    scheduler_cleanup(&g_global_scheduler);
    log_info("Background scheduler stopped");

    /* Existing cleanup code */
    http_server_stop(server);

#if CRM_THREADING_ENABLED
    if (!single_threaded) {
        shutdown_threading();
    }
#endif

    db_close(db);

    /* Destroy rate limiter */
    ratelimit_destroy(g_rate_limiter);
    g_rate_limiter = NULL;

    /* Securely wipe encryption keys from memory */
    db_crypto_shutdown();

    log_info("Goodbye!");
}


/* ========================================================================
 * Example Usage: Manual Refresh
 * ======================================================================== */

void example_manual_refresh(void)
{
    /* Trigger immediate refresh of all due feeds */
    CrmError err = feed_scheduler_refresh_now();
    if (err == CRM_OK) {
        log_info("Manual feed refresh completed");
    } else {
        log_error("Manual feed refresh failed: error %d", err);
    }
}


/* ========================================================================
 * Example Usage: Check Status
 * ======================================================================== */

void example_check_status(void)
{
    if (feed_scheduler_is_running()) {
        log_info("Feed scheduler is RUNNING");
    } else {
        log_info("Feed scheduler is STOPPED");
    }
}


/* ========================================================================
 * Configuration Examples
 * ======================================================================== */

/*
 * Adjust check interval:
 *   - 30000 ms  (30 seconds) - More responsive
 *   - 60000 ms  (1 minute)   - Recommended default
 *   - 300000 ms (5 minutes)  - Lower overhead
 */

/*
 * Per-feed intervals via SQL:
 *
 *   UPDATE feeds SET fetch_interval_seconds = 1800 WHERE id = 1;  -- 30 min
 *   UPDATE feeds SET fetch_interval_seconds = 3600 WHERE id = 2;  -- 1 hour
 *   UPDATE feeds SET fetch_interval_seconds = 86400 WHERE id = 3; -- 24 hours
 */

/*
 * Force immediate refresh via SQL:
 *
 *   UPDATE feeds SET last_fetched_at = NULL WHERE id = 1;
 */
