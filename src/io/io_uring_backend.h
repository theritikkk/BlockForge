/**
 * @file io_uring_backend.h
 * @brief Internal interface for native Linux io_uring backend.
 */

#ifndef BLOCKFORGE_IO_URING_BACKEND_H
#define BLOCKFORGE_IO_URING_BACKEND_H

#include "blockforge/async_io.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_io_uring_engine bf_io_uring_engine_t;

/**
 * @brief Tests if Linux io_uring is supported and available in the current kernel.
 */
bool bf_io_uring_is_supported(void);

/**
 * @brief Creates a native Linux io_uring engine.
 */
BF_WARN_UNUSED
bf_status_t bf_io_uring_create(const bf_async_config_t *config, bf_io_uring_engine_t **out_engine);

/**
 * @brief Allocates the next SQE from the io_uring submission ring.
 */
bf_async_sqe_t *bf_io_uring_get_sqe(bf_io_uring_engine_t *engine);

/**
 * @brief Submits all queued SQEs to the Linux kernel.
 */
BF_WARN_UNUSED
bf_status_t bf_io_uring_submit(bf_io_uring_engine_t *engine, uint32_t wait_nr, uint32_t *out_submitted);

/**
 * @brief Peeks the next CQE without blocking.
 */
BF_WARN_UNUSED
bf_status_t bf_io_uring_peek_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe);

/**
 * @brief Blocks until at least one CQE is available.
 */
BF_WARN_UNUSED
bf_status_t bf_io_uring_wait_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe);

/**
 * @brief Blocks until a CQE is available or timeout expires.
 */
BF_WARN_UNUSED
bf_status_t bf_io_uring_wait_cqe_timeout(bf_io_uring_engine_t *engine,
                                         bf_async_cqe_t *out_cqe,
                                         uint32_t timeout_ms);

/**
 * @brief Advances the completion ring head.
 */
void bf_io_uring_cqe_seen(bf_io_uring_engine_t *engine);

/**
 * @brief Returns the number of unsubmitted SQEs ready in the ring.
 */
uint32_t bf_io_uring_sq_ready(const bf_io_uring_engine_t *engine);

/**
 * @brief Returns the available capacity in the SQ ring.
 */
uint32_t bf_io_uring_sq_space(const bf_io_uring_engine_t *engine);

/**
 * @brief Returns the count of completions available in the CQ ring.
 */
uint32_t bf_io_uring_cq_ready(const bf_io_uring_engine_t *engine);

/**
 * @brief Destroys the io_uring engine and unmaps shared rings.
 */
void bf_io_uring_destroy(bf_io_uring_engine_t *engine);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_IO_URING_BACKEND_H */
