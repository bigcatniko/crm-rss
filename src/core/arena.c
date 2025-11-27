#include "core/arena.h"
#include <string.h>

static inline size_t align_up(size_t value, size_t align)
{
    CRM_ASSERT(align > 0);
    CRM_ASSERT((align & (align - 1)) == 0);

    return (value + align - 1) & ~(align - 1);
}

CrmError arena_init(Arena * restrict arena, void * restrict buffer, size_t size)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(buffer);
    CRM_ASSERT(size > 0);

    arena->base = (uint8_t *)buffer;
    arena->size = size;
    arena->offset = 0;
    arena->peak = 0;

    memset(buffer, 0, size);

    return CRM_OK;
}

void *arena_alloc(Arena * restrict arena, size_t size, size_t align)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(arena->base != NULL);
    CRM_ASSERT(size > 0);
    CRM_ASSERT(align > 0);
    CRM_ASSERT((align & (align - 1)) == 0);

    size_t aligned_offset = align_up(arena->offset, align);

    if (aligned_offset > arena->size) {
        return NULL;
    }

    if (size > arena->size - aligned_offset) {
        return NULL;
    }

    void *ptr = arena->base + aligned_offset;
    arena->offset = aligned_offset + size;

    if (arena->offset > arena->peak) {
        arena->peak = arena->offset;
    }

    return ptr;
}

void arena_reset(Arena *arena)
{
    CRM_ASSERT(arena != NULL);

    arena->offset = 0;
}

void arena_reset_secure(Arena *arena)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(arena->base != NULL);

    if (arena->offset > 0) {
        volatile uint8_t *p = arena->base;
        for (size_t i = 0; i < arena->offset; i++) {
            p[i] = 0;
        }
    }

    arena->offset = 0;
}

size_t arena_remaining(const Arena *arena)
{
    CRM_ASSERT(arena != NULL);

    return arena->size - arena->offset;
}
