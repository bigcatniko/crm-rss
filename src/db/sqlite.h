#ifndef CRM_DB_SQLITE_H
#define CRM_DB_SQLITE_H

/*
 * LifeCRM - SQLite Database Wrapper
 *
 * Thin wrapper around SQLite with prepared statement caching.
 * All queries use prepared statements to prevent SQL injection.
 */

#include <stdint.h>
#include "core/error.h"

/* Forward declaration for SQLite handle */
typedef struct Database Database;

/* Row callback for query results */
typedef CrmError (*DbRowCallback)(
    void *user_data,
    int col_count,
    const char **col_names,
    const char **col_values
);

/*
 * Open database connection (single-threaded use).
 *
 * @param path Database file path
 * @param out_db Output database handle
 * @return CRM_OK on success
 *
 * @post Caller must call db_close() when done
 */
CrmError db_open(const char *path, Database **out_db);

/*
 * Open database connection for connection pool (thread-safe).
 * Uses SQLITE_OPEN_FULLMUTEX for thread safety.
 *
 * @param path Database file path
 * @param out_db Output database handle
 * @return CRM_OK on success
 *
 * @post Caller must call db_close() when done
 */
CrmError db_open_pooled(const char *path, Database **out_db);

/*
 * Close database connection.
 *
 * @param db Database handle (may be NULL)
 */
void db_close(Database *db);

/*
 * Set pool index for O(1) release.
 * Internal function used by connection pool.
 *
 * @param db Database handle
 * @param index Pool index
 */
void db_set_pool_index(Database *db, int index);

/*
 * Get pool index for O(1) release.
 * Internal function used by connection pool.
 *
 * @param db Database handle
 * @return Pool index (-1 if not pooled)
 */
int db_get_pool_index(Database *db);

/*
 * Execute SQL statement (no results).
 *
 * @param db Database handle
 * @param sql SQL statement
 * @return CRM_OK on success
 */
CrmError db_exec(Database *db, const char *sql);

/*
 * Execute SQL file for migrations.
 *
 * @param db Database handle
 * @param path Path to SQL file
 * @return CRM_OK on success
 */
CrmError db_exec_file(Database *db, const char *path);

/*
 * Query with row callback.
 *
 * @param db Database handle
 * @param sql SQL query
 * @param callback Function called for each row
 * @param user_data Passed to callback
 * @return CRM_OK on success
 */
CrmError db_query(Database *db, const char *sql, DbRowCallback callback, void *user_data);

/*
 * Begin transaction.
 */
CrmError db_begin(Database *db);

/*
 * Commit transaction.
 */
CrmError db_commit(Database *db);

/*
 * Rollback transaction.
 */
CrmError db_rollback(Database *db);

/*
 * Get last inserted row ID.
 */
int64_t db_last_insert_id(Database *db);

/*
 * Get number of rows changed by last statement.
 */
int db_changes(Database *db);

/* Prepared statement interface for common operations */

/* Contact operations */
CrmError db_contact_insert(Database *db, const char *name, const char *email,
                           const char *phone, const char *company, const char *role,
                           const char *notes, int64_t *out_id);
CrmError db_contact_update(Database *db, int64_t id, const char *name,
                           const char *email, const char *phone, const char *company,
                           const char *role, const char *notes);
CrmError db_contact_delete(Database *db, int64_t id);

/* Interaction operations */
CrmError db_interaction_insert(Database *db, int64_t contact_id, const char *type,
                                const char *subject, const char *content,
                                int64_t occurred_at, int64_t *out_id);
CrmError db_interactions_by_contact(Database *db, int64_t contact_id, int limit,
                                     DbRowCallback callback, void *user_data);

/* Contact query operations */
CrmError db_contact_find_by_id(Database *db, int64_t id, DbRowCallback callback, void *user_data);

/* Feed operations */
CrmError db_feed_insert(Database *db, const char *url, const char *title, int64_t *out_id);
CrmError db_feed_update_title(Database *db, int64_t feed_id, const char *title);
CrmError db_feed_item_upsert(Database *db, int64_t feed_id, const char *guid,
                              const char *title, const char *link, const char *content,
                              int64_t published_at);

/* Project/Task operations */
CrmError db_project_insert(Database *db, const char *name, const char *description, int64_t *out_id);
CrmError db_project_delete(Database *db, int64_t id);
CrmError db_task_insert(Database *db, int64_t project_id, const char *title, int64_t *out_id);
CrmError db_task_set_done(Database *db, int64_t task_id, int done);

/* Hobby operations */
CrmError db_hobby_insert(Database *db, const char *name, const char *category, int64_t *out_id);
CrmError db_hobby_log(Database *db, int64_t hobby_id, int duration_minutes, const char *notes, int64_t *out_id);

/* User operations */
CrmError db_user_insert(Database *db, const char *username, const char *password_hash,
                        const char *full_name, int64_t *out_id);
CrmError db_user_find_by_username(Database *db, const char *username, DbRowCallback callback, void *user_data);
CrmError db_user_update_last_login(Database *db, int64_t user_id);

/* Session operations */
CrmError db_session_save(Database *db, const char *session_id, const char *csrf_token,
                         int64_t user_id, const char *username, int64_t created_at,
                         int64_t last_activity);
CrmError db_session_load(Database *db, const char *session_id, DbRowCallback callback, void *user_data);
CrmError db_session_delete(Database *db, const char *session_id);
CrmError db_sessions_load_all(Database *db, DbRowCallback callback, void *user_data);
CrmError db_sessions_cleanup(Database *db, int64_t max_age_ms);

/* List/Query operations */
CrmError db_feeds_list(Database *db, DbRowCallback callback, void *user_data);
CrmError db_feed_items_list(Database *db, int64_t feed_id, int unread_only,
                            int limit, DbRowCallback callback, void *user_data);
CrmError db_feed_items_starred(Database *db, int limit, DbRowCallback callback, void *user_data);
CrmError db_projects_list(Database *db, const char *status, DbRowCallback callback, void *user_data);
CrmError db_tasks_by_project(Database *db, int64_t project_id, DbRowCallback callback, void *user_data);
CrmError db_tasks_today(Database *db, DbRowCallback callback, void *user_data);
CrmError db_hobbies_list(Database *db, DbRowCallback callback, void *user_data);
CrmError db_hobby_logs_week(Database *db, int64_t hobby_id, DbRowCallback callback, void *user_data);
CrmError db_dashboard_counts(Database *db, int *contacts, int *projects, int *feeds, int *unread);
CrmError db_feed_item_mark_read(Database *db, int64_t item_id, int read);
CrmError db_feed_item_toggle_star(Database *db, int64_t item_id);
CrmError db_feed_delete(Database *db, int64_t feed_id);
CrmError db_feed_items_cleanup_old(Database *db, int max_age_days);
CrmError db_feed_items_cleanup_per_feed(Database *db, int64_t feed_id, int max_items);

#endif /* CRM_DB_SQLITE_H */
