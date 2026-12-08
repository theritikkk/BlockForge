/**
 * @file engine.h
 * @brief BlockForge asynchronous request execution engine.
 */

#ifndef BLOCKFORGE_ENGINE_H
#define BLOCKFORGE_ENGINE_H

#include "blockforge/block_device.h"
#include "blockforge/request.h"
#include "blockforge/request_queue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_engine bf_engine_t;
typedef struct bf_scheduler bf_scheduler_t;

/**
 * @brief Creates an I/O execution engine bound to a block device.
 * @param dev Underlying block device.
 * @param queue_depth Maximum submission/completion queue depth (power of two).
 * @param out_engine Output pointer receiving newly allocated engine.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_engine_create(bf_block_device_t *dev, uint32_t queue_depth,
                             bf_engine_t **out_engine);

/**
 * @brief Submits a request to the engine submission queue.
 * @param engine Pointer to engine.
 * @param req Pointer to request descriptor to submit.
 * @return BF_STATUS_OK on success, BF_ERR_BUSY on full queue, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_engine_submit(bf_engine_t *engine, bf_request_t *req);

/**
 * @brief Processes up to max_batch pending requests from the submission queue.
 * @param engine Pointer to engine.
 * @param max_batch Maximum number of requests to dispatch and execute (0 for unlimited).
 * @param out_processed Output pointer receiving count of successfully processed requests.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_engine_process(bf_engine_t *engine, uint32_t max_batch, uint32_t *out_processed);

/**
 * @brief Reaps the next finished request from the completion queue.
 * @param engine Pointer to engine.
 * @param out_req Output pointer receiving finished request.
 * @return BF_STATUS_OK on success, BF_ERR_NOT_FOUND if completion queue is empty.
 */
BF_WARN_UNUSED
bf_status_t bf_engine_reap(bf_engine_t *engine, bf_request_t **out_req);

/**
 * @brief Cancels all pending requests in the submission queue before dispatch.
 * @param engine Pointer to engine.
 * @param out_canceled Output pointer receiving count of canceled requests.
 * @return BF_STATUS_OK on success, or error code.
 */
bf_status_t bf_engine_cancel_all(bf_engine_t *engine, uint32_t *out_canceled);

/**
 * @brief Attaches a pluggable I/O scheduler to the engine.
 * @param engine Pointer to engine.
 * @param sched Pointer to scheduler (or NULL to revert to default FIFO queue).
 */
void bf_engine_set_scheduler(bf_engine_t *engine, bf_scheduler_t *sched);

/**
 * @brief Returns currently attached scheduler, or NULL if using default FIFO.
 */
bf_scheduler_t *bf_engine_get_scheduler(const bf_engine_t *engine);

/**
 * @brief Returns the number of requests currently pending in submission queue.
 */
uint32_t bf_engine_get_pending_count(const bf_engine_t *engine);

/**
 * @brief Returns the number of requests ready to be reaped in completion queue.
 */
uint32_t bf_engine_get_completed_count(const bf_engine_t *engine);

/**
 * @brief Destroys the engine and frees internal queues.
 * @note Any pending requests will be canceled before destruction.
 */
void bf_engine_destroy(bf_engine_t *engine);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_ENGINE_H */
