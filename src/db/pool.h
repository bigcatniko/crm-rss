#ifndef CRM_DB_POOL_H
#define CRM_DB_POOL_H

/*
 * LifeCRM - Database Connection Pool
 *
 * Thread-safe pool of SQLite connections.
 * NASA Rule 3: All connections pre-allocated at init.
 * NASA Rule 6: Mutex-protected shared state.
 */

#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include "core/error.h"
#include "db/sqlite.h"
#include "config.h"

/* Connection pool structure */
typedef struct {
    Database *connections[CRM_DB_POOL_SIZE];
    int next_free[CRM_DB_POOL_SIZE];     /* Intrusive free list: next free index or -1 */
    int free_head;                        /* Head of free list (-1 if empty) */
    size_t size;                          /* Number of connections */
    pthread_mutex_t mutex;                /* Pool lock */
    pthread_cond_t available_cond;        /* Signal when connection available */
    int shutdown;                         /* Shutdown flag */
} DbPool;

/*
 * Initialize database connection pool.
 *
 * @param pool Pool structure to initialize
 * @param db_path Path to SQLite database file
 * @param pool_size Number of connections to create
 * @return CRM_OK on success
 *
 * @pre pool != NULL && db_path != NULL
 * @pre pool_size > 0 && pool_size <= CRM_DB_POOL_SIZE
 */
CrmError db_pool_init(DbPool *pool, const char *db_path, size_t pool_size);

/*
 * Destroy database connection pool.
 *
 * @param pool Pool to destroy
 */
void db_pool_destroy(DbPool *pool);

/*
 * Acquire a database connection from pool.
 * Blocks if all connections are in use.
 *
 * @param pool Pool to acquire from
 * @param out_db Output database handle
 * @return CRM_OK on success, CRM_ERR_SHUTDOWN if shutting down
 *
 * @pre pool != NULL && out_db != NULL
 * @post *out_db is valid and must be released with db_pool_release
 */
CrmError db_pool_acquire(DbPool *pool, Database **out_db);

/*
 * Release a database connection back to pool.
 *
 * @param pool Pool to release to
 * @param db Database handle to release
 *
 * @pre pool != NULL && db != NULL
 * @pre db was acquired from this pool
 */
void db_pool_release(DbPool *pool, Database *db);

/*
 * Get number of available connections.
 *
 * @param pool Pool to query
 * @return Number of available connections
 */
size_t db_pool_available_count(const DbPool *pool);

/*
 * Signal shutdown to waiting threads.
 *
 * @param pool Pool to shutdown
 */
void db_pool_shutdown(DbPool *pool);

#endif /* CRM_DB_POOL_H */
