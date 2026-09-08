/**
 * @file request.h
 * @brief BlockForge I/O request representation and lifecycle states.
 */

#ifndef BLOCKFORGE_REQUEST_H
#define BLOCKFORGE_REQUEST_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Request Operation & State Types                                            */
/* ========================================================================== */

typedef enum bf_op_type {
    BF_OP_READ  = 1, /**< Read contiguous blocks from device into buffer. */
    BF_OP_WRITE = 2, /**< Write contiguous blocks from buffer to device. */
    BF_OP_FLUSH = 3  /**< Flush underlying storage device caches. */
} bf_op_type_t;

typedef enum bf_req_state {
    BF_REQ_STATE_INIT      = 0, /**< Initialized / idle, ready for submission. */
    BF_REQ_STATE_QUEUED    = 1, /**< Enqueued in submission queue. */
    BF_REQ_STATE_IN_FLIGHT = 2, /**< Dequeued and being processed by engine/backend. */
    BF_REQ_STATE_COMPLETED = 3, /**< Successfully executed. */
    BF_REQ_STATE_FAILED    = 4, /**< Execution failed with an error. */
    BF_REQ_STATE_CANCELED  = 5  /**< Canceled before execution. */
} bf_req_state_t;

typedef struct bf_request bf_request_t;

/**
 * @brief Request completion callback prototype.
 * @param req Pointer to the completed request.
 * @param user_data User context pointer supplied at submission.
 */
typedef void (*bf_request_cb)(bf_request_t *req, void *user_data);

/**
 * @brief Core I/O request descriptor.
 */
struct bf_request {
    uint64_t        id;               /**< Unique monotonic request ID assigned by engine */
    bf_op_type_t    op;               /**< Operation opcode (READ/WRITE/FLUSH) */
    bf_req_state_t  state;            /**< Current lifecycle state */
    uint64_t        lba;              /**< Target Logical Block Address */
    uint32_t        num_blocks;       /**< Block count (0 for FLUSH) */
    void           *buf;              /**< Block-aligned payload buffer */
    bf_status_t     status;           /**< Operation execution result status */
    uint64_t        submit_time_ns;   /**< Monotonic timestamp at engine submission */
    uint64_t        complete_time_ns; /**< Monotonic timestamp at execution completion */
    bf_request_cb   callback;         /**< Optional completion callback */
    void           *user_data;        /**< Optional caller context */
};

/* ========================================================================== */
/* Request Helper Functions                                                   */
/* ========================================================================== */

/**
 * @brief Initializes a request structure with parameters.
 */
BF_WARN_UNUSED
bf_status_t bf_request_init(bf_request_t *req,
                            bf_op_type_t op,
                            uint64_t lba,
                            uint32_t num_blocks,
                            void *buf,
                            bf_request_cb cb,
                            void *user_data);

/**
 * @brief Resets a request for reuse, clearing timestamps and status.
 */
void bf_request_reset(bf_request_t *req);

/**
 * @brief Returns total execution latency in nanoseconds.
 * @return Latency in ns, or 0 if not completed.
 */
uint64_t bf_request_get_latency_ns(const bf_request_t *req);

/**
 * @brief Converts operation code to human-readable string.
 */
const char *bf_op_type_str(bf_op_type_t op);

/**
 * @brief Converts request lifecycle state to human-readable string.
 */
const char *bf_req_state_str(bf_req_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_REQUEST_H */
