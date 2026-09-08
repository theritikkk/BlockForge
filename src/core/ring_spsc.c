/**
 * @file ring_spsc.c
 * @brief Lock-free Single-Producer Single-Consumer (SPSC) ring buffer implementation.
 */

#include "blockforge/ring_buffer.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct bf_spsc_ring {
    void                **buffer;
    uint32_t              capacity;
    uint32_t              mask;

    /* Producer state - isolated on a 64-byte cache line */
    BF_CACHE_ALIGNED
    atomic_uint_fast32_t  tail;
    uint32_t              cached_head;

    /* Consumer state - isolated on a 64-byte cache line */
    BF_CACHE_ALIGNED
    atomic_uint_fast32_t  head;
    uint32_t              cached_tail;
};

bf_status_t bf_spsc_create(uint32_t capacity, bf_spsc_ring_t **out_ring)
{
    if (out_ring == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (capacity < 2U || !BF_IS_POWER_OF_TWO(capacity)) {
        return BF_ERR_INVALID_ARG;
    }

    /* Allocate structure aligned to cache line */
    bf_spsc_ring_t *ring = NULL;
    int ret = posix_memalign((void **)&ring, BF_CACHE_LINE_SIZE, sizeof(bf_spsc_ring_t));
    if (ret != 0 || ring == NULL) {
        return BF_ERR_NO_MEM;
    }

    memset(ring, 0, sizeof(bf_spsc_ring_t));

    ring->buffer = (void **)calloc(capacity, sizeof(void *));
    if (ring->buffer == NULL) {
        free(ring);
        return BF_ERR_NO_MEM;
    }

    ring->capacity = capacity;
    ring->mask = capacity - 1U;

    atomic_init(&ring->tail, 0U);
    ring->cached_head = 0U;

    atomic_init(&ring->head, 0U);
    ring->cached_tail = 0U;

    *out_ring = ring;
    return BF_STATUS_OK;
}

bf_status_t bf_spsc_enqueue(bf_spsc_ring_t *ring, void *ptr)
{
    if (ring == NULL || ptr == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t tail = (uint32_t)atomic_load_explicit(&ring->tail, memory_order_relaxed);

    /* Fast-path check using locally cached head to avoid cross-core cache invalidation */
    if ((tail - ring->cached_head) >= ring->capacity) {
        /* Refresh cached head with acquire barrier */
        ring->cached_head = (uint32_t)atomic_load_explicit(&ring->head, memory_order_acquire);
        if ((tail - ring->cached_head) >= ring->capacity) {
            return BF_ERR_BUSY; /* Queue is full */
        }
    }

    ring->buffer[tail & ring->mask] = ptr;

    /* Release barrier guarantees payload write is visible before tail increments */
    atomic_store_explicit(&ring->tail, tail + 1U, memory_order_release);

    return BF_STATUS_OK;
}

bf_status_t bf_spsc_dequeue(bf_spsc_ring_t *ring, void **out_ptr)
{
    if (ring == NULL || out_ptr == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t head = (uint32_t)atomic_load_explicit(&ring->head, memory_order_relaxed);

    /* Fast-path check using locally cached tail */
    if (head == ring->cached_tail) {
        /* Refresh cached tail with acquire barrier */
        ring->cached_tail = (uint32_t)atomic_load_explicit(&ring->tail, memory_order_acquire);
        if (head == ring->cached_tail) {
            *out_ptr = NULL;
            return BF_ERR_NOT_FOUND; /* Queue is empty */
        }
    }

    *out_ptr = ring->buffer[head & ring->mask];

    /* Release barrier guarantees slot read is complete before head increments */
    atomic_store_explicit(&ring->head, head + 1U, memory_order_release);

    return BF_STATUS_OK;
}

uint32_t bf_spsc_size(const bf_spsc_ring_t *ring)
{
    if (ring == NULL) {
        return 0U;
    }

    uint32_t tail = (uint32_t)atomic_load_explicit((atomic_uint_fast32_t *)&ring->tail, memory_order_acquire);
    uint32_t head = (uint32_t)atomic_load_explicit((atomic_uint_fast32_t *)&ring->head, memory_order_acquire);

    return (tail >= head) ? (tail - head) : 0U;
}

uint32_t bf_spsc_capacity(const bf_spsc_ring_t *ring)
{
    if (ring == NULL) {
        return 0U;
    }
    return ring->capacity;
}

bool bf_spsc_is_empty(const bf_spsc_ring_t *ring)
{
    return (bf_spsc_size(ring) == 0U);
}

bool bf_spsc_is_full(const bf_spsc_ring_t *ring)
{
    if (ring == NULL) {
        return false;
    }
    return (bf_spsc_size(ring) >= ring->capacity);
}

void bf_spsc_destroy(bf_spsc_ring_t *ring)
{
    if (ring == NULL) {
        return;
    }

    free(ring->buffer);
    free(ring);
}
