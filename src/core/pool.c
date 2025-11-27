#include "core/pool.h"
#include <string.h>

#define MIN_OBJ_SIZE sizeof(void *)

static size_t align_size(size_t size, size_t align)
{
    CRM_ASSERT(align > 0);
    CRM_ASSERT((align & (align - 1)) == 0);

    return (size + align - 1) & ~(align - 1);
}

CrmError pool_init(Pool *pool, void *storage, size_t storage_size,
                   size_t obj_size, size_t obj_align)
{
    CRM_CHECK_NULL(pool);
    CRM_CHECK_NULL(storage);
    CRM_ASSERT(storage_size > 0);
    CRM_ASSERT(obj_size > 0);
    CRM_ASSERT(obj_align > 0);
    CRM_ASSERT((obj_align & (obj_align - 1)) == 0);

    if (obj_size < MIN_OBJ_SIZE) {
        obj_size = MIN_OBJ_SIZE;
    }

    size_t aligned_size = align_size(obj_size, obj_align);

    size_t capacity = storage_size / aligned_size;
    if (capacity == 0) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    pool->storage = (uint8_t *)storage;
    pool->storage_size = storage_size;
    pool->obj_size = aligned_size;
    pool->capacity = capacity;
    pool->count = 0;

    pool->free_list = NULL;
    for (size_t i = 0; i < capacity; i++) {
        void *obj = pool->storage + (i * aligned_size);
        *(void **)obj = pool->free_list;
        pool->free_list = obj;
    }

    memset(storage, 0, storage_size);

    pool->free_list = NULL;
    for (size_t i = 0; i < capacity; i++) {
        void *obj = pool->storage + (i * aligned_size);
        *(void **)obj = pool->free_list;
        pool->free_list = obj;
    }

    CRM_ASSERT(pool->free_list != NULL);
    CRM_ASSERT(pool->count == 0);
    return CRM_OK;
}

inline void *pool_alloc(Pool *pool)
{
    CRM_ASSERT(pool != NULL);
    CRM_ASSERT(pool->storage != NULL);

    if (pool->free_list == NULL) {
        return NULL;
    }

    void *obj = pool->free_list;
    pool->free_list = *(void **)obj;
    pool->count++;

    memset(obj, 0, pool->obj_size);

    CRM_ASSERT(pool_owns(pool, obj));
    return obj;
}

void pool_free(Pool *pool, void *ptr)
{
    CRM_ASSERT(pool != NULL);
    CRM_ASSERT(ptr != NULL);
    CRM_ASSERT(pool_owns(pool, ptr));
    CRM_ASSERT(pool->count > 0);

    *(void **)ptr = pool->free_list;
    pool->free_list = ptr;
    pool->count--;
}

void pool_reset(Pool *pool)
{
    CRM_ASSERT(pool != NULL);
    CRM_ASSERT(pool->storage != NULL);

    pool->free_list = NULL;
    pool->count = 0;

    for (size_t i = 0; i < pool->capacity; i++) {
        void *obj = pool->storage + (i * pool->obj_size);
        *(void **)obj = pool->free_list;
        pool->free_list = obj;
    }

    CRM_ASSERT(pool->count == 0);
    CRM_ASSERT(pool->free_list != NULL);
}

size_t pool_count(const Pool *pool)
{
    CRM_ASSERT(pool != NULL);
    return pool->count;
}

size_t pool_remaining(const Pool *pool)
{
    CRM_ASSERT(pool != NULL);
    CRM_ASSERT(pool->capacity >= pool->count);
    return pool->capacity - pool->count;
}

int pool_owns(const Pool *pool, const void *ptr)
{
    CRM_ASSERT(pool != NULL);

    if (ptr == NULL) {
        return 0;
    }

    const uint8_t *p = (const uint8_t *)ptr;
    const uint8_t *start = pool->storage;
    const uint8_t *end = pool->storage + (pool->capacity * pool->obj_size);

    if (p < start || p >= end) {
        return 0;
    }

    size_t offset = (size_t)(p - start);
    return (offset % pool->obj_size) == 0;
}
