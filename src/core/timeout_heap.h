/**
 * timeout_heap.h - Min-heap for O(log n) connection timeout management
 *
 * Fixed-size binary min-heap that tracks connection timeouts. Maintains
 * soonest-to-expire timeout at the root for efficient timeout checking.
 *
 * NASA Power of Ten Compliance:
 * - Rule 2: All loops bounded by CRM_MAX_CONNECTIONS
 * - Rule 3: No dynamic memory allocation
 * - Rule 5: Assertions on all operations
 */

#ifndef TIMEOUT_HEAP_H
#define TIMEOUT_HEAP_H

#include <stddef.h>
#include <time.h>
#include <stdbool.h>
#include "config.h"  /* Get CRM_MAX_CONNECTIONS from central config */

/**
 * TimeoutEntry - Single heap entry tracking one connection's timeout
 */
typedef struct {
    int conn_index;      /* Index into connections array [0, CRM_MAX_CONNECTIONS) */
    time_t expiry;       /* Absolute time when connection times out */
} TimeoutEntry;

/**
 * TimeoutHeap - Min-heap maintaining connection timeouts by expiry time
 *
 * Invariants:
 * - entries[0..size-1] forms a valid min-heap ordered by expiry
 * - For all i: entries[i].expiry <= entries[2*i+1].expiry (left child)
 * - For all i: entries[i].expiry <= entries[2*i+2].expiry (right child)
 * - conn_to_heap maps connection index to heap position (-1 if not present)
 * - size <= CRM_MAX_CONNECTIONS
 */
typedef struct {
    TimeoutEntry entries[CRM_MAX_CONNECTIONS];      /* Heap storage */
    int conn_to_heap[CRM_MAX_CONNECTIONS];          /* Reverse index: conn -> heap pos */
    size_t size;                                     /* Current number of entries */
} TimeoutHeap;

/**
 * timeout_heap_init - Initialize empty heap
 * @heap: Heap to initialize (non-NULL)
 *
 * Complexity: O(n) where n = CRM_MAX_CONNECTIONS
 * Side effects: Zeros all heap memory
 */
void timeout_heap_init(TimeoutHeap *heap);

/**
 * timeout_heap_push - Insert new timeout entry
 * @heap: Target heap (non-NULL)
 * @conn_index: Connection array index [0, CRM_MAX_CONNECTIONS)
 * @expiry: Absolute timeout timestamp
 *
 * Returns: true on success, false if heap full or connection already present
 * Complexity: O(log n) where n = current heap size
 * Side effects: Modifies heap structure, updates conn_to_heap mapping
 */
bool timeout_heap_push(TimeoutHeap *heap, int conn_index, time_t expiry);

/**
 * timeout_heap_pop - Remove and return minimum (soonest) timeout
 * @heap: Source heap (non-NULL)
 * @out_entry: Receives popped entry (non-NULL)
 *
 * Returns: true on success, false if heap empty
 * Complexity: O(log n)
 * Side effects: Removes root, restructures heap, clears conn_to_heap mapping
 */
bool timeout_heap_pop(TimeoutHeap *heap, TimeoutEntry *out_entry);

/**
 * timeout_heap_peek - Get minimum timeout without removing
 * @heap: Source heap (non-NULL)
 * @out_entry: Receives minimum entry (non-NULL)
 *
 * Returns: true on success, false if heap empty
 * Complexity: O(1)
 * Side effects: None
 */
bool timeout_heap_peek(const TimeoutHeap *heap, TimeoutEntry *out_entry);

/**
 * timeout_heap_remove - Remove entry by connection index
 * @heap: Target heap (non-NULL)
 * @conn_index: Connection to remove [0, CRM_MAX_CONNECTIONS)
 *
 * Returns: true if found and removed, false if not present
 * Complexity: O(log n) - O(1) lookup via conn_to_heap, O(log n) restructure
 * Side effects: Restructures heap, clears conn_to_heap mapping
 * Use case: Connection closed before timeout expired
 */
bool timeout_heap_remove(TimeoutHeap *heap, int conn_index);

/**
 * timeout_heap_update - Update timeout for existing connection
 * @heap: Target heap (non-NULL)
 * @conn_index: Connection to update [0, CRM_MAX_CONNECTIONS)
 * @new_expiry: New timeout timestamp
 *
 * Returns: true on success, false if connection not in heap
 * Complexity: O(log n) - O(1) lookup, O(log n) reheapify
 * Side effects: Restructures heap to maintain invariants
 * Use case: Connection receives activity, timeout extended
 */
bool timeout_heap_update(TimeoutHeap *heap, int conn_index, time_t new_expiry);

/**
 * timeout_heap_is_empty - Check if heap contains entries
 * @heap: Heap to check (non-NULL)
 *
 * Returns: true if size == 0
 * Complexity: O(1)
 */
static inline bool timeout_heap_is_empty(const TimeoutHeap *heap) {
    return heap->size == 0;
}

/**
 * timeout_heap_is_full - Check if heap at capacity
 * @heap: Heap to check (non-NULL)
 *
 * Returns: true if size == CRM_MAX_CONNECTIONS
 * Complexity: O(1)
 */
static inline bool timeout_heap_is_full(const TimeoutHeap *heap) {
    return heap->size >= CRM_MAX_CONNECTIONS;
}

/**
 * timeout_heap_size - Get current number of entries
 * @heap: Heap to query (non-NULL)
 *
 * Returns: Number of active timeout entries
 * Complexity: O(1)
 */
static inline size_t timeout_heap_size(const TimeoutHeap *heap) {
    return heap->size;
}

#endif /* TIMEOUT_HEAP_H */
