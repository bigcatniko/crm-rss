#ifndef CRM_CORE_THREAD_H
#define CRM_CORE_THREAD_H

/*
 * LifeCRM - Threading Infrastructure
 *
 * Thread-local arenas and worker thread pool.
 * NASA Rule 3: All memory pre-allocated at init.
 * NASA Rule 6: Minimal global state, all documented.
 */

#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include "error.h"
#include "arena.h"
#include "config.h"

/* Forward declarations */
typedef struct ThreadPool ThreadPool;
typedef struct WorkQueue WorkQueue;
typedef struct WorkItem WorkItem;

/*
 * Thread-local arena accessor.
 * Each worker thread has its own arena to avoid contention.
 *
 * @return Pointer to current thread's arena, or NULL if not in worker thread
 */
Arena *thread_arena_get(void);

/*
 * Initialize thread-local arena for current thread.
 * Called once per worker thread at startup.
 *
 * @param storage Pre-allocated storage for this thread's arena
 * @param storage_size Size of storage in bytes
 * @return CRM_OK on success
 */
CrmError thread_arena_init(void *storage, size_t storage_size);

/*
 * Reset thread-local arena for reuse.
 * Called after each request is processed.
 */
void thread_arena_reset(void);

/*
 * Work item - represents a connection to process.
 */
struct WorkItem {
    int client_fd;              /* Client socket file descriptor */
    void *user_data;            /* Optional handler context */
};

/*
 * Work queue - thread-safe queue for dispatching work to workers.
 */
struct WorkQueue {
    WorkItem items[CRM_WORK_QUEUE_SIZE];
    size_t head;                /* Read position */
    size_t tail;                /* Write position */
    size_t count;               /* Current item count */
    pthread_mutex_t mutex;      /* Queue lock */
    pthread_cond_t not_empty;   /* Signal when items available */
    pthread_cond_t not_full;    /* Signal when space available */
    int shutdown;               /* Shutdown flag */
};

/*
 * Initialize work queue.
 *
 * @param queue Queue to initialize
 * @return CRM_OK on success
 */
CrmError work_queue_init(WorkQueue *queue);

/*
 * Destroy work queue.
 *
 * @param queue Queue to destroy
 */
void work_queue_destroy(WorkQueue *queue);

/*
 * Push work item to queue (blocking if full).
 *
 * @param queue Queue to push to
 * @param item Work item to add
 * @return CRM_OK on success, CRM_ERR_SHUTDOWN if shutting down
 */
CrmError work_queue_push(WorkQueue *queue, const WorkItem *item);

/*
 * Pop work item from queue (blocking if empty).
 *
 * @param queue Queue to pop from
 * @param out_item Output work item
 * @return CRM_OK on success, CRM_ERR_SHUTDOWN if shutting down
 */
CrmError work_queue_pop(WorkQueue *queue, WorkItem *out_item);

/*
 * Signal shutdown to all waiting threads.
 *
 * @param queue Queue to shutdown
 */
void work_queue_shutdown(WorkQueue *queue);

/*
 * Worker function signature.
 */
typedef void (*WorkerFunc)(WorkItem *item, void *context);

/*
 * Thread pool structure.
 */
struct ThreadPool {
    pthread_t threads[CRM_THREAD_COUNT];
    uint8_t arena_storage[CRM_THREAD_COUNT][CRM_THREAD_ARENA_SIZE];
    WorkQueue *queue;           /* Shared work queue */
    WorkerFunc worker_func;     /* Function to process work items */
    void *worker_context;       /* Context passed to worker function */
    size_t thread_count;        /* Number of active threads */
    int running;                /* Pool running flag */
};

/*
 * Create thread pool.
 *
 * @param pool Pool structure to initialize
 * @param queue Work queue for the pool
 * @param worker_func Function to process work items
 * @param worker_context Context passed to worker function
 * @return CRM_OK on success
 */
CrmError thread_pool_create(ThreadPool *pool, WorkQueue *queue,
                            WorkerFunc worker_func, void *worker_context);

/*
 * Stop thread pool and wait for threads to finish.
 *
 * @param pool Pool to stop
 */
void thread_pool_destroy(ThreadPool *pool);

/*
 * Get number of active threads.
 *
 * @param pool Pool to query
 * @return Number of running threads
 */
size_t thread_pool_active_count(const ThreadPool *pool);

#endif /* CRM_CORE_THREAD_H */
