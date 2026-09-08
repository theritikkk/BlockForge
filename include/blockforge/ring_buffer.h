/**
 * @file ring_buffer.h
 * @brief Lock-free Single-Producer Single-Consumer (SPSC) and
 *        Multi-Producer Multi-Consumer (MPMC) circular ring buffers.
 */

#ifndef BLOCKFORGE_RING_BUFFER_H
#define BLOCKFORGE_RING_BUFFER_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Single-Producer Single-Consumer (SPSC) Lock-Free Ring Buffer               */
/* ========================================================================== */

typedef struct bf_spsc_ring bf_spsc_ring_t;

/**
 * @brief Creates a bounded, lock-free SPSC circular ring buffer.
 *
 * Designed for ultra-high-throughput communication between exactly one producer
 * thread and one consumer thread without mutex locks, condition variables, or CAS loops.
 *
 * @param capacity Maximum capacity (must be a power of two, >= 2).
 * @param[out] out_ring Pointer to receive created SPSC ring handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_spsc_create(uint32_t capacity, bf_spsc_ring_t **out_ring);

/**
 * @brief Enqueues an item into the SPSC ring buffer.
 *
 * Safe ONLY when called by the single designated producer thread.
 *
 * @param ring Pointer to the SPSC ring buffer.
 * @param ptr Pointer to item to enqueue (must not be NULL).
 * @return BF_STATUS_OK on success, BF_ERR_BUSY if queue is full, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_spsc_enqueue(bf_spsc_ring_t *ring, void *ptr);

/**
 * @brief Dequeues an item from the SPSC ring buffer.
 *
 * Safe ONLY when called by the single designated consumer thread.
 *
 * @param ring Pointer to the SPSC ring buffer.
 * @param[out] out_ptr Pointer to receive dequeued item pointer.
 * @return BF_STATUS_OK on success, BF_ERR_NOT_FOUND if queue is empty, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_spsc_dequeue(bf_spsc_ring_t *ring, void **out_ptr);

/**
 * @brief Returns the approximate current number of items in the SPSC ring.
 */
uint32_t bf_spsc_size(const bf_spsc_ring_t *ring);

/**
 * @brief Returns the total capacity of the SPSC ring.
 */
uint32_t bf_spsc_capacity(const bf_spsc_ring_t *ring);

/**
 * @brief Returns true if the SPSC ring currently contains zero items.
 */
bool bf_spsc_is_empty(const bf_spsc_ring_t *ring);

/**
 * @brief Returns true if the SPSC ring is currently full.
 */
bool bf_spsc_is_full(const bf_spsc_ring_t *ring);

/**
 * @brief Destroys the SPSC ring buffer and frees internal memory.
 *
 * Does not free the user items contained in the buffer.
 *
 * @param ring Pointer to the SPSC ring buffer. Safe to pass NULL.
 */
void bf_spsc_destroy(bf_spsc_ring_t *ring);

/* ========================================================================== */
/* Multi-Producer Multi-Consumer (MPMC) Lock-Free Bounded Queue               */
/* ========================================================================== */

typedef struct bf_mpmc_ring bf_mpmc_ring_t;

/**
 * @brief Creates a bounded, lock-free Dmitry Vyukov MPMC circular queue.
 *
 * Safe for concurrent enqueues by multiple producer threads and concurrent
 * dequeues by multiple consumer threads simultaneously without mutexes.
 *
 * @param capacity Maximum capacity (must be a power of two, >= 2).
 * @param[out] out_ring Pointer to receive created MPMC ring handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_mpmc_create(uint32_t capacity, bf_mpmc_ring_t **out_ring);

/**
 * @brief Concurrently enqueues an item into the MPMC queue.
 *
 * Thread-safe for multiple simultaneous producers.
 *
 * @param ring Pointer to the MPMC ring buffer.
 * @param ptr Pointer to item to enqueue (must not be NULL).
 * @return BF_STATUS_OK on success, BF_ERR_BUSY if queue is currently full.
 */
BF_WARN_UNUSED
bf_status_t bf_mpmc_enqueue(bf_mpmc_ring_t *ring, void *ptr);

/**
 * @brief Concurrently dequeues an item from the MPMC queue.
 *
 * Thread-safe for multiple simultaneous consumers.
 *
 * @param ring Pointer to the MPMC ring buffer.
 * @param[out] out_ptr Pointer to receive dequeued item pointer.
 * @return BF_STATUS_OK on success, BF_ERR_NOT_FOUND if queue is currently empty.
 */
BF_WARN_UNUSED
bf_status_t bf_mpmc_dequeue(bf_mpmc_ring_t *ring, void **out_ptr);

/**
 * @brief Returns the approximate current number of items in the MPMC ring.
 */
uint32_t bf_mpmc_size(const bf_mpmc_ring_t *ring);

/**
 * @brief Returns the total capacity of the MPMC ring.
 */
uint32_t bf_mpmc_capacity(const bf_mpmc_ring_t *ring);

/**
 * @brief Returns true if the MPMC ring currently contains zero items.
 */
bool bf_mpmc_is_empty(const bf_mpmc_ring_t *ring);

/**
 * @brief Returns true if the MPMC ring is currently full.
 */
bool bf_mpmc_is_full(const bf_mpmc_ring_t *ring);

/**
 * @brief Destroys the MPMC ring buffer and frees internal memory.
 *
 * Does not free the user items contained in the buffer.
 *
 * @param ring Pointer to the MPMC ring buffer. Safe to pass NULL.
 */
void bf_mpmc_destroy(bf_mpmc_ring_t *ring);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_RING_BUFFER_H */
