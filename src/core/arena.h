#ifndef CRM_CORE_ARENA_H
#define CRM_CORE_ARENA_H

/*
 * LifeCRM - Arena Allocator
 *
 * Usage:
 *   Arena arena;
 *   arena_init(&arena, buffer, buffer_size);
 *   void *ptr = arena_alloc(&arena, size, alignment);
 *   arena_reset(&arena);
 */

#include <stddef.h>
#include <stdint.h>
#include "error.h"

typedef struct {
    uint8_t *base;      /* Start of memory region */
    size_t size;        /* Total size in bytes */
    size_t offset;      /* Current allocation offset */
    size_t peak;        /* High water mark for debugging */
} Arena;

/*
 * Initialize arena with pre-allocated buffer.
 *
 * @param arena Arena to initialize (non-null)
 * @param buffer Pre-allocated memory (non-null, size >= 1)
 * @param size Size of buffer in bytes
 * @return CRM_OK on success
 *
 * @pre arena != NULL && buffer != NULL && size > 0
 * @post arena is ready for allocations
 */
CrmError arena_init(Arena *arena, void *buffer, size_t size);

/*
 * Allocate memory from arena.
 *
 * @param arena Arena to allocate from (non-null, initialized)
 * @param size Bytes to allocate
 * @param align Alignment (must be power of 2)
 * @return Pointer to allocated memory, or NULL if arena exhausted
 *
 * @pre arena != NULL && size > 0 && align is power of 2
 * @post returned pointer is aligned to `align` bytes
 */
void *arena_alloc(Arena *arena, size_t size, size_t align);

/*
 * Reset arena for reuse (no memory freed).
 *
 * @param arena Arena to reset (non-null)
 *
 * @pre arena != NULL
 * @post arena->offset == 0, memory can be reused
 */
void arena_reset(Arena *arena);

/*
 * Secure reset - zeroes memory before resetting.
 * Use when arena contained sensitive data (passwords, tokens, etc.)
 *
 * @param arena Arena to reset (non-null)
 *
 * @pre arena != NULL
 * @post arena->offset == 0, all memory zeroed
 */
void arena_reset_secure(Arena *arena);

/*
 * Get remaining capacity.
 *
 * @param arena Arena to query (non-null)
 * @return Bytes remaining
 */
size_t arena_remaining(const Arena *arena);

/*
 * Convenience macro for aligned allocation.
 */
#define ARENA_ALLOC(arena, type) \
    ((type *)arena_alloc((arena), sizeof(type), _Alignof(type)))

#define ARENA_ALLOC_ARRAY(arena, type, count) \
    ((type *)arena_alloc((arena), sizeof(type) * (count), _Alignof(type)))

#endif /* CRM_CORE_ARENA_H */
