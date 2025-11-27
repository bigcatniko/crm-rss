#ifndef CRM_FEED_SCHEDULER_H
#define CRM_FEED_SCHEDULER_H

/*
 * LifeCRM - RSS Feed Auto-Refresh Scheduler
 *
 * Automatically fetches RSS feeds based on their fetch_interval_seconds.
 * Integrates with core/scheduler.c for background task execution.
 *
 * Usage:
 *   1. Call feed_scheduler_init() during server startup
 *   2. Call feed_scheduler_start() to begin automatic refreshes
 *   3. Call feed_scheduler_stop() on shutdown (optional, for cleanup)
 *
 * The scheduler periodically (default: every minute) checks the feeds table
 * for feeds that are due for refresh based on:
 *   - last_fetched_at IS NULL (never fetched), OR
 *   - (current_time - last_fetched_at) >= fetch_interval_seconds
 *
 * Complies with NASA Power of Ten Rules:
 *   - No recursion
 *   - Fixed loop bounds
 *   - No dynamic allocation after init
 *   - Functions under 60 lines
 *   - High assertion density
 */

#include "core/error.h"
#include "core/scheduler.h"
#include "db/sqlite.h"
#include "config.h"
#include <stdint.h>

#if CRM_THREADING_ENABLED
#include "db/pool.h"
#endif

CrmError feed_scheduler_init(Database *db, Scheduler *scheduler,
                             uint32_t check_interval_ms);

#if CRM_THREADING_ENABLED
void feed_scheduler_set_db_pool(DbPool *db_pool);
#endif

/*
 * Start automatic feed refresh scheduler.
 *
 * Schedules a repeating job that checks for due feeds and refreshes them.
 * Safe to call multiple times (returns error if already running).
 *
 * @return CRM_OK on success
 *         CRM_ERR_INVALID_ARG if already running
 *
 * @pre feed_scheduler_init() called successfully
 * @post Background job scheduled, feeds will refresh automatically
 */
CrmError feed_scheduler_start(void);

/*
 * Stop automatic feed refresh scheduler.
 *
 * Cancels the scheduled refresh job. Safe to call even if not running.
 *
 * @return CRM_OK on success
 *
 * @post Background job cancelled, no automatic refreshes
 */
CrmError feed_scheduler_stop(void);

/*
 * Trigger immediate refresh of all due feeds.
 *
 * Bypasses the scheduler timer and immediately checks/refreshes due feeds.
 * Useful for manual refresh or testing.
 *
 * @return CRM_OK on success
 *
 * @pre feed_scheduler_init() called successfully
 */
CrmError feed_scheduler_refresh_now(void);

/*
 * Check if feed scheduler is currently running.
 *
 * @return 1 if running, 0 if stopped
 */
int feed_scheduler_is_running(void);

#endif /* CRM_FEED_SCHEDULER_H */
