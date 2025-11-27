
#define _POSIX_C_SOURCE 200809L

#include "db/migrations.h"
#include "util/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>


#define MAX_MIGRATIONS 100

CrmError migrations_init_schema(Database *db, const char *schema_path)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(schema_path);

    log_info("Initializing database schema from %s", schema_path);
    CRM_CHECK(db_exec_file(db, schema_path));

    log_info("Schema initialized successfully");
    return CRM_OK;
}


static CrmError version_callback(void *user_data, int col_count,
                                  const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    CRM_ASSERT(user_data != NULL);
    CRM_ASSERT(col_count >= 1);

    int *version = (int *)user_data;
    if (col_values[0] != NULL) {
        *version = atoi(col_values[0]);
    }

    return CRM_OK;
}

CrmError migrations_get_version(Database *db, int *out_version)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(out_version);

    *out_version = 0;


    const char *check_sql =
        "SELECT name FROM sqlite_master WHERE type='table' AND name='schema_version'";

    int table_exists = 0;
    CrmError err = db_query(db, check_sql, version_callback, &table_exists);


    if (err != CRM_OK || table_exists == 0) {
        return CRM_OK;
    }


    const char *version_sql = "SELECT MAX(version) FROM schema_version";
    err = db_query(db, version_sql, version_callback, out_version);
    if (err != CRM_OK) {
        log_warn("Failed to get schema version, assuming 0");
        *out_version = 0;
    }

    CRM_ASSERT(*out_version >= 0);
    return CRM_OK;
}

CrmError migrations_check(Database *db, int *out_needs_init, int *out_needs_migration)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(out_needs_init);
    CRM_CHECK_NULL(out_needs_migration);

    int version = 0;
    CRM_CHECK(migrations_get_version(db, &version));

    *out_needs_init = (version == 0);
    *out_needs_migration = 0;

    return CRM_OK;
}

static int migration_cmp(const void *a, const void *b)
{
    const char *name_a = *(const char **)a;
    const char *name_b = *(const char **)b;


    int ver_a = atoi(name_a);
    int ver_b = atoi(name_b);

    return ver_a - ver_b;
}

static CrmError collect_pending_migrations(DIR *restrict dir, int current_version,
                                           char *migration_files[MAX_MIGRATIONS],
                                           size_t *restrict out_count)
{
    CRM_ASSERT(dir != NULL);
    CRM_ASSERT(migration_files != NULL);
    CRM_ASSERT(out_count != NULL);

    *out_count = 0;
    struct dirent *entry;


    while ((entry = readdir(dir)) != NULL && *out_count < MAX_MIGRATIONS) {
        const char *name = entry->d_name;
        size_t len = strlen(name);


        if (len < 5 || strcmp(name + len - 4, ".sql") != 0) {
            continue;
        }


        int file_version = atoi(name);
        if (file_version <= current_version) {
            continue;
        }


        migration_files[*out_count] = strdup(name);
        if (migration_files[*out_count] == NULL) {
            return CRM_ERR_ALLOC_FAILED;
        }
        (*out_count)++;
    }

    return CRM_OK;
}

static CrmError apply_single_migration(Database *restrict db,
                                       const char *restrict migrations_dir,
                                       const char *restrict filename)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(migrations_dir != NULL);
    CRM_ASSERT(filename != NULL);


    char path[512];
    int written = snprintf(path, sizeof(path), "%s/%s", migrations_dir, filename);

    if (written < 0 || (size_t)written >= sizeof(path)) {
        log_error("Migration path too long: %s/%s", migrations_dir, filename);
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    log_info("Applying migration: %s", filename);


    CRM_CHECK(db_begin(db));

    CrmError err = db_exec_file(db, path);
    if (err != CRM_OK) {
        log_error("Migration failed: %s", filename);
        (void)db_rollback(db);
        return err;
    }


    int new_version = atoi(filename);
    char record_sql[256];
    snprintf(record_sql, sizeof(record_sql),
             "INSERT OR IGNORE INTO schema_version (version, applied_at) VALUES (%d, strftime('%%s','now'))",
             new_version);

    err = db_exec(db, record_sql);
    if (err != CRM_OK) {
        (void)db_rollback(db);
        return err;
    }

    CRM_CHECK(db_commit(db));

    log_info("Migration applied: %s (version %d)", filename, new_version);
    return CRM_OK;
}

static void cleanup_migration_files(char *migration_files[MAX_MIGRATIONS], size_t count)
{
    CRM_ASSERT(migration_files != NULL);
    CRM_ASSERT(count <= MAX_MIGRATIONS);

    for (size_t i = 0; i < count; i++) {
        free(migration_files[i]);
    }
}

CrmError migrations_run(Database *db, const char *migrations_dir)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(migrations_dir);


    int current_version = 0;
    CRM_CHECK(migrations_get_version(db, &current_version));
    log_info("Current schema version: %d", current_version);


    DIR *dir = opendir(migrations_dir);
    if (dir == NULL) {
        log_warn("No migrations directory: %s", migrations_dir);
        return CRM_OK;
    }


    char *migration_files[MAX_MIGRATIONS];
    size_t file_count = 0;

    CrmError err = collect_pending_migrations(dir, current_version, migration_files, &file_count);
    closedir(dir);

    if (err != CRM_OK) {
        cleanup_migration_files(migration_files, file_count);
        return err;
    }

    if (file_count == 0) {
        log_info("No pending migrations");
        return CRM_OK;
    }


    qsort(migration_files, file_count, sizeof(char *), migration_cmp);


    for (size_t i = 0; i < file_count && i < MAX_MIGRATIONS; i++) {
        err = apply_single_migration(db, migrations_dir, migration_files[i]);
        if (err != CRM_OK) {
            cleanup_migration_files(migration_files, file_count);
            return err;
        }
    }


    cleanup_migration_files(migration_files, file_count);
    return CRM_OK;
}
