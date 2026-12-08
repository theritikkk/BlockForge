/**
 * @file ring_mpmc.c
 * @brief Lock-free Multi-Producer Multi-Consumer (MPMC) bounded queue (Dmitry Vyukov algorithm).
 */

#include "blockforge/ring_buffer.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/*
 * Positions and sequences are exactly 32 bits wide: the algorithm does 32-bit
 * wrap-around arithmetic and CASes them through uint32_t locals. Do not use
 * atomic_uint_fast32_t here: it is 64 bits on x86_64 glibc, which made the CAS
 * below compare mismatched widths and livelock the thread pool on Linux.
 */
typedef _Atomic uint32_t bf_mpmc_pos_t;

typedef struct bf_mpmc_cell {
    bf_mpmc_pos_t        sequence;
    void                *data;
} bf_mpmc_cell_t;

struct bf_mpmc_ring {
    bf_mpmc_cell_t       *buffer;
    uint32_t              capacity;
    uint32_t              mask;

    /* Producer index - isolated on a 64-byte cache line */
    BF_CACHE_ALIGNED
    bf_mpmc_pos_t         enqueue_pos;

    /* Consumer index - isolated on a 64-byte cache line */
    BF_CACHE_ALIGNED
    bf_mpmc_pos_t         dequeue_pos;
};

bf_status_t bf_mpmc_create(uint32_t capacity, bf_mpmc_ring_t **out_ring)
{
    if (out_ring == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (capacity < 2U || !BF_IS_POWER_OF_TWO(capacity)) {
        return BF_ERR_INVALID_ARG;
    }

    bf_mpmc_ring_t *ring = NULL;
    int ret = posix_memalign((void **)&ring, BF_CACHE_LINE_SIZE, sizeof(bf_mpmc_ring_t));
    if (ret != 0 || ring == NULL) {
        return BF_ERR_NO_MEM;
    }

    memset(ring, 0, sizeof(bf_mpmc_ring_t));

    ring->buffer = (bf_mpmc_cell_t *)malloc(capacity * sizeof(bf_mpmc_cell_t));
    if (ring->buffer == NULL) {
        free(ring);
        return BF_ERR_NO_MEM;
    }

    ring->capacity = capacity;
    ring->mask = capacity - 1U;

    for (uint32_t i = 0; i < capacity; ++i) {
        atomic_init(&ring->buffer[i].sequence, i);
        ring->buffer[i].data = NULL;
    }

    atomic_init(&ring->enqueue_pos, 0U);
    atomic_init(&ring->dequeue_pos, 0U);

    *out_ring = ring;
    return BF_STATUS_OK;
}

bf_status_t bf_mpmc_enqueue(bf_mpmc_ring_t *ring, void *ptr)
{
    if (ring == NULL || ptr == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_mpmc_cell_t *cell = NULL;
    uint32_t pos = (uint32_t)atomic_load_explicit(&ring->enqueue_pos, memory_order_relaxed);

    for (;;) {
        cell = &ring->buffer[pos & ring->mask];
        uint32_t seq = (uint32_t)atomic_load_explicit(&cell->sequence, memory_order_acquire);
        int32_t diff = (int32_t)seq - (int32_t)pos;

        if (diff == 0) {
            /* Slot is free; attempt atomic reservation */
            if (atomic_compare_exchange_weak_explicit(&ring->enqueue_pos, &pos, pos + 1U,
                                                      memory_order_relaxed, memory_order_relaxed)) {
                break; /* Successfully claimed slot */
            }
        } else if (diff < 0) {
            /* Queue is currently full */
            return BF_ERR_BUSY;
        } else {
            /* Another producer moved enqueue_pos ahead; reload */
            pos = (uint32_t)atomic_load_explicit(&ring->enqueue_pos, memory_order_relaxed);
        }
    }

    cell->data = ptr;
    /* Release barrier guarantees cell->data write is visible before sequence increments */
    atomic_store_explicit(&cell->sequence, pos + 1U, memory_order_release);

    return BF_STATUS_OK;
}

bf_status_t bf_mpmc_dequeue(bf_mpmc_ring_t *ring, void **out_ptr)
{
    if (ring == NULL || out_ptr == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_mpmc_cell_t *cell = NULL;
    uint32_t pos = (uint32_t)atomic_load_explicit(&ring->dequeue_pos, memory_order_relaxed);

    for (;;) {
        cell = &ring->buffer[pos & ring->mask];
        uint32_t seq = (uint32_t)atomic_load_explicit(&cell->sequence, memory_order_acquire);
        int32_t diff = (int32_t)seq - (int32_t)(pos + 1U);

        if (diff == 0) {
            /* Slot has published data; attempt atomic reservation */
            if (atomic_compare_exchange_weak_explicit(&ring->dequeue_pos, &pos, pos + 1U,
                                                      memory_order_relaxed, memory_order_relaxed)) {
                break; /* Successfully claimed slot */
            }
        } else if (diff < 0) {
            /* Queue is currently empty */
            *out_ptr = NULL;
            return BF_ERR_NOT_FOUND;
        } else {
            /* Another consumer moved dequeue_pos ahead; reload */
            pos = (uint32_t)atomic_load_explicit(&ring->dequeue_pos, memory_order_relaxed);
        }
    }

    *out_ptr = cell->data;
    /* Release barrier marks slot available for the next revolution (pos + capacity) */
    atomic_store_explicit(&cell->sequence, pos + ring->mask + 1U, memory_order_release);

    return BF_STATUS_OK;
}

uint32_t bf_mpmc_size(const bf_mpmc_ring_t *ring)
{
    if (ring == NULL) {
        return 0U;
    }

    uint32_t enq = (uint32_t)atomic_load_explicit((bf_mpmc_pos_t *)&ring->enqueue_pos, memory_order_relaxed);
    uint32_t deq = (uint32_t)atomic_load_explicit((bf_mpmc_pos_t *)&ring->dequeue_pos, memory_order_relaxed);

    return (enq >= deq) ? (enq - deq) : 0U;
}

uint32_t bf_mpmc_capacity(const bf_mpmc_ring_t *ring)
{
    if (ring == NULL) {
        return 0U;
    }
    return ring->capacity;
}

bool bf_mpmc_is_empty(const bf_mpmc_ring_t *ring)
{
    return (bf_mpmc_size(ring) == 0U);
}

bool bf_mpmc_is_full(const bf_mpmc_ring_t *ring)
{
    if (ring == NULL) {
        return false;
    }
    return (bf_mpmc_size(ring) >= ring->capacity);
}

void bf_mpmc_destroy(bf_mpmc_ring_t *ring)
{
    if (ring == NULL) {
        return;
    }

    free(ring->buffer);
    free(ring);
}
