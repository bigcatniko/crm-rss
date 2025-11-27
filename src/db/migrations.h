#ifndef CRM_DB_MIGRATIONS_H
#define CRM_DB_MIGRATIONS_H

/*
 * LifeCRM - Database Migrations
 *
 * Schema versioning and migration management.
 * Migrations are applied in order, tracked by version number.
 */

#include "core/error.h"
#include "db/sqlite.h"

/*
 * Initialize schema from scratch (first run).
 *
 * @param db Database handle
 * @param schema_path Path to schema.sql
 * @return CRM_OK on success
 */
CrmError migrations_init_schema(Database *db, const char *schema_path);

/*
 * Get current schema version.
 *
 * @param db Database handle
 * @param out_version Output version number (0 if not initialized)
 * @return CRM_OK on success
 */
CrmError migrations_get_version(Database *db, int *out_version);

/*
 * Run pending migrations.
 *
 * @param db Database handle
 * @param migrations_dir Directory containing migration SQL files
 * @return CRM_OK on success
 */
CrmError migrations_run(Database *db, const char *migrations_dir);

/*
 * Check if database needs initialization or migration.
 *
 * @param db Database handle
 * @param out_needs_init Output: true if schema needs initialization
 * @param out_needs_migration Output: true if migrations are pending
 * @return CRM_OK on success
 */
CrmError migrations_check(Database *db, int *out_needs_init, int *out_needs_migration);

#endif /* CRM_DB_MIGRATIONS_H */
