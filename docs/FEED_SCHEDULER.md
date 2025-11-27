# Feed Auto-Refresh Scheduler

## Overview

The Feed Auto-Refresh Scheduler automatically fetches RSS/Atom feeds at configured intervals without user intervention. It's a background task that runs continuously while the LifeCRM server is running.

## Features

- **Automatic Updates**: Feeds refresh automatically based on per-feed intervals
- **Configurable**: Each feed can have its own refresh interval
- **Efficient**: Only fetches feeds that are due for refresh
- **Resource-Bounded**: Processes max 100 feeds per check (NASA Rule 2)
- **Fault-Tolerant**: Continues on errors, updates error status in database
- **Zero-Allocation**: Uses arena allocators, no malloc in hot path (NASA Rule 3)

## How It Works

### Scheduling Algorithm

```
Every CHECK_INTERVAL (default 60 seconds):
  1. Query feeds table for due feeds
  2. For each due feed (up to 100):
     a. HTTP GET feed URL
     b. Parse RSS/Atom XML
     c. Upsert items into feed_items table
     d. Update last_fetched_at timestamp
  3. Log results
```

### Due Feed Criteria

A feed is "due" if:
```sql
last_fetched_at IS NULL  -- Never fetched
OR
(current_time - last_fetched_at) >= fetch_interval_seconds
```

## Configuration

### Global Settings (config.h)

```c
/* How often scheduler checks for due feeds */
#define FEED_SCHEDULER_CHECK_INTERVAL_MS 60000  /* 60 seconds */

/* Default refresh interval for new feeds */
#define CRM_FEED_DEFAULT_INTERVAL_SEC 3600  /* 1 hour */

/* HTTP timeout for fetching feeds */
#define CRM_FEED_FETCH_TIMEOUT_MS 10000  /* 10 seconds */

/* Max feed response size */
#define CRM_FEED_MAX_RESPONSE_SIZE (5 * 1024 * 1024)  /* 5 MB */
```

### Per-Feed Configuration

Each feed has its own refresh interval in the `feeds` table:

```sql
-- Set feed to refresh every 30 minutes
UPDATE feeds
SET fetch_interval_seconds = 1800
WHERE id = 1;

-- Set feed to refresh every 6 hours
UPDATE feeds
SET fetch_interval_seconds = 21600
WHERE id = 2;

-- Set feed to refresh daily
UPDATE feeds
SET fetch_interval_seconds = 86400
WHERE id = 3;
```

### Recommended Intervals

| Feed Type | Interval | Reason |
|-----------|----------|--------|
| News sites | 15-30 min | Frequent updates |
| Blog posts | 1-2 hours | Moderate updates |
| Podcasts | 6-12 hours | Infrequent updates |
| Comics | 24 hours | Daily updates |
| Weekly content | 7 days | Weekly updates |

**Note**: Respect the feed publisher's preferences. Many feeds include `<ttl>` (time to live) hints.

## Usage

### Initialization in main.c

```c
#include "core/scheduler.h"
#include "feeds/feed_scheduler.h"

/* Global scheduler */
static Scheduler g_scheduler;

/* In init function */
scheduler_init(&g_scheduler);
feed_scheduler_init(db, &g_scheduler, 60000);

/* In server start */
scheduler_start(&g_scheduler);
feed_scheduler_start();

/* In shutdown */
feed_scheduler_stop();
scheduler_stop(&g_scheduler);
scheduler_cleanup(&g_scheduler);
```

### Manual Refresh

Trigger immediate refresh of all due feeds:

```c
CrmError err = feed_scheduler_refresh_now();
if (err == CRM_OK) {
    log_info("Manual refresh completed");
}
```

### Check Status

```c
if (feed_scheduler_is_running()) {
    printf("Scheduler is active\n");
} else {
    printf("Scheduler is stopped\n");
}
```

## Database Schema

The scheduler uses these tables:

```sql
-- Feeds table
CREATE TABLE feeds (
    id INTEGER PRIMARY KEY,
    url TEXT NOT NULL UNIQUE,
    title TEXT,
    last_fetched_at INTEGER,           -- Unix timestamp of last fetch
    last_error TEXT,                    -- Last error message (if any)
    fetch_interval_seconds INTEGER NOT NULL DEFAULT 3600,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

-- Feed items table
CREATE TABLE feed_items (
    id INTEGER PRIMARY KEY,
    feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
    guid TEXT NOT NULL,
    title TEXT,
    link TEXT,
    content TEXT,
    published_at INTEGER,
    read INTEGER NOT NULL DEFAULT 0,
    starred INTEGER NOT NULL DEFAULT 0,
    fetched_at INTEGER NOT NULL DEFAULT (strftime('%s','now')),
    UNIQUE(feed_id, guid)
);

-- Index for efficient due feed queries
CREATE INDEX idx_feeds_next_fetch ON feeds(last_fetched_at);
```

## Monitoring

### Check Feed Status

```sql
-- View all feeds with refresh status
SELECT
    id,
    title,
    url,
    datetime(last_fetched_at, 'unixepoch') as last_fetched,
    fetch_interval_seconds / 60 as interval_minutes,
    last_error
FROM feeds
ORDER BY last_fetched_at ASC;
```

### Identify Due Feeds

```sql
-- Feeds currently due for refresh
SELECT
    id,
    title,
    datetime(last_fetched_at, 'unixepoch') as last_fetched,
    (strftime('%s','now') - last_fetched_at) / 60 as minutes_since_fetch
FROM feeds
WHERE last_fetched_at IS NULL
   OR (strftime('%s','now') - last_fetched_at) >= fetch_interval_seconds
ORDER BY last_fetched_at ASC;
```

### Check Feed Health

```sql
-- Feeds with errors
SELECT
    id,
    title,
    url,
    last_error,
    datetime(last_fetched_at, 'unixepoch') as last_attempted
FROM feeds
WHERE last_error IS NOT NULL
ORDER BY last_fetched_at DESC;
```

### Statistics

```sql
-- Feed fetch statistics
SELECT
    COUNT(*) as total_feeds,
    SUM(CASE WHEN last_error IS NULL THEN 1 ELSE 0 END) as healthy,
    SUM(CASE WHEN last_error IS NOT NULL THEN 1 ELSE 0 END) as errored,
    SUM(CASE WHEN last_fetched_at IS NULL THEN 1 ELSE 0 END) as never_fetched,
    AVG(fetch_interval_seconds) / 60 as avg_interval_minutes
FROM feeds;
```

## Troubleshooting

### Problem: Feeds Not Refreshing

**Symptoms**: `last_fetched_at` not updating

**Diagnosis**:
```sql
-- Check if feeds are marked as due
SELECT id, title, last_fetched_at, fetch_interval_seconds
FROM feeds
WHERE last_fetched_at IS NULL
   OR (strftime('%s','now') - last_fetched_at) >= fetch_interval_seconds;
```

**Solutions**:
1. Verify scheduler is running: `feed_scheduler_is_running() == 1`
2. Check logs for errors: `grep -i "feed scheduler" lifecrm.log`
3. Verify database connection: Test manual query above
4. Trigger manual refresh: `feed_scheduler_refresh_now()`

### Problem: Too Many HTTP Errors

**Symptoms**: `last_error` contains "Fetch failed"

**Diagnosis**:
```sql
SELECT id, title, url, last_error FROM feeds WHERE last_error LIKE '%Fetch%';
```

**Solutions**:
1. Verify URLs are accessible: `curl -I <feed_url>`
2. Check network connectivity
3. Verify SSRF protection isn't blocking valid URLs
4. Increase timeout: Adjust `CRM_FEED_FETCH_TIMEOUT_MS`
5. Check feed URL redirects (max 5 redirects allowed)

### Problem: Parse Errors

**Symptoms**: `last_error` contains "Parse failed"

**Diagnosis**:
- Download feed manually: `curl <feed_url> > feed.xml`
- Check XML validity: `xmllint feed.xml`

**Solutions**:
1. Verify feed is valid RSS 2.0 or Atom 1.0
2. Check for malformed XML
3. Contact feed publisher about invalid feed

### Problem: High Memory Usage

**Symptoms**: Server using excessive RAM

**Diagnosis**:
- Check feed sizes: Monitor HTTP response sizes
- Verify arena reset: Arena should reset after each feed

**Solutions**:
1. Reduce `CRM_FEED_MAX_RESPONSE_SIZE` to reject large feeds
2. Increase check interval to reduce concurrent fetches
3. Limit feeds subscribed to
4. Set `fetch_interval_seconds` higher for large feeds

### Problem: Slow Performance

**Symptoms**: Scheduler tick takes too long

**Diagnosis**:
- Count due feeds: Should be < 100
- Check network latency: Slow feed hosts

**Solutions**:
1. Increase `fetch_interval_seconds` for slow feeds
2. Reduce check interval so fewer feeds due per tick
3. Consider parallel fetching (future enhancement)

## Security Considerations

### SSRF Protection

The scheduler reuses SSRF protection from `handlers/feeds.c`:

**Blocked**:
- Private IP ranges (10.0.0.0/8, 192.168.0.0/16, 172.16.0.0/12)
- Localhost (127.0.0.0/8, ::1)
- Link-local addresses (169.254.0.0/16)
- Internal hostnames (*.local, *.internal)
- Non-HTTP schemes (file://, ftp://, etc.)

**Allowed**:
- Public HTTP/HTTPS URLs only

### DoS Protection

**Rate Limiting**:
- Max 100 feeds per check (bounded by `FEED_SCHEDULER_MAX_DUE_FEEDS`)
- Max 10 second timeout per feed (`CRM_FEED_FETCH_TIMEOUT_MS`)
- Max 5 MB response size per feed (`CRM_FEED_MAX_RESPONSE_SIZE`)
- Max 5 redirects per fetch (`HTTP_CLIENT_MAX_REDIRECTS`)

**Resource Limits**:
- 2 MB arena for feed fetching (shared, reset per feed)
- Sequential processing (no parallel fetches)
- Explicit loop bounds (NASA Rule 2)

## Performance Characteristics

### Time Complexity

- Query due feeds: O(n) where n = total feeds (with index)
- Process each feed: O(m) where m = items in feed (max 100)
- Total per tick: O(n + 100×m) bounded by max 100 feeds

### Space Complexity

- Stack: O(1) - fixed-size structs
- Arena: O(1) - 2 MB static allocation, reset per feed
- Database: O(k) where k = total feed items

### Typical Performance

| Metric | Value |
|--------|-------|
| Check interval | 60 seconds |
| Feeds per check | 0-100 |
| Time per feed | 50-500ms |
| Total time per tick | 0-50 seconds |
| CPU usage | < 1% average |
| Memory overhead | 2 MB (fixed) |

## Future Enhancements

### Planned
- [ ] Parallel feed fetching using thread pool
- [ ] Exponential backoff on repeated errors
- [ ] Conditional GET (ETag, Last-Modified) support
- [ ] Feed priority levels
- [ ] Health metrics and dashboard
- [ ] Admin API for scheduler control

### Possible
- [ ] WebSub/PubSubHubbub support for real-time updates
- [ ] Feed deduplication across subscriptions
- [ ] Bandwidth throttling
- [ ] Custom user agents per feed
- [ ] Proxy support

## API Reference

### feed_scheduler_init

```c
CrmError feed_scheduler_init(Database *db, Scheduler *scheduler,
                             uint32_t check_interval_ms);
```

Initialize the feed scheduler. Must be called before start.

**Parameters**:
- `db`: Database connection (non-null)
- `scheduler`: Core scheduler instance (non-null)
- `check_interval_ms`: Check frequency in milliseconds (min 1000)

**Returns**: `CRM_OK` on success, error code otherwise

### feed_scheduler_start

```c
CrmError feed_scheduler_start(void);
```

Start automatic feed refreshing. Schedules background job.

**Returns**: `CRM_OK` on success, `CRM_ERR_INVALID_ARG` if already running

### feed_scheduler_stop

```c
CrmError feed_scheduler_stop(void);
```

Stop automatic feed refreshing. Cancels background job.

**Returns**: `CRM_OK` on success

### feed_scheduler_refresh_now

```c
CrmError feed_scheduler_refresh_now(void);
```

Trigger immediate refresh of all due feeds.

**Returns**: `CRM_OK` on success

### feed_scheduler_is_running

```c
int feed_scheduler_is_running(void);
```

Check if scheduler is currently running.

**Returns**: 1 if running, 0 if stopped

## License

Same as LifeCRM project.
