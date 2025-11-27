#include "timeout_heap.h"
#include <assert.h>
#include <string.h>

#define PARENT(i)      (((i) - 1) / 2)
#define LEFT_CHILD(i)  (2 * (i) + 1)
#define RIGHT_CHILD(i) (2 * (i) + 2)

#define NOT_IN_HEAP    (-1)

static inline void heap_swap(TimeoutHeap *heap, size_t i, size_t j) {
    assert(heap != NULL);
    assert(i < heap->size);
    assert(j < heap->size);

    TimeoutEntry tmp = heap->entries[i];
    heap->entries[i] = heap->entries[j];
    heap->entries[j] = tmp;

    heap->conn_to_heap[heap->entries[i].conn_index] = (int)i;
    heap->conn_to_heap[heap->entries[j].conn_index] = (int)j;
}

static void heap_bubble_up(TimeoutHeap *heap, size_t pos) {
    assert(heap != NULL);
    assert(pos < heap->size);

    size_t iterations = 0;
    const size_t MAX_ITERATIONS = 32;

    while (pos > 0 && iterations < MAX_ITERATIONS) {
        size_t parent = PARENT(pos);

        if (heap->entries[pos].expiry >= heap->entries[parent].expiry) {
            break;
        }

        heap_swap(heap, pos, parent);
        pos = parent;
        iterations++;
    }

    assert(iterations < MAX_ITERATIONS);
}

static void heap_bubble_down(TimeoutHeap *heap, size_t pos) {
    assert(heap != NULL);
    assert(pos < heap->size);

    size_t iterations = 0;
    const size_t MAX_ITERATIONS = 32;

    while (iterations < MAX_ITERATIONS) {
        size_t left = LEFT_CHILD(pos);
        size_t right = RIGHT_CHILD(pos);
        size_t smallest = pos;

        if (left < heap->size &&
            heap->entries[left].expiry < heap->entries[smallest].expiry) {
            smallest = left;
        }

        if (right < heap->size &&
            heap->entries[right].expiry < heap->entries[smallest].expiry) {
            smallest = right;
        }

        if (smallest == pos) {
            break;
        }

        heap_swap(heap, pos, smallest);
        pos = smallest;
        iterations++;
    }

    assert(iterations < MAX_ITERATIONS);
}

void timeout_heap_init(TimeoutHeap *heap) {
    assert(heap != NULL);

    memset(heap, 0, sizeof(*heap));

    size_t i;
    for (i = 0; i < CRM_MAX_CONNECTIONS; i++) {
        heap->conn_to_heap[i] = NOT_IN_HEAP;
    }

    heap->size = 0;
}

bool timeout_heap_push(TimeoutHeap *heap, int conn_index, time_t expiry) {
    assert(heap != NULL);
    assert(conn_index >= 0 && conn_index < CRM_MAX_CONNECTIONS);

    if (heap->size >= CRM_MAX_CONNECTIONS) {
        return false;
    }

    if (heap->conn_to_heap[conn_index] != NOT_IN_HEAP) {
        return false;
    }

    size_t pos = heap->size;
    heap->entries[pos].conn_index = conn_index;
    heap->entries[pos].expiry = expiry;
    heap->conn_to_heap[conn_index] = (int)pos;
    heap->size++;

    heap_bubble_up(heap, pos);

    return true;
}

bool timeout_heap_pop(TimeoutHeap *heap, TimeoutEntry *out_entry) {
    assert(heap != NULL);
    assert(out_entry != NULL);

    if (heap->size == 0) {
        return false;
    }

    *out_entry = heap->entries[0];

    heap->conn_to_heap[out_entry->conn_index] = NOT_IN_HEAP;

    heap->size--;

    if (heap->size > 0) {
        heap->entries[0] = heap->entries[heap->size];
        heap->conn_to_heap[heap->entries[0].conn_index] = 0;

        heap_bubble_down(heap, 0);
    }

    return true;
}

bool timeout_heap_peek(const TimeoutHeap *heap, TimeoutEntry *out_entry) {
    assert(heap != NULL);
    assert(out_entry != NULL);

    if (heap->size == 0) {
        return false;
    }

    *out_entry = heap->entries[0];
    return true;
}

bool timeout_heap_remove(TimeoutHeap *heap, int conn_index) {
    assert(heap != NULL);
    assert(conn_index >= 0 && conn_index < CRM_MAX_CONNECTIONS);

    int heap_pos = heap->conn_to_heap[conn_index];

    if (heap_pos == NOT_IN_HEAP) {
        return false;
    }

    assert(heap_pos >= 0 && (size_t)heap_pos < heap->size);
    assert(heap->entries[heap_pos].conn_index == conn_index);

    heap->conn_to_heap[conn_index] = NOT_IN_HEAP;

    heap->size--;

    if ((size_t)heap_pos == heap->size) {
        return true;
    }

    time_t old_expiry = heap->entries[heap_pos].expiry;
    heap->entries[heap_pos] = heap->entries[heap->size];
    heap->conn_to_heap[heap->entries[heap_pos].conn_index] = heap_pos;

    time_t new_expiry = heap->entries[heap_pos].expiry;

    if (new_expiry < old_expiry) {
        heap_bubble_up(heap, (size_t)heap_pos);
    } else {
        heap_bubble_down(heap, (size_t)heap_pos);
    }

    return true;
}

bool timeout_heap_update(TimeoutHeap *heap, int conn_index, time_t new_expiry) {
    assert(heap != NULL);
    assert(conn_index >= 0 && conn_index < CRM_MAX_CONNECTIONS);

    int heap_pos = heap->conn_to_heap[conn_index];

    if (heap_pos == NOT_IN_HEAP) {
        return false;
    }

    assert(heap_pos >= 0 && (size_t)heap_pos < heap->size);
    assert(heap->entries[heap_pos].conn_index == conn_index);

    time_t old_expiry = heap->entries[heap_pos].expiry;
    heap->entries[heap_pos].expiry = new_expiry;

    if (new_expiry < old_expiry) {
        heap_bubble_up(heap, (size_t)heap_pos);
    } else if (new_expiry > old_expiry) {
        heap_bubble_down(heap, (size_t)heap_pos);
    }

    return true;
}
