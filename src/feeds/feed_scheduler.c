
#include "feeds/feed_scheduler.h"
#include "core/error.h"
#include "core/scheduler.h"
#include "core/arena.h"
#include "db/sqlite.h"
#include "http/http_client.h"
#include "feeds/rss_parser.h"
#include "util/log.h"
#include "config.h"

#if CRM_THREADING_ENABLED
#include "db/pool.h"
#endif

#include <time.h>
#include <string.h>

#define FEED_SCHEDULER_MAX_DUE_FEEDS 100

typedef struct {
    Database *db;
#if CRM_THREADING_ENABLED
    DbPool *db_pool;
#endif
    Scheduler *scheduler;
    JobHandle refresh_job;
    int enabled;
    uint32_t check_interval_ms;
    uint32_t tick_count;
} FeedSchedulerCtx;

static FeedSchedulerCtx g_feed_scheduler = {0};

static uint8_t g_feed_fetch_arena_storage[2 * 1024 * 1024];
static Arena g_feed_fetch_arena;

typedef struct {
    int64_t id;
    char url[2048];
    int64_t fetch_interval_seconds;
} DueFeed;

typedef struct {
    DueFeed feeds[FEED_SCHEDULER_MAX_DUE_FEEDS];
    size_t count;
} DueFeedList;

static CrmError due_feeds_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    CRM_ASSERT(user_data != NULL);
    CRM_ASSERT(col_count >= 3);
    CRM_ASSERT(col_values != NULL);

    DueFeedList *list = (DueFeedList *)user_data;
    CRM_ASSERT(list->count <= FEED_SCHEDULER_MAX_DUE_FEEDS);

    if (list->count >= FEED_SCHEDULER_MAX_DUE_FEEDS) {
        log_warn("Due feeds limit reached (%d), some feeds will wait",
                 FEED_SCHEDULER_MAX_DUE_FEEDS);
        return CRM_OK;
    }

    DueFeed *feed = &list->feeds[list->count];

    if (col_values[0] == NULL) {
        return CRM_ERR_DB_FAILED;
    }
    feed->id = atoll(col_values[0]);
    CRM_ASSERT(feed->id > 0);

    if (col_values[1] == NULL) {
        return CRM_ERR_DB_FAILED;
    }
    size_t url_len = strlen(col_values[1]);
    if (url_len >= sizeof(feed->url)) {
        log_warn("Feed %lld URL too long, skipping", (long long)feed->id);
        return CRM_OK;
    }
    memcpy(feed->url, col_values[1], url_len + 1);

    if (col_values[2] == NULL) {
        feed->fetch_interval_seconds = CRM_FEED_DEFAULT_INTERVAL_SEC;
    } else {
        feed->fetch_interval_seconds = atoll(col_values[2]);
        if (feed->fetch_interval_seconds < 60) {
            feed->fetch_interval_seconds = 60;
        }
    }

    list->count++;
    return CRM_OK;
}

static CrmError fetch_single_feed(Database *db, Arena *arena, int64_t feed_id,
                                  const char *url, int *out_items_added)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(url != NULL);
    CRM_ASSERT(out_items_added != NULL);
    CRM_ASSERT(feed_id > 0);

    *out_items_added = 0;

    HttpClientResponse http_resp = {0};
    CrmError err = http_client_get(arena, url, &http_resp);
    if (err != CRM_OK) {
        log_error("Feed %lld fetch failed: %s", (long long)feed_id, url);
        return err;
    }

    if (http_resp.status_code != 200) {
        log_warn("Feed %lld returned HTTP %d", (long long)feed_id,
                 http_resp.status_code);
        return CRM_ERR_IO_FAILED;
    }

    RssFeed feed = {0};
    err = rss_parse(arena, http_resp.body, http_resp.body_len, &feed);
    if (err != CRM_OK) {
        log_error("Feed %lld parse failed", (long long)feed_id);
        return err;
    }

    CRM_ASSERT(feed.item_count <= RSS_MAX_ITEMS);

    int added = 0;
    for (size_t i = 0; i < feed.item_count && i < RSS_MAX_ITEMS; i++) {
        const RssFeedItem *item = &feed.items[i];
        const char *guid = item->guid ? item->guid : item->link;
        if (guid == NULL) {
            continue;
        }

        time_t now = time(NULL);
        if (now == (time_t)-1) {
            now = 0;
        }
        int64_t published_at = (int64_t)now;

        err = db_feed_item_upsert(db, feed_id, guid, item->title,
                                  item->link, item->description, published_at);
        if (err == CRM_OK) {
            added++;
        }
    }

    *out_items_added = added;
    return CRM_OK;
}

static void update_feed_last_fetched(Database *db, int64_t feed_id, CrmError fetch_result)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(feed_id > 0);
    CRM_ASSERT(fetch_result >= CRM_OK);

    char sql[256];
    int written = snprintf(sql, sizeof(sql),
        "UPDATE feeds SET last_fetched_at = strftime('%%s','now'), "
        "last_error = %s WHERE id = %lld",
        fetch_result == CRM_OK ? "NULL" : "'Fetch failed'",
        (long long)feed_id);

    if (written < 0 || (size_t)written >= sizeof(sql)) {
        log_error("SQL buffer overflow for feed %lld", (long long)feed_id);
        return;
    }

    (void)db_exec(db, sql);
}

static void process_due_feeds(Database *db, DueFeedList *list)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(list != NULL);
    CRM_ASSERT(list->count <= FEED_SCHEDULER_MAX_DUE_FEEDS);

    log_info("Processing %zu due feeds", list->count);

    for (size_t i = 0; i < list->count && i < FEED_SCHEDULER_MAX_DUE_FEEDS; i++) {
        DueFeed *feed = &list->feeds[i];
        CRM_ASSERT(feed->id > 0);

        arena_reset(&g_feed_fetch_arena);

        int items_added = 0;
        CrmError err = fetch_single_feed(db, &g_feed_fetch_arena,
                                         feed->id, feed->url, &items_added);

        update_feed_last_fetched(db, feed->id, err);

        if (err == CRM_OK) {
            log_info("Feed %lld refreshed: %d items", (long long)feed->id,
                     items_added);

            CrmError cleanup_err = db_feed_items_cleanup_per_feed(
                db, feed->id, CRM_FEED_MAX_ITEMS_PER_FEED);
            if (cleanup_err != CRM_OK) {
                log_warn("Feed %lld per-feed cleanup failed: error %d",
                         (long long)feed->id, cleanup_err);
            }
        } else {
            log_warn("Feed %lld refresh failed: error %d", (long long)feed->id, err);
        }
    }
}

static CrmError query_due_feeds(Database *db, DueFeedList *out_list)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(out_list != NULL);

    memset(out_list, 0, sizeof(DueFeedList));
    CRM_ASSERT(out_list->count == 0);

    const char *sql =
        "SELECT id, url, fetch_interval_seconds "
        "FROM feeds "
        "WHERE last_fetched_at IS NULL "
        "   OR (strftime('%s','now') - last_fetched_at) >= fetch_interval_seconds "
        "ORDER BY last_fetched_at ASC "
        "LIMIT 100";

    CrmError err = db_query(db, sql, due_feeds_callback, out_list);
    if (err != CRM_OK) {
        log_error("Failed to query due feeds: error %d", err);
        return err;
    }

    return CRM_OK;
}

static void cleanup_old_feed_items(Database *db)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(CRM_FEED_ITEM_MAX_AGE_DAYS > 0);
    CRM_ASSERT(CRM_FEED_ITEM_MAX_AGE_DAYS < 3650);

    CrmError err = db_feed_items_cleanup_old(db, CRM_FEED_ITEM_MAX_AGE_DAYS);
    if (err != CRM_OK) {
        log_warn("Global feed item cleanup failed: error %d", err);
    }
}

static void feed_refresh_tick(void *user_data)
{
    CRM_ASSERT(user_data != NULL);
    FeedSchedulerCtx *ctx = (FeedSchedulerCtx *)user_data;
    CRM_ASSERT(ctx->enabled == 0 || ctx->enabled == 1);

    if (!ctx->enabled) {
        return;
    }

    ctx->tick_count++;
    log_debug("Feed scheduler tick: checking for due feeds");

#if CRM_THREADING_ENABLED
    Database *db = NULL;
    if (ctx->db_pool != NULL) {
        CrmError acquire_err = db_pool_acquire(ctx->db_pool, &db);
        if (acquire_err != CRM_OK) {
            log_error("Feed scheduler failed to acquire database connection");
            return;
        }
    } else {
        db = ctx->db;
    }
#else
    Database *db = ctx->db;
#endif

    CRM_ASSERT(db != NULL);

    DueFeedList due_list;
    CrmError err = query_due_feeds(db, &due_list);
    if (err != CRM_OK) {
        log_error("Feed scheduler query failed: error %d", err);
#if CRM_THREADING_ENABLED
        if (ctx->db_pool != NULL) {
            (void)db_pool_release(ctx->db_pool, db);
        }
#endif
        return;
    }

    if (due_list.count == 0) {
        log_debug("No feeds due for refresh");
#if CRM_THREADING_ENABLED
        if (ctx->db_pool != NULL) {
            (void)db_pool_release(ctx->db_pool, db);
        }
#endif
        return;
    }

    process_due_feeds(db, &due_list);

    if (ctx->tick_count % 60 == 0) {
        cleanup_old_feed_items(db);
    }

#if CRM_THREADING_ENABLED
    if (ctx->db_pool != NULL) {
        (void)db_pool_release(ctx->db_pool, db);
    }
#endif
}

CrmError feed_scheduler_init(Database *db, Scheduler *scheduler,
                             uint32_t check_interval_ms)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(scheduler != NULL);
    CRM_ASSERT(check_interval_ms < 86400000);

    if (check_interval_ms < 1000) {
        check_interval_ms = 60000;
    }

    memset(&g_feed_scheduler, 0, sizeof(FeedSchedulerCtx));
    g_feed_scheduler.db = db;
    g_feed_scheduler.scheduler = scheduler;
    g_feed_scheduler.check_interval_ms = check_interval_ms;
    g_feed_scheduler.enabled = 0;
    g_feed_scheduler.refresh_job = INVALID_JOB_HANDLE;
    g_feed_scheduler.tick_count = 0;

    CRM_CHECK(arena_init(&g_feed_fetch_arena, g_feed_fetch_arena_storage,
                        sizeof(g_feed_fetch_arena_storage)));

    log_info("Feed scheduler initialized: check interval %u ms", check_interval_ms);
    return CRM_OK;
}

void feed_scheduler_set_db_pool(DbPool *db_pool)
{
#if CRM_THREADING_ENABLED
    CRM_ASSERT(db_pool != NULL);
    g_feed_scheduler.db_pool = db_pool;
    log_debug("Feed scheduler using database pool");
#else
    (void)db_pool;
#endif
}

CrmError feed_scheduler_start(void)
{
    CRM_ASSERT(g_feed_scheduler.scheduler != NULL);
    CRM_ASSERT(g_feed_scheduler.db != NULL);
    CRM_ASSERT(g_feed_scheduler.enabled == 0 || g_feed_scheduler.enabled == 1);

    if (g_feed_scheduler.enabled) {
        log_warn("Feed scheduler already running");
        return CRM_ERR_INVALID_ARG;
    }

    CrmError err = scheduler_run_every(g_feed_scheduler.scheduler,
                                       g_feed_scheduler.check_interval_ms,
                                       feed_refresh_tick,
                                       &g_feed_scheduler,
                                       &g_feed_scheduler.refresh_job);
    if (err != CRM_OK) {
        log_error("Failed to schedule feed refresh job");
        return err;
    }

    g_feed_scheduler.enabled = 1;
    log_info("Feed scheduler started");
    return CRM_OK;
}

CrmError feed_scheduler_stop(void)
{
    CRM_ASSERT(g_feed_scheduler.scheduler != NULL);
    CRM_ASSERT(g_feed_scheduler.enabled == 0 || g_feed_scheduler.enabled == 1);

    if (!g_feed_scheduler.enabled) {
        return CRM_OK;
    }

    if (g_feed_scheduler.refresh_job != INVALID_JOB_HANDLE) {
        CrmError err = scheduler_cancel(g_feed_scheduler.scheduler,
                                       g_feed_scheduler.refresh_job);
        if (err != CRM_OK) {
            log_warn("Failed to cancel feed refresh job: error %d", err);
        }
        g_feed_scheduler.refresh_job = INVALID_JOB_HANDLE;
    }

    g_feed_scheduler.enabled = 0;
    log_info("Feed scheduler stopped");
    return CRM_OK;
}

CrmError feed_scheduler_refresh_now(void)
{
    CRM_ASSERT(g_feed_scheduler.scheduler != NULL);
    CRM_ASSERT(g_feed_scheduler.db != NULL);

    log_info("Manual feed refresh triggered");

    feed_refresh_tick(&g_feed_scheduler);

    return CRM_OK;
}

int feed_scheduler_is_running(void)
{
    CRM_ASSERT(g_feed_scheduler.enabled == 0 || g_feed_scheduler.enabled == 1);
    CRM_ASSERT(g_feed_scheduler.db != NULL || !g_feed_scheduler.enabled);

    return g_feed_scheduler.enabled;
}
