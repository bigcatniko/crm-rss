
#define _POSIX_C_SOURCE 199309L

#include "db/sqlite.h"
#include "db/crypto.h"
#include "core/error.h"
#include "util/log.h"
#include "config.h"

#include <sqlite3.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#define MAX_CACHED_STATEMENTS 64

typedef struct {
    const char *sql;
    sqlite3_stmt *stmt;
} StmtCacheEntry;

struct Database {
    sqlite3 *db;
    StmtCacheEntry stmt_cache[MAX_CACHED_STATEMENTS];
    size_t stmt_count;
    int pool_index;
};

static struct Database *g_db = NULL;

static CrmError db_open_internal(const char *path, Database **out_db, int flags)
{
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(out_db);


    Database *db = malloc(sizeof(Database));
    if (db == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }
    memset(db, 0, sizeof(Database));
    db->pool_index = -1;


    int rc = sqlite3_open_v2(path, &db->db, flags, NULL);
    if (rc != SQLITE_OK) {
        log_error("Failed to open database: %s", sqlite3_errmsg(db->db));
        free(db);
        return CRM_ERR_DB_FAILED;
    }


    char *err_msg = NULL;


    rc = sqlite3_exec(db->db, "PRAGMA journal_mode=WAL;", NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        log_warn("Failed to enable WAL mode: %s", err_msg);
        sqlite3_free(err_msg);
    }


    rc = sqlite3_exec(db->db, "PRAGMA foreign_keys=ON;", NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        log_warn("Failed to enable foreign keys: %s", err_msg);
        sqlite3_free(err_msg);
    }


    rc = sqlite3_busy_timeout(db->db, CRM_DB_BUSY_TIMEOUT_MS);
    if (rc != SQLITE_OK) {
        log_warn("Failed to set busy timeout");
    }


    rc = sqlite3_exec(db->db, "PRAGMA synchronous=NORMAL;", NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        log_warn("Failed to set synchronous mode: %s", err_msg);
        sqlite3_free(err_msg);
    }

    *out_db = db;

    log_debug("Database connection opened: %s", path);
    CRM_ASSERT(*out_db != NULL);
    return CRM_OK;
}

CrmError db_open(const char *path, Database **out_db)
{
    CRM_ASSERT(g_db == NULL);

    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    CrmError err = db_open_internal(path, out_db, flags);

    if (err == CRM_OK) {
        g_db = *out_db;
        log_info("Primary database opened: %s", path);
    }
    return err;
}

CrmError db_open_pooled(const char *path, Database **out_db)
{

    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
    return db_open_internal(path, out_db, flags);
}

void db_close(Database *db)
{
    if (db == NULL) {
        return;
    }

    CRM_ASSERT(db->db != NULL);


    for (size_t i = 0; i < db->stmt_count && i < MAX_CACHED_STATEMENTS; i++) {
        if (db->stmt_cache[i].stmt != NULL) {
            sqlite3_finalize(db->stmt_cache[i].stmt);
        }
    }

    sqlite3_close(db->db);
    free(db);

    if (g_db == db) {
        g_db = NULL;
    }

    log_info("Database closed");
}

void db_set_pool_index(Database *db, int index)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(index >= -1);
    db->pool_index = index;
}

int db_get_pool_index(Database *db)
{
    CRM_ASSERT(db != NULL);
    return db->pool_index;
}

CrmError db_exec(Database *db, const char *sql)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(sql);
    CRM_ASSERT(db->db != NULL);

    char *err_msg = NULL;
    int rc = sqlite3_exec(db->db, sql, NULL, NULL, &err_msg);

    if (rc != SQLITE_OK) {
        log_error("SQL exec failed: %s\nSQL: %s", err_msg, sql);
        sqlite3_free(err_msg);
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

CrmError db_exec_file(Database *db, const char *path)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(path);


    FILE *f = fopen(path, "r");
    if (f == NULL) {
        log_error("Failed to open SQL file: %s", path);
        return CRM_ERR_IO_FAILED;
    }


    (void)fseek(f, 0, SEEK_END);
    long size = ftell(f);
    (void)fseek(f, 0, SEEK_SET);

    if (size <= 0 || size > 10 * 1024 * 1024) {
        (void)fclose(f);
        return CRM_ERR_IO_FAILED;
    }


    char *sql = malloc((size_t)size + 1);
    if (sql == NULL) {
        (void)fclose(f);
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t read = fread(sql, 1, (size_t)size, f);
    (void)fclose(f);

    sql[read] = '\0';


    CrmError err = db_exec(db, sql);
    free(sql);

    CRM_ASSERT(err == CRM_OK || err == CRM_ERR_DB_FAILED);
    return err;
}

CrmError db_query(Database *db, const char *sql, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(sql);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(db->db != NULL);

    sqlite3_stmt *stmt;
    int rc = sqlite3_prepare_v2(db->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        log_error("Failed to prepare: %s\nSQL: %s", sqlite3_errmsg(db->db), sql);
        return CRM_ERR_DB_FAILED;
    }


    int row_count = 0;
    const int max_rows = 1000000;

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);


        const char *col_names[64];
        const char *col_values[64];

        CRM_ASSERT(col_count <= 64);

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            sqlite3_finalize(stmt);
            return cb_err;
        }

        row_count++;
    }

    sqlite3_finalize(stmt);

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

CrmError db_begin(Database *db)
{
    CRM_CHECK_NULL(db);
    return db_exec(db, "BEGIN TRANSACTION");
}

CrmError db_commit(Database *db)
{
    CRM_CHECK_NULL(db);
    return db_exec(db, "COMMIT");
}

CrmError db_rollback(Database *db)
{
    CRM_CHECK_NULL(db);
    return db_exec(db, "ROLLBACK");
}

int64_t db_last_insert_id(Database *db)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(db->db != NULL);
    return sqlite3_last_insert_rowid(db->db);
}

int db_changes(Database *db)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(db->db != NULL);
    return sqlite3_changes(db->db);
}


static sqlite3_stmt *get_stmt(Database *db, const char *sql)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(sql != NULL);


    for (size_t i = 0; i < db->stmt_count && i < MAX_CACHED_STATEMENTS; i++) {
        if (db->stmt_cache[i].sql == sql) {
            sqlite3_reset(db->stmt_cache[i].stmt);
            sqlite3_clear_bindings(db->stmt_cache[i].stmt);
            return db->stmt_cache[i].stmt;
        }
    }


    if (db->stmt_count >= MAX_CACHED_STATEMENTS) {
        log_warn("Statement cache full");
        return NULL;
    }

    sqlite3_stmt *stmt;
    int rc = sqlite3_prepare_v2(db->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        log_error("Failed to prepare: %s", sqlite3_errmsg(db->db));
        return NULL;
    }


    db->stmt_cache[db->stmt_count].sql = sql;
    db->stmt_cache[db->stmt_count].stmt = stmt;
    db->stmt_count++;

    return stmt;
}

static CrmError encrypt_field_if_enabled(const char *plaintext,
                                          char *encrypted_buf, size_t encrypted_buf_size,
                                          const char **out_ptr)
{
    CRM_ASSERT(encrypted_buf != NULL);
    CRM_ASSERT(out_ptr != NULL);

    if (plaintext == NULL || *plaintext == '\0') {
        *out_ptr = plaintext;
        return CRM_OK;
    }

    if (db_crypto_is_enabled()) {
        size_t encrypted_len;
        CrmError err = db_encrypt_field(plaintext, strlen(plaintext),
                                        encrypted_buf, encrypted_buf_size,
                                        &encrypted_len);
        if (err != CRM_OK) {
            log_error("Field encryption failed, refusing to store plaintext");
            return CRM_ERR_INTERNAL;
        }
        *out_ptr = encrypted_buf;
    } else {
        *out_ptr = plaintext;
    }

    return CRM_OK;
}

static const char SQL_CONTACT_INSERT[] =
    "INSERT INTO contacts (name, email, phone, company, role, notes, created_at, updated_at) "
    "VALUES (?, ?, ?, ?, ?, ?, strftime('%s','now'), strftime('%s','now'))";

static const char SQL_CONTACT_UPDATE[] =
    "UPDATE contacts SET name=?, email=?, phone=?, company=?, role=?, notes=?, updated_at=strftime('%s','now') "
    "WHERE id=?";

static const char SQL_CONTACT_DELETE[] =
    "DELETE FROM contacts WHERE id=?";

CrmError db_contact_insert(Database *db, const char *name, const char *email,
                           const char *phone, const char *company, const char *role,
                           const char *notes, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(name);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_CONTACT_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    char email_encrypted[512];
    char phone_encrypted[512];
    char notes_encrypted[1024];


    const char *email_to_store = NULL;
    const char *phone_to_store = NULL;
    const char *notes_to_store = NULL;

    CRM_CHECK(encrypt_field_if_enabled(email, email_encrypted,
                                       sizeof(email_encrypted), &email_to_store));
    CRM_CHECK(encrypt_field_if_enabled(phone, phone_encrypted,
                                       sizeof(phone_encrypted), &phone_to_store));
    CRM_CHECK(encrypt_field_if_enabled(notes, notes_encrypted,
                                       sizeof(notes_encrypted), &notes_to_store));


    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, email_to_store, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, phone_to_store, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, company, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, role, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 6, notes_to_store, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Insert failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

CrmError db_contact_update(Database *db, int64_t id, const char *name,
                           const char *email, const char *phone, const char *company,
                           const char *role, const char *notes)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(name);
    CRM_ASSERT(id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_CONTACT_UPDATE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    char email_encrypted[512];
    char phone_encrypted[512];
    char notes_encrypted[1024];


    const char *email_to_store = NULL;
    const char *phone_to_store = NULL;
    const char *notes_to_store = NULL;

    CRM_CHECK(encrypt_field_if_enabled(email, email_encrypted,
                                       sizeof(email_encrypted), &email_to_store));
    CRM_CHECK(encrypt_field_if_enabled(phone, phone_encrypted,
                                       sizeof(phone_encrypted), &phone_to_store));
    CRM_CHECK(encrypt_field_if_enabled(notes, notes_encrypted,
                                       sizeof(notes_encrypted), &notes_to_store));


    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, email_to_store, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, phone_to_store, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, company, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, role, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 6, notes_to_store, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 7, id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Update failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

CrmError db_contact_delete(Database *db, int64_t id)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_CONTACT_DELETE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Delete failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_INTERACTION_INSERT[] =
    "INSERT INTO interactions (contact_id, type, subject, content, occurred_at, created_at) "
    "VALUES (?, ?, ?, ?, COALESCE(?, strftime('%s','now')), strftime('%s','now'))";

CrmError db_interaction_insert(Database *db, int64_t contact_id, const char *type,
                                const char *subject, const char *content,
                                int64_t occurred_at, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(type);
    CRM_CHECK_NULL(out_id);
    CRM_ASSERT(contact_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_INTERACTION_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    sqlite3_bind_int64(stmt, 1, contact_id);
    sqlite3_bind_text(stmt, 2, type, -1, SQLITE_STATIC);

    if (subject && *subject) {
        sqlite3_bind_text(stmt, 3, subject, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 3);
    }

    if (content && *content) {
        sqlite3_bind_text(stmt, 4, content, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 4);
    }

    if (occurred_at > 0) {
        sqlite3_bind_int64(stmt, 5, occurred_at);
    } else {
        sqlite3_bind_null(stmt, 5);
    }

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Interaction insert failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

static const char SQL_CONTACT_FIND_BY_ID[] =
    "SELECT id, name, email, phone, company, role, notes, created_at, updated_at "
    "FROM contacts WHERE id = ?";

static void decrypt_contact_field(const char **col_value, char *buf, size_t buf_size, const char *field_name)
{
    CRM_ASSERT(col_value != NULL);
    CRM_ASSERT(buf != NULL);

    if (!db_crypto_is_enabled() || *col_value == NULL || **col_value == '\0') {
        return;
    }

    size_t decrypted_len;
    CrmError err = db_decrypt_field(*col_value, strlen(*col_value), buf, buf_size, &decrypted_len);
    if (err == CRM_OK) {
        *col_value = buf;
    } else {
        log_warn("Failed to decrypt %s, may be plaintext from before encryption", field_name);
    }
}

CrmError db_contact_find_by_id(Database *db, int64_t id, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_CONTACT_FIND_BY_ID);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, id);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);
        CRM_ASSERT(col_count == 9);

        const char *col_names[64];
        const char *col_values[64];
        char email_buf[512], phone_buf[128], notes_buf[4096];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        decrypt_contact_field(&col_values[2], email_buf, sizeof(email_buf), "email");
        decrypt_contact_field(&col_values[3], phone_buf, sizeof(phone_buf), "phone");
        decrypt_contact_field(&col_values[6], notes_buf, sizeof(notes_buf), "notes");

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }
    } else if (rc != SQLITE_DONE) {
        log_error("Contact find by ID failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_INTERACTIONS_BY_CONTACT[] =
    "SELECT id, type, subject, content, occurred_at "
    "FROM interactions WHERE contact_id = ? "
    "ORDER BY occurred_at DESC LIMIT ?";

CrmError db_interactions_by_contact(Database *db, int64_t contact_id, int limit,
                                     DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(contact_id > 0);
    CRM_ASSERT(limit > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_INTERACTIONS_BY_CONTACT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, contact_id);
    sqlite3_bind_int(stmt, 2, limit);


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Interactions by contact query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_INSERT[] =
    "INSERT INTO feeds (url, title, created_at) VALUES (?, ?, strftime('%s','now'))";

CrmError db_feed_insert(Database *db, const char *url, const char *title, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(url);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, url, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, title, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed insert failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

static const char SQL_FEED_UPDATE_TITLE[] =
    "UPDATE feeds SET title = ? WHERE id = ?";

CrmError db_feed_update_title(Database *db, int64_t feed_id, const char *title)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(title);
    CRM_ASSERT(feed_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_UPDATE_TITLE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, title, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, feed_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed title update failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEM_UPSERT[] =
    "INSERT INTO feed_items (feed_id, guid, title, link, content, published_at, fetched_at) "
    "VALUES (?, ?, ?, ?, ?, ?, strftime('%s','now')) "
    "ON CONFLICT(feed_id, guid) DO UPDATE SET "
    "title=excluded.title, link=excluded.link, content=excluded.content";

CrmError db_feed_item_upsert(Database *db, int64_t feed_id, const char *guid,
                              const char *title, const char *link, const char *content,
                              int64_t published_at)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(guid);
    CRM_ASSERT(feed_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEM_UPSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, feed_id);
    sqlite3_bind_text(stmt, 2, guid, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, title, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, link, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, content, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 6, published_at);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed item upsert failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_PROJECT_INSERT[] =
    "INSERT INTO projects (name, description, created_at, updated_at) "
    "VALUES (?, ?, strftime('%s','now'), strftime('%s','now'))";

CrmError db_project_insert(Database *db, const char *name, const char *description, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(name);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_PROJECT_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, description, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

static const char SQL_PROJECT_DELETE[] =
    "DELETE FROM projects WHERE id = ?";

CrmError db_project_delete(Database *db, int64_t id)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_PROJECT_DELETE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Project delete failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_TASK_INSERT[] =
    "INSERT INTO tasks (project_id, title, created_at) VALUES (?, ?, strftime('%s','now'))";

CrmError db_task_insert(Database *db, int64_t project_id, const char *title, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(title);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_TASK_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    if (project_id > 0) {
        sqlite3_bind_int64(stmt, 1, project_id);
    } else {
        sqlite3_bind_null(stmt, 1);
    }
    sqlite3_bind_text(stmt, 2, title, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

static const char SQL_TASK_SET_DONE[] =
    "UPDATE tasks SET done=?, completed_at=CASE WHEN ?=1 THEN strftime('%s','now') ELSE NULL END "
    "WHERE id=?";

CrmError db_task_set_done(Database *db, int64_t task_id, int done)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(task_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_TASK_SET_DONE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int(stmt, 1, done ? 1 : 0);
    sqlite3_bind_int(stmt, 2, done ? 1 : 0);
    sqlite3_bind_int64(stmt, 3, task_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_HOBBY_INSERT[] =
    "INSERT INTO hobbies (name, category, created_at) VALUES (?, ?, strftime('%s','now'))";

CrmError db_hobby_insert(Database *db, const char *name, const char *category, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(name);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_HOBBY_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, category, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}

static const char SQL_HOBBY_LOG[] =
    "INSERT INTO hobby_logs (hobby_id, duration_minutes, notes, logged_at) "
    "VALUES (?, ?, ?, strftime('%s','now'))";

CrmError db_hobby_log(Database *db, int64_t hobby_id, int duration_minutes, const char *notes, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(out_id);
    CRM_ASSERT(hobby_id > 0);
    CRM_ASSERT(duration_minutes >= 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_HOBBY_LOG);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, hobby_id);
    sqlite3_bind_int(stmt, 2, duration_minutes);
    sqlite3_bind_text(stmt, 3, notes, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    CRM_ASSERT(*out_id > 0);
    return CRM_OK;
}


static const char SQL_FEEDS_LIST[] =
    "SELECT f.id, f.url, f.title, f.last_fetched_at, "
    "(SELECT COUNT(*) FROM feed_items fi WHERE fi.feed_id = f.id AND fi.read = 0) as unread_count "
    "FROM feeds f ORDER BY f.title";

CrmError db_feeds_list(Database *db, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEEDS_LIST);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Feeds list query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEMS_LIST[] =
    "SELECT id, title, link, content, published_at, read, starred "
    "FROM feed_items WHERE feed_id = ? AND (? = 0 OR read = 0) "
    "ORDER BY published_at DESC LIMIT ?";

CrmError db_feed_items_list(Database *db, int64_t feed_id, int unread_only,
                            int limit, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(feed_id > 0);
    CRM_ASSERT(limit > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEMS_LIST);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, feed_id);
    sqlite3_bind_int(stmt, 2, unread_only ? 1 : 0);
    sqlite3_bind_int(stmt, 3, limit);


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Feed items list query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEMS_STARRED[] =
    "SELECT id, feed_id, title, link, published_at "
    "FROM feed_items WHERE starred = 1 "
    "ORDER BY published_at DESC LIMIT ?";

CrmError db_feed_items_starred(Database *db, int limit, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(limit > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEMS_STARRED);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int(stmt, 1, limit);


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Starred items query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_PROJECTS_LIST_ALL[] =
    "SELECT id, name, description, status, created_at, updated_at "
    "FROM projects WHERE status = 'active' "
    "ORDER BY updated_at DESC";

static const char SQL_PROJECTS_LIST_FILTERED[] =
    "SELECT id, name, description, status, created_at, updated_at "
    "FROM projects WHERE status = ? "
    "ORDER BY updated_at DESC";

CrmError db_projects_list(Database *db, const char *status, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt;


    if (status == NULL || status[0] == '\0') {
        stmt = get_stmt(db, SQL_PROJECTS_LIST_ALL);
        if (stmt == NULL) {
            return CRM_ERR_DB_FAILED;
        }
    } else {
        stmt = get_stmt(db, SQL_PROJECTS_LIST_FILTERED);
        if (stmt == NULL) {
            return CRM_ERR_DB_FAILED;
        }
        sqlite3_bind_text(stmt, 1, status, -1, SQLITE_STATIC);
    }


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Projects list query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_TASKS_BY_PROJECT[] =
    "SELECT id, title, description, priority, status, done, due_at, created_at, completed_at "
    "FROM tasks WHERE project_id = ? "
    "ORDER BY priority DESC, created_at ASC";

CrmError db_tasks_by_project(Database *db, int64_t project_id, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(project_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_TASKS_BY_PROJECT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, project_id);


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Tasks by project query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_TASKS_TODAY[] =
    "SELECT id, project_id, title, description, priority, status, due_at, created_at "
    "FROM tasks WHERE done = 0 AND due_at IS NOT NULL AND due_at <= strftime('%s', 'now', 'end of day') "
    "ORDER BY priority DESC, due_at ASC";

CrmError db_tasks_today(Database *db, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_TASKS_TODAY);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Tasks today query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_HOBBIES_LIST[] =
    "SELECT id, name, category, created_at "
    "FROM hobbies ORDER BY name";

CrmError db_hobbies_list(Database *db, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_HOBBIES_LIST);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Hobbies list query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_HOBBY_LOGS_WEEK[] =
    "SELECT id, duration_minutes, notes, logged_at "
    "FROM hobby_logs WHERE hobby_id = ? "
    "AND logged_at >= strftime('%s', 'now', 'weekday 0', '-7 days') "
    "ORDER BY logged_at DESC";

CrmError db_hobby_logs_week(Database *db, int64_t hobby_id, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);
    CRM_ASSERT(hobby_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_HOBBY_LOGS_WEEK);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, hobby_id);


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Hobby logs week query failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static CrmError db_execute_count_query(Database *db, const char *sql,
                                       const char *error_label, int *out_count)
{
    sqlite3_stmt *stmt = get_stmt(db, sql);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        *out_count = sqlite3_column_int(stmt, 0);
        return CRM_OK;
    } else if (rc == SQLITE_DONE) {
        *out_count = 0;
        return CRM_OK;
    } else {
        log_error("%s failed: %s", error_label, sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }
}

CrmError db_dashboard_counts(Database *db, int *contacts, int *projects, int *feeds, int *unread)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(contacts);
    CRM_CHECK_NULL(projects);
    CRM_CHECK_NULL(feeds);
    CRM_CHECK_NULL(unread);


    *contacts = 0;
    *projects = 0;
    *feeds = 0;
    *unread = 0;


    static const char SQL_COUNT_CONTACTS[] = "SELECT COUNT(*) FROM contacts";
    CRM_CHECK(db_execute_count_query(db, SQL_COUNT_CONTACTS, "Count contacts", contacts));


    static const char SQL_COUNT_PROJECTS[] = "SELECT COUNT(*) FROM projects WHERE status = 'active'";
    CRM_CHECK(db_execute_count_query(db, SQL_COUNT_PROJECTS, "Count projects", projects));


    static const char SQL_COUNT_FEEDS[] = "SELECT COUNT(*) FROM feeds";
    CRM_CHECK(db_execute_count_query(db, SQL_COUNT_FEEDS, "Count feeds", feeds));


    static const char SQL_COUNT_UNREAD[] = "SELECT COUNT(*) FROM feed_items WHERE read = 0";
    CRM_CHECK(db_execute_count_query(db, SQL_COUNT_UNREAD, "Count unread", unread));

    return CRM_OK;
}

static const char SQL_FEED_ITEM_MARK_READ[] =
    "UPDATE feed_items SET read = ? WHERE id = ?";

CrmError db_feed_item_mark_read(Database *db, int64_t item_id, int read)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(item_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEM_MARK_READ);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int(stmt, 1, read ? 1 : 0);
    sqlite3_bind_int64(stmt, 2, item_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Mark read failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEM_TOGGLE_STAR[] =
    "UPDATE feed_items SET starred = 1 - starred WHERE id = ?";

CrmError db_feed_item_toggle_star(Database *db, int64_t item_id)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(item_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEM_TOGGLE_STAR);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, item_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Toggle star failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_DELETE[] =
    "DELETE FROM feeds WHERE id = ?";

CrmError db_feed_delete(Database *db, int64_t feed_id)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(feed_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_DELETE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, feed_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed delete failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}


static const char SQL_SESSION_SAVE[] =
    "INSERT OR REPLACE INTO sessions (session_id, csrf_token, user_id, username, created_at, last_activity) "
    "VALUES (?, ?, ?, ?, ?, ?)";

CrmError db_session_save(Database *db, const char *session_id, const char *csrf_token,
                         int64_t user_id, const char *username, int64_t created_at,
                         int64_t last_activity)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(session_id);
    CRM_CHECK_NULL(csrf_token);
    CRM_ASSERT(created_at > 0);
    CRM_ASSERT(last_activity > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_SESSION_SAVE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, csrf_token, -1, SQLITE_STATIC);

    if (user_id > 0) {
        sqlite3_bind_int64(stmt, 3, user_id);
        sqlite3_bind_text(stmt, 4, username, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 3);
        sqlite3_bind_null(stmt, 4);
    }

    sqlite3_bind_int64(stmt, 5, created_at);
    sqlite3_bind_int64(stmt, 6, last_activity);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Session save failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_SESSION_LOAD[] =
    "SELECT session_id, csrf_token, user_id, username, created_at, last_activity "
    "FROM sessions WHERE session_id = ? LIMIT 1";

CrmError db_session_load(Database *db, const char *session_id,
                         DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(session_id);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_SESSION_LOAD);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, session_id, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }
    } else if (rc != SQLITE_DONE) {
        log_error("Session load failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_SESSION_DELETE[] =
    "DELETE FROM sessions WHERE session_id = ?";

CrmError db_session_delete(Database *db, const char *session_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(session_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_SESSION_DELETE);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, session_id, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Session delete failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_SESSIONS_LOAD_ALL[] =
    "SELECT session_id, csrf_token, user_id, username, created_at, last_activity "
    "FROM sessions ORDER BY created_at ASC";

CrmError db_sessions_load_all(Database *db, DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_SESSIONS_LOAD_ALL);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }


    int row_count = 0;
    const int max_rows = 10000;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && row_count < max_rows) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }

        row_count++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        log_error("Sessions load all failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_SESSIONS_CLEANUP[] =
    "DELETE FROM sessions WHERE last_activity < ?";

CrmError db_sessions_cleanup(Database *db, int64_t max_age_ms)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(max_age_ms > 0);


    struct timespec ts;
    int ret = clock_gettime(CLOCK_REALTIME, &ts);
    if (ret != 0) {
        return CRM_ERR_INTERNAL;
    }

    int64_t now_ms = (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
    int64_t cutoff_ms = now_ms - max_age_ms;

    sqlite3_stmt *stmt = get_stmt(db, SQL_SESSIONS_CLEANUP);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, cutoff_ms);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Sessions cleanup failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}


static const char SQL_USER_INSERT[] =
    "INSERT INTO users (username, password_hash, full_name, created_at) "
    "VALUES (?, ?, ?, strftime('%s', 'now'))";

CrmError db_user_insert(Database *db, const char *username, const char *password_hash,
                        const char *full_name, int64_t *out_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(username);
    CRM_CHECK_NULL(password_hash);
    CRM_CHECK_NULL(out_id);

    sqlite3_stmt *stmt = get_stmt(db, SQL_USER_INSERT);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, password_hash, -1, SQLITE_STATIC);

    if (full_name && *full_name) {
        sqlite3_bind_text(stmt, 3, full_name, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 3);
    }

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {

        if (rc == SQLITE_CONSTRAINT) {
            return CRM_ERR_ALREADY_EXISTS;
        }
        log_error("User insert failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    *out_id = sqlite3_last_insert_rowid(db->db);
    return CRM_OK;
}

static const char SQL_USER_FIND_BY_USERNAME[] =
    "SELECT id, username, password_hash, full_name, created_at, last_login_at "
    "FROM users WHERE username = ? LIMIT 1";

CrmError db_user_find_by_username(Database *db, const char *username,
                                  DbRowCallback callback, void *user_data)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(username);
    CRM_CHECK_NULL(callback);

    sqlite3_stmt *stmt = get_stmt(db, SQL_USER_FIND_BY_USERNAME);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        int col_count = sqlite3_column_count(stmt);
        CRM_ASSERT(col_count <= 64);

        const char *col_names[64];
        const char *col_values[64];

        for (int i = 0; i < col_count && i < 64; i++) {
            col_names[i] = sqlite3_column_name(stmt, i);
            col_values[i] = (const char *)sqlite3_column_text(stmt, i);
        }

        CrmError cb_err = callback(user_data, col_count, col_names, col_values);
        if (cb_err != CRM_OK) {
            return cb_err;
        }
    } else if (rc != SQLITE_DONE) {
        log_error("User find by username failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_USER_UPDATE_LAST_LOGIN[] =
    "UPDATE users SET last_login_at = strftime('%s', 'now') WHERE id = ?";

CrmError db_user_update_last_login(Database *db, int64_t user_id)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(user_id > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_USER_UPDATE_LAST_LOGIN);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, user_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("User update last login failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEMS_CLEANUP_OLD[] =
    "DELETE FROM feed_items WHERE starred = 0 AND fetched_at < strftime('%s','now') - (? * 86400)";

CrmError db_feed_items_cleanup_old(Database *db, int max_age_days)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(max_age_days > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEMS_CLEANUP_OLD);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int(stmt, 1, max_age_days);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed items cleanup old failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}

static const char SQL_FEED_ITEMS_CLEANUP_PER_FEED[] =
    "DELETE FROM feed_items WHERE id NOT IN "
    "(SELECT id FROM feed_items WHERE feed_id = ? ORDER BY published_at DESC LIMIT ?) "
    "AND starred = 0 AND feed_id = ?";

CrmError db_feed_items_cleanup_per_feed(Database *db, int64_t feed_id, int max_items)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(feed_id > 0);
    CRM_ASSERT(max_items > 0);

    sqlite3_stmt *stmt = get_stmt(db, SQL_FEED_ITEMS_CLEANUP_PER_FEED);
    if (stmt == NULL) {
        return CRM_ERR_DB_FAILED;
    }

    sqlite3_bind_int64(stmt, 1, feed_id);
    sqlite3_bind_int(stmt, 2, max_items);
    sqlite3_bind_int64(stmt, 3, feed_id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        log_error("Feed items cleanup per feed failed: %s", sqlite3_errmsg(db->db));
        return CRM_ERR_DB_FAILED;
    }

    return CRM_OK;
}
