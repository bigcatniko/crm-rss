#include "core/thread.h"
#include "util/log.h"
#include "config.h"

#include <string.h>
#include <unistd.h>

static __thread Arena *tls_arena = NULL;
static __thread uint8_t *tls_arena_storage = NULL;
static __thread Arena tls_arena_instance;

Arena *thread_arena_get(void)
{
    return tls_arena;
}

CrmError thread_arena_init(void *storage, size_t storage_size)
{
    CRM_CHECK_NULL(storage);
    CRM_ASSERT(storage_size > 0);

    tls_arena_storage = (uint8_t *)storage;
    CRM_CHECK(arena_init(&tls_arena_instance, storage, storage_size));
    tls_arena = &tls_arena_instance;

    log_debug("Thread arena initialized: %zu bytes", storage_size);
    return CRM_OK;
}

void thread_arena_reset(void)
{
    if (tls_arena != NULL) {
        arena_reset(tls_arena);
    }
}

CrmError work_queue_init(WorkQueue *queue)
{
    CRM_CHECK_NULL(queue);

    memset(queue, 0, sizeof(WorkQueue));
    queue->head = 0;
    queue->tail = 0;
    queue->count = 0;
    queue->shutdown = 0;

    int rc = pthread_mutex_init(&queue->mutex, NULL);
    if (rc != 0) {
        return CRM_ERR_INTERNAL;
    }

    rc = pthread_cond_init(&queue->not_empty, NULL);
    if (rc != 0) {
        pthread_mutex_destroy(&queue->mutex);
        return CRM_ERR_INTERNAL;
    }

    rc = pthread_cond_init(&queue->not_full, NULL);
    if (rc != 0) {
        pthread_cond_destroy(&queue->not_empty);
        pthread_mutex_destroy(&queue->mutex);
        return CRM_ERR_INTERNAL;
    }

    log_debug("Work queue initialized: capacity %d", CRM_WORK_QUEUE_SIZE);
    return CRM_OK;
}

void work_queue_destroy(WorkQueue *queue)
{
    if (queue == NULL) {
        return;
    }

    pthread_cond_destroy(&queue->not_full);
    pthread_cond_destroy(&queue->not_empty);
    pthread_mutex_destroy(&queue->mutex);
}

CrmError work_queue_push(WorkQueue *queue, const WorkItem *item)
{
    CRM_CHECK_NULL(queue);
    CRM_CHECK_NULL(item);

    (void)pthread_mutex_lock(&queue->mutex);

    while (queue->count >= CRM_WORK_QUEUE_SIZE && !queue->shutdown) {
        (void)pthread_cond_wait(&queue->not_full, &queue->mutex);
    }

    if (queue->shutdown) {
        (void)pthread_mutex_unlock(&queue->mutex);
        return CRM_ERR_SHUTDOWN;
    }

    queue->items[queue->tail] = *item;
    queue->tail = (queue->tail + 1) % CRM_WORK_QUEUE_SIZE;
    queue->count++;

    (void)pthread_cond_signal(&queue->not_empty);
    (void)pthread_mutex_unlock(&queue->mutex);

    return CRM_OK;
}

CrmError work_queue_pop(WorkQueue *queue, WorkItem *out_item)
{
    CRM_CHECK_NULL(queue);
    CRM_CHECK_NULL(out_item);

    (void)pthread_mutex_lock(&queue->mutex);

    while (queue->count == 0 && !queue->shutdown) {
        (void)pthread_cond_wait(&queue->not_empty, &queue->mutex);
    }

    if (queue->shutdown && queue->count == 0) {
        (void)pthread_mutex_unlock(&queue->mutex);
        return CRM_ERR_SHUTDOWN;
    }

    *out_item = queue->items[queue->head];
    queue->head = (queue->head + 1) % CRM_WORK_QUEUE_SIZE;
    queue->count--;

    (void)pthread_cond_signal(&queue->not_full);
    (void)pthread_mutex_unlock(&queue->mutex);

    return CRM_OK;
}

void work_queue_shutdown(WorkQueue *queue)
{
    if (queue == NULL) {
        return;
    }

    (void)pthread_mutex_lock(&queue->mutex);
    queue->shutdown = 1;
    (void)pthread_cond_broadcast(&queue->not_empty);
    (void)pthread_cond_broadcast(&queue->not_full);
    (void)pthread_mutex_unlock(&queue->mutex);

    log_debug("Work queue shutdown signaled");
}

typedef struct {
    ThreadPool *pool;
    size_t thread_index;
} WorkerContext;

static void *worker_thread_entry(void *arg)
{
    WorkerContext *ctx = (WorkerContext *)arg;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->pool != NULL);

    ThreadPool *pool = ctx->pool;
    size_t index = ctx->thread_index;

    log_info("Worker thread %zu started", index);

    CrmError err = thread_arena_init(pool->arena_storage[index],
                                     CRM_THREAD_ARENA_SIZE);
    if (err != CRM_OK) {
        log_error("Failed to initialize thread arena for worker %zu", index);
        return NULL;
    }

    while (pool->running) {
        WorkItem item;
        err = work_queue_pop(pool->queue, &item);

        if (err == CRM_ERR_SHUTDOWN) {
            break;
        }

        if (err == CRM_OK && pool->worker_func != NULL) {
            thread_arena_reset();

            pool->worker_func(&item, pool->worker_context);
        }
    }

    log_info("Worker thread %zu stopped", index);
    return NULL;
}

static WorkerContext g_worker_contexts[CRM_THREAD_COUNT];

CrmError thread_pool_create(ThreadPool *pool, WorkQueue *queue,
                            WorkerFunc worker_func, void *worker_context)
{
    CRM_CHECK_NULL(pool);
    CRM_CHECK_NULL(queue);
    CRM_CHECK_NULL(worker_func);

    memset(pool, 0, sizeof(ThreadPool));
    pool->queue = queue;
    pool->worker_func = worker_func;
    pool->worker_context = worker_context;
    pool->thread_count = 0;
    pool->running = 1;

    for (size_t i = 0; i < CRM_THREAD_COUNT; i++) {
        g_worker_contexts[i].pool = pool;
        g_worker_contexts[i].thread_index = i;

        int rc = pthread_create(&pool->threads[i], NULL,
                               worker_thread_entry, &g_worker_contexts[i]);
        if (rc != 0) {
            log_error("Failed to create worker thread %zu", i);
            pool->running = 0;
            work_queue_shutdown(queue);
            for (size_t j = 0; j < i; j++) {
                (void)pthread_join(pool->threads[j], NULL);
            }
            return CRM_ERR_INTERNAL;
        }
        pool->thread_count++;
    }

    log_info("Thread pool created: %zu workers", pool->thread_count);
    return CRM_OK;
}

void thread_pool_destroy(ThreadPool *pool)
{
    if (pool == NULL || !pool->running) {
        return;
    }

    log_info("Stopping thread pool...");

    pool->running = 0;
    work_queue_shutdown(pool->queue);

    for (size_t i = 0; i < pool->thread_count; i++) {
        (void)pthread_join(pool->threads[i], NULL);
    }

    pool->thread_count = 0;
    log_info("Thread pool stopped");
}

size_t thread_pool_active_count(const ThreadPool *pool)
{
    CRM_ASSERT(pool != NULL);
    return pool->thread_count;
}
