/**
 * @file request_pool.h
 * @brief Zero-allocation request pool for bf_request_t descriptors.
 */

#ifndef BLOCKFORGE_REQUEST_POOL_H
#define BLOCKFORGE_REQUEST_POOL_H

#include "blockforge/request.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque request pool handle */
typedef struct bf_request_pool bf_request_pool_t;

/**
 * @brief Creates a specialized object pool for I/O requests.
 *
 * Enforces 64-byte CPU cache-line alignment and pads each request slot to
 * 128 bytes (2 cache lines), completely eliminating false sharing across cores.
 *
 * @param initial_requests Number of requests per slab chunk (pass 0 for default 64).
 * @param[out] out_pool Pointer to receive created request pool handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_request_pool_create(size_t initial_requests,
                                   bf_request_pool_t **out_pool);

/**
 * @brief Allocates an initialized bf_request_t structure in O(1) time.
 *
 * Automatically resets request state, timestamps, and error status.
 *
 * @param pool Pointer to the request pool.
 * @return Pointer to fresh request, or NULL on memory exhaustion.
 */
BF_WARN_UNUSED
bf_request_t *bf_request_pool_alloc(bf_request_pool_t *pool);

/**
 * @brief Releases a request structure back to the pool in O(1) time.
 *
 * @param pool Pointer to the request pool.
 * @param req Pointer to the request previously returned by bf_request_pool_alloc.
 * @return BF_STATUS_OK on success, BF_ERR_INVALID_ARG on double-free or invalid pointer.
 */
bf_status_t bf_request_pool_free(bf_request_pool_t *pool, bf_request_t *req);

/**
 * @brief Returns the number of currently checked-out requests.
 *
 * @param pool Pointer to the request pool.
 * @return Count of active requests.
 */
size_t bf_request_pool_active_count(const bf_request_pool_t *pool);

/**
 * @brief Destroys the request pool, freeing all underlying slabs.
 *
 * @param pool Pointer to the request pool. Safe to pass NULL.
 */
void bf_request_pool_destroy(bf_request_pool_t *pool);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_REQUEST_POOL_H */
