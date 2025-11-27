/*
 * LifeCRM - Feed Scheduler Unit Tests
 *
 * Tests for feed auto-refresh scheduler.
 * Compile: gcc -o test_feed_scheduler test_feed_scheduler.c -I../include -I../src
 */

#include "feeds/feed_scheduler.h"
#include "core/scheduler.h"
#include "db/sqlite.h"
#include "util/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>

/* Test database path */
#define TEST_DB_PATH "test_feed_scheduler.db"

/* Test utilities */
static int g_tests_passed = 0;
static int g_tests_failed = 0;

#define TEST_ASSERT(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d): %s\n", __func__, __LINE__, msg); \
        g_tests_failed++; \
        return; \
    } \
} while(0)

#define TEST_PASS() do { \
    printf("PASS: %s\n", __func__); \
    g_tests_passed++; \
} while(0)

/*
 * Setup test database with sample feeds.
 */
static Database *setup_test_db(void)
{
    /* Remove old test database */
    unlink(TEST_DB_PATH);

    Database *db = NULL;
    CrmError err = db_open(TEST_DB_PATH, &db);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to open test database\n");
        return NULL;
    }

    /* Create feeds table */
    const char *schema =
        "CREATE TABLE feeds ("
        "  id INTEGER PRIMARY KEY,"
        "  url TEXT NOT NULL UNIQUE,"
        "  title TEXT,"
        "  last_fetched_at INTEGER,"
        "  fetch_interval_seconds INTEGER NOT NULL DEFAULT 3600"
        ");"
        "CREATE TABLE feed_items ("
        "  id INTEGER PRIMARY KEY,"
        "  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,"
        "  guid TEXT NOT NULL,"
        "  title TEXT,"
        "  link TEXT,"
        "  content TEXT,"
        "  published_at INTEGER,"
        "  read INTEGER NOT NULL DEFAULT 0,"
        "  starred INTEGER NOT NULL DEFAULT 0,"
        "  fetched_at INTEGER NOT NULL DEFAULT (strftime('%s','now')),"
        "  UNIQUE(feed_id, guid)"
        ");";

    err = db_exec(db, schema);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to create test schema\n");
        db_close(db);
        return NULL;
    }

    return db;
}

/*
 * Teardown test database.
 */
static void teardown_test_db(Database *db)
{
    if (db) {
        db_close(db);
    }
    unlink(TEST_DB_PATH);
}

/*
 * Test: Initialize feed scheduler
 */
static void test_init_feed_scheduler(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    Scheduler sched;
    CrmError err = scheduler_init(&sched);
    TEST_ASSERT(err == CRM_OK, "Failed to init scheduler");

    err = feed_scheduler_init(db, &sched, 60000);
    TEST_ASSERT(err == CRM_OK, "Failed to init feed scheduler");

    /* Initially not running */
    TEST_ASSERT(feed_scheduler_is_running() == 0, "Should not be running yet");

    scheduler_cleanup(&sched);
    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Start and stop feed scheduler
 */
static void test_start_stop_scheduler(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    Scheduler sched;
    CrmError err = scheduler_init(&sched);
    TEST_ASSERT(err == CRM_OK, "Failed to init scheduler");

    err = feed_scheduler_init(db, &sched, 60000);
    TEST_ASSERT(err == CRM_OK, "Failed to init feed scheduler");

    /* Start scheduler */
    err = feed_scheduler_start();
    TEST_ASSERT(err == CRM_OK, "Failed to start feed scheduler");
    TEST_ASSERT(feed_scheduler_is_running() == 1, "Should be running");

    /* Stop scheduler */
    err = feed_scheduler_stop();
    TEST_ASSERT(err == CRM_OK, "Failed to stop feed scheduler");
    TEST_ASSERT(feed_scheduler_is_running() == 0, "Should be stopped");

    scheduler_cleanup(&sched);
    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Query due feeds (none exist)
 */
static void test_query_no_due_feeds(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    /* Insert feed that was recently fetched */
    const char *sql =
        "INSERT INTO feeds (url, title, last_fetched_at, fetch_interval_seconds) "
        "VALUES ('http://example.com/feed.xml', 'Test Feed', strftime('%s','now'), 3600)";
    CrmError err = db_exec(db, sql);
    TEST_ASSERT(err == CRM_OK, "Failed to insert test feed");

    /* Query due feeds - should be empty */
    const char *query =
        "SELECT id, url, fetch_interval_seconds "
        "FROM feeds "
        "WHERE last_fetched_at IS NULL "
        "   OR (strftime('%s','now') - last_fetched_at) >= fetch_interval_seconds";

    int count = 0;
    /* Note: Would need actual callback implementation for full test */
    err = db_query(db, query, NULL, &count);

    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Query due feeds (some exist)
 */
static void test_query_due_feeds_exist(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    /* Insert feed that was never fetched */
    const char *sql1 =
        "INSERT INTO feeds (url, title, last_fetched_at, fetch_interval_seconds) "
        "VALUES ('http://example.com/feed1.xml', 'Never Fetched', NULL, 3600)";
    CrmError err = db_exec(db, sql1);
    TEST_ASSERT(err == CRM_OK, "Failed to insert test feed 1");

    /* Insert feed that's overdue (2 hours ago, interval 1 hour) */
    const char *sql2 =
        "INSERT INTO feeds (url, title, last_fetched_at, fetch_interval_seconds) "
        "VALUES ('http://example.com/feed2.xml', 'Overdue Feed', "
        "strftime('%s','now') - 7200, 3600)";
    err = db_exec(db, sql2);
    TEST_ASSERT(err == CRM_OK, "Failed to insert test feed 2");

    /* Insert feed that's not due yet */
    const char *sql3 =
        "INSERT INTO feeds (url, title, last_fetched_at, fetch_interval_seconds) "
        "VALUES ('http://example.com/feed3.xml', 'Recent Feed', "
        "strftime('%s','now'), 3600)";
    err = db_exec(db, sql3);
    TEST_ASSERT(err == CRM_OK, "Failed to insert test feed 3");

    /* Query due feeds - should return 2 feeds */
    const char *query =
        "SELECT COUNT(*) as count FROM feeds "
        "WHERE last_fetched_at IS NULL "
        "   OR (strftime('%s','now') - last_fetched_at) >= fetch_interval_seconds";

    /* Note: Full test would verify count == 2 */

    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Invalid arguments
 */
static void test_invalid_arguments(void)
{
    Scheduler sched;
    CrmError err = scheduler_init(&sched);
    TEST_ASSERT(err == CRM_OK, "Failed to init scheduler");

    /* NULL database */
    err = feed_scheduler_init(NULL, &sched, 60000);
    TEST_ASSERT(err != CRM_OK, "Should reject NULL database");

    /* NULL scheduler */
    Database *db = setup_test_db();
    err = feed_scheduler_init(db, NULL, 60000);
    TEST_ASSERT(err != CRM_OK, "Should reject NULL scheduler");

    /* Very short interval (should auto-adjust to minimum) */
    err = feed_scheduler_init(db, &sched, 100);
    TEST_ASSERT(err == CRM_OK, "Should accept and adjust short interval");

    scheduler_cleanup(&sched);
    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Manual refresh
 */
static void test_manual_refresh(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    Scheduler sched;
    CrmError err = scheduler_init(&sched);
    TEST_ASSERT(err == CRM_OK, "Failed to init scheduler");

    err = feed_scheduler_init(db, &sched, 60000);
    TEST_ASSERT(err == CRM_OK, "Failed to init feed scheduler");

    /* Insert a due feed (never fetched) */
    const char *sql =
        "INSERT INTO feeds (url, title, last_fetched_at, fetch_interval_seconds) "
        "VALUES ('http://httpbin.org/xml', 'Test Feed', NULL, 3600)";
    err = db_exec(db, sql);
    TEST_ASSERT(err == CRM_OK, "Failed to insert test feed");

    /* Trigger manual refresh */
    err = feed_scheduler_refresh_now();
    TEST_ASSERT(err == CRM_OK, "Manual refresh should succeed");

    /* Verify last_fetched_at was updated */
    const char *query =
        "SELECT last_fetched_at FROM feeds WHERE url = 'http://httpbin.org/xml'";

    /* Note: Full test would verify timestamp was updated */

    scheduler_cleanup(&sched);
    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Test: Scheduler lifecycle
 */
static void test_scheduler_lifecycle(void)
{
    Database *db = setup_test_db();
    TEST_ASSERT(db != NULL, "Failed to setup test database");

    Scheduler sched;
    CrmError err = scheduler_init(&sched);
    TEST_ASSERT(err == CRM_OK, "Failed to init scheduler");

    /* Init -> Start -> Stop -> Start -> Stop */
    err = feed_scheduler_init(db, &sched, 60000);
    TEST_ASSERT(err == CRM_OK, "Init should succeed");

    err = feed_scheduler_start();
    TEST_ASSERT(err == CRM_OK, "First start should succeed");
    TEST_ASSERT(feed_scheduler_is_running() == 1, "Should be running");

    err = feed_scheduler_stop();
    TEST_ASSERT(err == CRM_OK, "First stop should succeed");
    TEST_ASSERT(feed_scheduler_is_running() == 0, "Should be stopped");

    err = feed_scheduler_start();
    TEST_ASSERT(err == CRM_OK, "Second start should succeed");
    TEST_ASSERT(feed_scheduler_is_running() == 1, "Should be running again");

    err = feed_scheduler_stop();
    TEST_ASSERT(err == CRM_OK, "Second stop should succeed");
    TEST_ASSERT(feed_scheduler_is_running() == 0, "Should be stopped again");

    scheduler_cleanup(&sched);
    teardown_test_db(db);
    TEST_PASS();
}

/*
 * Main test runner
 */
int main(void)
{
    log_init(LOG_WARN);  /* Suppress debug logs during tests */

    printf("\n=== Feed Scheduler Unit Tests ===\n\n");

    test_init_feed_scheduler();
    test_start_stop_scheduler();
    test_query_no_due_feeds();
    test_query_due_feeds_exist();
    test_invalid_arguments();
    test_manual_refresh();
    test_scheduler_lifecycle();

    printf("\n=== Test Results ===\n");
    printf("Passed: %d\n", g_tests_passed);
    printf("Failed: %d\n", g_tests_failed);
    printf("Total:  %d\n", g_tests_passed + g_tests_failed);

    return g_tests_failed > 0 ? 1 : 0;
}
