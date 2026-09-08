/**
 * @file request_queue.h
 * @brief Bounded circular ring buffer request queue with backpressure support.
 */

#ifndef BLOCKFORGE_REQUEST_QUEUE_H
#define BLOCKFORGE_REQUEST_QUEUE_H

#include "blockforge/request.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_request_queue bf_request_queue_t;

/**
 * @brief Allocates and initializes a bounded request queue.
 * @param capacity Maximum capacity of the queue (must be power of two).
 * @param out_q Output pointer receiving newly allocated queue.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_request_queue_create(uint32_t capacity, bf_request_queue_t **out_q);

/**
 * @brief Enqueues a request into the queue.
 * @param q Pointer to request queue.
 * @param req Pointer to request descriptor to enqueue.
 * @return BF_STATUS_OK on success, BF_ERR_BUSY if queue is full, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_request_queue_enqueue(bf_request_queue_t *q, bf_request_t *req);

/**
 * @brief Dequeues the next request from the queue.
 * @param q Pointer to request queue.
 * @param out_req Output pointer receiving dequeued request.
 * @return BF_STATUS_OK on success, BF_ERR_NOT_FOUND if queue is empty.
 */
BF_WARN_UNUSED
bf_status_t bf_request_queue_dequeue(bf_request_queue_t *q, bf_request_t **out_req);

/**
 * @brief Peeks at the front request without removing it.
 * @param q Pointer to request queue.
 * @param out_req Output pointer receiving front request.
 * @return BF_STATUS_OK on success, BF_ERR_NOT_FOUND if queue is empty.
 */
BF_WARN_UNUSED
bf_status_t bf_request_queue_peek(const bf_request_queue_t *q, bf_request_t **out_req);

/**
 * @brief Returns current occupancy count.
 */
uint32_t bf_request_queue_size(const bf_request_queue_t *q);

/**
 * @brief Returns total queue capacity.
 */
uint32_t bf_request_queue_capacity(const bf_request_queue_t *q);

/**
 * @brief Returns true if queue has zero requests.
 */
bool bf_request_queue_is_empty(const bf_request_queue_t *q);

/**
 * @brief Returns true if queue count equals capacity.
 */
bool bf_request_queue_is_full(const bf_request_queue_t *q);

/**
 * @brief Frees the request queue and internal storage.
 * @note Does not free underlying request pointers.
 */
void bf_request_queue_destroy(bf_request_queue_t *q);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_REQUEST_QUEUE_H */
