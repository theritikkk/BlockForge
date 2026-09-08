/**
 * @file buffer_pool.h
 * @brief Fixed-size, cache- and block-aligned buffer pool for zero-copy Direct I/O.
 */

#ifndef BLOCKFORGE_BUFFER_POOL_H
#define BLOCKFORGE_BUFFER_POOL_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Buffer Pool Telemetry & Statistics                                         */
/* ========================================================================== */

typedef struct bf_buffer_pool_stats {
    size_t   total_buffers;    /**< Total capacity in buffer slots */
    size_t   buffer_size;      /**< Size of each buffer in bytes */
    size_t   allocated_count;  /**< Number of currently checked-out buffers */
    size_t   peak_allocated;   /**< High-water mark of concurrent allocations */
    uint64_t total_alloc_ops;  /**< Cumulative successful allocation operations */
    uint64_t total_free_ops;   /**< Cumulative successful release operations */
    uint64_t alloc_failures;   /**< Count of allocation attempts when pool was empty */
} bf_buffer_pool_stats_t;

/* Opaque buffer pool handle */
typedef struct bf_buffer_pool bf_buffer_pool_t;

/* ========================================================================== */
/* Buffer Pool Public API                                                     */
/* ========================================================================== */

/**
 * @brief Creates a preallocated, page-aligned buffer pool.
 *
 * Preallocates a single contiguous virtual memory arena using posix_memalign,
 * pre-faults all pages to eliminate runtime minor page faults, and initializes
 * the O(1) allocation stack and double-free validation bitmap.
 *
 * @param total_buffers Number of buffers to preallocate (must be > 0).
 * @param buffer_size Size of each buffer in bytes (must be > 0 and a multiple of alignment).
 * @param alignment Required alignment in bytes (must be power of two, >= sizeof(void*)).
 *                  Pass 0 to default to BF_DEFAULT_BLOCK_SIZE (4096 bytes).
 * @param[out] out_pool Pointer to receive created buffer pool handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_buffer_pool_create(size_t total_buffers,
                                  size_t buffer_size,
                                  size_t alignment,
                                  bf_buffer_pool_t **out_pool);

/**
 * @brief Allocates an aligned buffer from the pool in O(1) time.
 *
 * @param pool Pointer to the buffer pool.
 * @return Pointer to the allocated aligned buffer, or NULL if the pool is exhausted.
 */
BF_WARN_UNUSED
void *bf_buffer_pool_alloc(bf_buffer_pool_t *pool);

/**
 * @brief Releases an allocated buffer back to the pool in O(1) time.
 *
 * Verifies that the pointer belongs to the pool arena, is properly aligned to
 * the buffer size boundary, and has not already been freed (double-free detection).
 *
 * @param pool Pointer to the buffer pool.
 * @param buf Pointer to the buffer previously returned by bf_buffer_pool_alloc.
 * @return BF_STATUS_OK on success,
 *         BF_ERR_INVALID_ARG if buf does not belong to pool or was double-freed.
 */
bf_status_t bf_buffer_pool_free(bf_buffer_pool_t *pool, void *buf);

/**
 * @brief Returns the number of currently available (unallocated) buffers.
 *
 * @param pool Pointer to the buffer pool.
 * @return Number of free buffers.
 */
size_t bf_buffer_pool_available(const bf_buffer_pool_t *pool);

/**
 * @brief Retrieves real-time allocation and usage statistics from the pool.
 *
 * @param pool Pointer to the buffer pool.
 * @param[out] out_stats Pointer to structure to populate with metrics.
 * @return BF_STATUS_OK on success, BF_ERR_INVALID_ARG if arguments are NULL.
 */
bf_status_t bf_buffer_pool_get_stats(const bf_buffer_pool_t *pool,
                                     bf_buffer_pool_stats_t *out_stats);

/**
 * @brief Destroys the buffer pool, freeing the contiguous memory arena and metadata.
 *
 * @param pool Pointer to the buffer pool to destroy. Safe to pass NULL.
 */
void bf_buffer_pool_destroy(bf_buffer_pool_t *pool);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_BUFFER_POOL_H */
