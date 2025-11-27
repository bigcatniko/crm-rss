
#include "db/pool.h"
#include "util/log.h"

#include <string.h>

CrmError db_pool_init(DbPool *pool, const char *db_path, size_t pool_size)
{
    CRM_CHECK_NULL(pool);
    CRM_CHECK_NULL(db_path);
    CRM_ASSERT(pool_size > 0);
    CRM_ASSERT(pool_size <= CRM_DB_POOL_SIZE);

    memset(pool, 0, sizeof(DbPool));
    pool->size = pool_size;
    pool->shutdown = 0;
    pool->free_head = -1;


    int rc = pthread_mutex_init(&pool->mutex, NULL);
    if (rc != 0) {
        log_error("Failed to initialize pool mutex");
        return CRM_ERR_INTERNAL;
    }

    rc = pthread_cond_init(&pool->available_cond, NULL);
    if (rc != 0) {
        pthread_mutex_destroy(&pool->mutex);
        log_error("Failed to initialize pool condition");
        return CRM_ERR_INTERNAL;
    }


    for (size_t i = 0; i < pool_size; i++) {
        CrmError err = db_open_pooled(db_path, &pool->connections[i]);
        if (err != CRM_OK) {
            log_error("Failed to open database connection %zu", i);

            for (size_t j = 0; j < i; j++) {
                db_close(pool->connections[j]);
            }
            pthread_cond_destroy(&pool->available_cond);
            pthread_mutex_destroy(&pool->mutex);
            return err;
        }

        pool->next_free[i] = pool->free_head;
        pool->free_head = (int)i;
    }


    CRM_ASSERT(pool->free_head >= 0 && (size_t)pool->free_head < pool->size);

    log_info("Database pool initialized: %zu connections to %s", pool_size, db_path);
    return CRM_OK;
}

void db_pool_destroy(DbPool *pool)
{
    if (pool == NULL) {
        return;
    }


    db_pool_shutdown(pool);


    for (size_t i = 0; i < pool->size; i++) {
        if (pool->connections[i] != NULL) {
            db_close(pool->connections[i]);
            pool->connections[i] = NULL;
        }
    }

    pthread_cond_destroy(&pool->available_cond);
    pthread_mutex_destroy(&pool->mutex);

    log_info("Database pool destroyed");
}

CrmError db_pool_acquire(DbPool *pool, Database **out_db)
{
    CRM_CHECK_NULL(pool);
    CRM_CHECK_NULL(out_db);

    (void)pthread_mutex_lock(&pool->mutex);


    while (!pool->shutdown) {

        if (pool->free_head >= 0) {

            int idx = pool->free_head;
            CRM_ASSERT(idx >= 0 && (size_t)idx < pool->size);

            pool->free_head = pool->next_free[idx];
            pool->next_free[idx] = -1;

            *out_db = pool->connections[idx];
            CRM_ASSERT(*out_db != NULL);


            db_set_pool_index(*out_db, idx);

            (void)pthread_mutex_unlock(&pool->mutex);
            return CRM_OK;
        }


        (void)pthread_cond_wait(&pool->available_cond, &pool->mutex);
    }

    (void)pthread_mutex_unlock(&pool->mutex);
    return CRM_ERR_SHUTDOWN;
}

void db_pool_release(DbPool *pool, Database *db)
{
    CRM_ASSERT(pool != NULL);
    CRM_ASSERT(db != NULL);

    (void)pthread_mutex_lock(&pool->mutex);


    int idx = db_get_pool_index(db);


    CRM_ASSERT(idx >= 0 && (size_t)idx < pool->size && "Invalid pool index");
    CRM_ASSERT(pool->connections[idx] == db && "Pool index mismatch");

    CRM_ASSERT(pool->next_free[idx] == -1 && "Connection already released");


    pool->next_free[idx] = pool->free_head;
    pool->free_head = idx;


    (void)pthread_cond_signal(&pool->available_cond);
    (void)pthread_mutex_unlock(&pool->mutex);
}

size_t db_pool_available_count(const DbPool *pool)
{
    CRM_ASSERT(pool != NULL);

    size_t count = 0;


    int idx = pool->free_head;
    while (idx >= 0) {
        CRM_ASSERT((size_t)idx < pool->size);
        count++;
        idx = pool->next_free[idx];

        CRM_ASSERT(count <= pool->size && "Free list cycle detected");
    }
    return count;
}

void db_pool_shutdown(DbPool *pool)
{
    if (pool == NULL) {
        return;
    }

    (void)pthread_mutex_lock(&pool->mutex);
    pool->shutdown = 1;

    (void)pthread_cond_broadcast(&pool->available_cond);
    (void)pthread_mutex_unlock(&pool->mutex);

    log_debug("Database pool shutdown signaled");
}
