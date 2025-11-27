#ifndef CRM_CORE_POOL_H
#define CRM_CORE_POOL_H

/*
 * LifeCRM - Pool Allocator
 *
 * Fixed-size object pool with O(1) alloc/free.
 * NASA Rule 3: All memory pre-allocated at init.
 *
 * Usage:
 *   Pool pool;
 *   pool_init(&pool, storage, storage_size, sizeof(MyStruct), _Alignof(MyStruct));
 *   MyStruct *obj = pool_alloc(&pool);
 *   pool_free(&pool, obj);
 */

#include <stddef.h>
#include <stdint.h>
#include "error.h"

typedef struct {
    uint8_t *storage;       /* Pre-allocated memory block */
    size_t storage_size;    /* Total storage size */
    size_t obj_size;        /* Size of each object (aligned) */
    size_t capacity;        /* Maximum number of objects */
    size_t count;           /* Current allocated count */
    void *free_list;        /* Head of free list (intrusive) */
} Pool;

/*
 * Initialize pool with pre-allocated storage.
 *
 * @param pool Pool to initialize
 * @param storage Pre-allocated memory block
 * @param storage_size Size of storage in bytes
 * @param obj_size Size of each object
 * @param obj_align Alignment requirement of objects
 * @return CRM_OK on success
 *
 * @pre pool != NULL && storage != NULL
 * @pre storage_size >= obj_size
 * @post pool is ready for allocations
 */
CrmError pool_init(Pool *pool, void *storage, size_t storage_size,
                   size_t obj_size, size_t obj_align);

/*
 * Allocate object from pool.
 *
 * @param pool Initialized pool
 * @return Pointer to object, or NULL if pool exhausted
 *
 * @pre pool != NULL
 * @post returned pointer is aligned to obj_align
 */
void *pool_alloc(Pool *pool);

/*
 * Return object to pool.
 *
 * @param pool Pool that owns the object
 * @param ptr Object to return (must be from this pool)
 *
 * @pre pool != NULL && ptr != NULL
 * @pre ptr was allocated from this pool
 */
void pool_free(Pool *pool, void *ptr);

/*
 * Reset pool to initial state.
 * All objects considered freed.
 *
 * @param pool Pool to reset
 */
void pool_reset(Pool *pool);

/*
 * Get number of allocated objects.
 */
size_t pool_count(const Pool *pool);

/*
 * Get remaining capacity.
 */
size_t pool_remaining(const Pool *pool);

/*
 * Check if pointer belongs to this pool.
 */
int pool_owns(const Pool *pool, const void *ptr);

/*
 * Convenience macro for typed pool operations.
 */
#define POOL_ALLOC(pool, type) ((type *)pool_alloc(pool))

#endif /* CRM_CORE_POOL_H */
