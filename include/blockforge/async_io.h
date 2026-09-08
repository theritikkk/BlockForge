/**
 * @file async_io.h
 * @brief High-performance unified Asynchronous I/O subsystem.
 *
 * Provides a unified Submission Queue (SQ) and Completion Queue (CQ) interface
 * supporting Linux io_uring, a lock-free multithreaded worker backend, and a
 * synchronous baseline for comparative benchmarking.
 */

#ifndef BLOCKFORGE_ASYNC_IO_H
#define BLOCKFORGE_ASYNC_IO_H

#include <stdbool.h>
#include <stdint.h>
#include "blockforge/core.h"
#include "blockforge/io_uring_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Backend Types & Constants                                                  */
/* ========================================================================== */

typedef enum bf_async_backend {
    BF_ASYNC_BACKEND_AUTO = 0,       /**< Best available (io_uring on Linux, threadpool fallback) */
    BF_ASYNC_BACKEND_IO_URING = 1,   /**< Native Linux io_uring kernel rings */
    BF_ASYNC_BACKEND_THREADPOOL = 2, /**< Lock-free worker threadpool emulation */
    BF_ASYNC_BACKEND_SYNC = 3        /**< Synchronous pread/pwrite baseline */
} bf_async_backend_t;

typedef enum bf_async_op {
    BF_ASYNC_OP_NOP = 0,             /**< No-operation */
    BF_ASYNC_OP_READ = 1,            /**< Direct/vectored read */
    BF_ASYNC_OP_WRITE = 2,           /**< Direct/vectored write */
    BF_ASYNC_OP_FSYNC = 3            /**< File sync to media */
} bf_async_op_t;

#define BF_ASYNC_F_SQPOLL (1U << 0)   /**< Request kernel polling thread (io_uring) */
#define BF_ASYNC_F_IOPOLL (1U << 1)   /**< Request polling for block driver completions */

/* ========================================================================== */
/* SQE & CQE Data Structures                                                  */
/* ========================================================================== */

/**
 * @brief Submission Queue Entry (SQE).
 */
typedef struct bf_async_sqe {
    uint8_t opcode;                   /**< bf_async_op_t opcode */
    uint8_t flags;                    /**< Submission flags */
    int16_t ioprio;                   /**< I/O priority */
    int32_t fd;                       /**< Target file descriptor */
    uint64_t offset;                  /**< File offset in bytes */
    void *buf;                        /**< Data payload buffer */
    uint32_t len;                     /**< Transfer length in bytes */
    uint32_t op_flags;                /**< Operation-specific flags (e.g. sync flags) */
    uint64_t user_data;               /**< Application cookie returned in CQE */
} bf_async_sqe_t;

/**
 * @brief Completion Queue Entry (CQE).
 */
typedef struct bf_async_cqe {
    uint64_t user_data;               /**< Identifier matched from SQE user_data */
    int32_t res;                      /**< Bytes transferred (>= 0) or negative error code (< 0) */
    uint32_t flags;                   /**< Completion status flags */
} bf_async_cqe_t;

/**
 * @brief Engine configuration parameters.
 */
typedef struct bf_async_config {
    uint32_t entries;                 /**< Ring depth (must be power of two, >= 2) */
    bf_async_backend_t backend;       /**< Requested backend type */
    uint32_t num_workers;             /**< Thread pool workers (if threadpool backend used) */
    uint32_t flags;                   /**< BF_ASYNC_F_* configuration flags */
} bf_async_config_t;

typedef struct bf_async bf_async_t;

/* ========================================================================== */
/* Public Asynchronous I/O API                                                */
/* ========================================================================== */

/**
 * @brief Creates an asynchronous I/O execution engine.
 * @param config Pointer to engine configuration.
 * @param out_async Output pointer receiving newly allocated async engine handle.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_async_create(const bf_async_config_t *config, bf_async_t **out_async);

/**
 * @brief Allocates the next available SQE from the submission ring.
 * @param async Pointer to async engine.
 * @return Pointer to uninitialized SQE, or NULL if submission ring is full.
 */
bf_async_sqe_t *bf_async_get_sqe(bf_async_t *async);

/**
 * @brief Prepares a read operation in an allocated SQE.
 */
void bf_async_prep_read(bf_async_sqe_t *sqe,
                        int fd,
                        void *buf,
                        uint32_t len,
                        uint64_t offset,
                        uint64_t user_data);

/**
 * @brief Prepares a write operation in an allocated SQE.
 */
void bf_async_prep_write(bf_async_sqe_t *sqe,
                         int fd,
                         const void *buf,
                         uint32_t len,
                         uint64_t offset,
                         uint64_t user_data);

/**
 * @brief Prepares an fsync operation in an allocated SQE.
 */
void bf_async_prep_fsync(bf_async_sqe_t *sqe, int fd, uint64_t user_data);

/**
 * @brief Prepares a no-op operation in an allocated SQE.
 */
void bf_async_prep_nop(bf_async_sqe_t *sqe, uint64_t user_data);

/**
 * @brief Submits all queued SQEs to the underlying execution engine.
 * @param async Pointer to async engine.
 * @param out_submitted Output pointer receiving number of submitted requests (can be NULL).
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_async_submit(bf_async_t *async, uint32_t *out_submitted);

/**
 * @brief Submits all queued SQEs and waits until at least wait_nr completions are ready.
 * @param async Pointer to async engine.
 * @param wait_nr Minimum number of completed CQEs to wait for before returning.
 * @param out_submitted Output pointer receiving number of submitted requests (can be NULL).
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_async_submit_and_wait(bf_async_t *async, uint32_t wait_nr, uint32_t *out_submitted);

/**
 * @brief Checks if a completion is immediately available without blocking.
 * @param async Pointer to async engine.
 * @param out_cqe Output pointer receiving completion entry.
 * @return BF_STATUS_OK if a CQE was returned, BF_ERR_NOT_FOUND if completion ring is empty.
 */
BF_WARN_UNUSED
bf_status_t bf_async_peek_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe);

/**
 * @brief Reaps the next completion entry from the CQ ring in a single step (peek + seen).
 * @param async Pointer to async engine.
 * @param out_cqe Output pointer receiving completion entry.
 * @return BF_STATUS_OK if a CQE was returned, BF_ERR_NOT_FOUND if completion ring is empty.
 */
BF_WARN_UNUSED
bf_status_t bf_async_reap_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe);

/**
 * @brief Blocks until at least one completion is ready.
 * @param async Pointer to async engine.
 * @param out_cqe Output pointer receiving completion entry.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_async_wait_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe);

/**
 * @brief Blocks until at least one completion is ready or timeout expires.
 * @param async Pointer to async engine.
 * @param out_cqe Output pointer receiving completion entry.
 * @param timeout_ms Timeout duration in milliseconds.
 * @return BF_STATUS_OK on success, BF_ERR_TIMEOUT on timeout, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_async_wait_cqe_timeout(bf_async_t *async, bf_async_cqe_t *out_cqe, uint32_t timeout_ms);

/**
 * @brief Marks the current CQE as consumed, advancing the completion ring head.
 * @param async Pointer to async engine.
 */
void bf_async_cqe_seen(bf_async_t *async);

/**
 * @brief Returns the number of unsubmitted SQEs currently staged in the submission ring.
 */
uint32_t bf_async_sq_ready(const bf_async_t *async);

/**
 * @brief Returns the remaining capacity in the submission ring for new SQEs.
 */
uint32_t bf_async_sq_space(const bf_async_t *async);

/**
 * @brief Returns the number of completed CQEs ready to be reaped.
 */
uint32_t bf_async_cq_ready(const bf_async_t *async);

/**
 * @brief Returns the active backend type used by this async engine.
 */
bf_async_backend_t bf_async_get_backend(const bf_async_t *async);

/**
 * @brief Returns a human-readable string naming the backend.
 */
const char *bf_async_backend_name(bf_async_backend_t backend);

/**
 * @brief Probes the OS kernel to check if native Linux io_uring is supported and permitted.
 * @return true if io_uring is functional, false otherwise.
 */
bool bf_async_is_io_uring_supported(void);

/**
 * @brief Shuts down and frees the async engine and associated rings.
 * @param async Pointer to async engine. Safe to pass NULL.
 */
void bf_async_destroy(bf_async_t *async);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_ASYNC_IO_H */
