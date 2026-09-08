/**
 * @file request.c
 * @brief I/O request initialization, latency accounting, and string conversion.
 */

#include <string.h>

#include "blockforge/request.h"

bf_status_t bf_request_init(bf_request_t *req,
                            bf_op_type_t op,
                            uint64_t lba,
                            uint32_t num_blocks,
                            void *buf,
                            bf_request_cb cb,
                            void *user_data)
{
    if (req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (op != BF_OP_READ && op != BF_OP_WRITE && op != BF_OP_FLUSH) {
        return BF_ERR_INVALID_ARG;
    }

    if ((op == BF_OP_READ || op == BF_OP_WRITE) && (buf == NULL || num_blocks == 0U)) {
        return BF_ERR_INVALID_ARG;
    }

    memset(req, 0, sizeof(*req));
    req->id               = 0ULL;
    req->op               = op;
    req->state            = BF_REQ_STATE_INIT;
    req->lba              = lba;
    req->num_blocks       = num_blocks;
    req->buf              = buf;
    req->status           = BF_STATUS_OK;
    req->submit_time_ns   = 0ULL;
    req->complete_time_ns = 0ULL;
    req->callback         = cb;
    req->user_data        = user_data;

    return BF_STATUS_OK;
}

void bf_request_reset(bf_request_t *req)
{
    if (req == NULL) {
        return;
    }

    req->id               = 0ULL;
    req->state            = BF_REQ_STATE_INIT;
    req->status           = BF_STATUS_OK;
    req->submit_time_ns   = 0ULL;
    req->complete_time_ns = 0ULL;
}

uint64_t bf_request_get_latency_ns(const bf_request_t *req)
{
    if (req == NULL || req->complete_time_ns < req->submit_time_ns) {
        return 0ULL;
    }
    return req->complete_time_ns - req->submit_time_ns;
}

const char *bf_op_type_str(bf_op_type_t op)
{
    switch (op) {
    case BF_OP_READ:
        return "READ";
    case BF_OP_WRITE:
        return "WRITE";
    case BF_OP_FLUSH:
        return "FLUSH";
    default:
        return "UNKNOWN";
    }
}

const char *bf_req_state_str(bf_req_state_t state)
{
    switch (state) {
    case BF_REQ_STATE_INIT:
        return "INIT";
    case BF_REQ_STATE_QUEUED:
        return "QUEUED";
    case BF_REQ_STATE_IN_FLIGHT:
        return "IN_FLIGHT";
    case BF_REQ_STATE_COMPLETED:
        return "COMPLETED";
    case BF_REQ_STATE_FAILED:
        return "FAILED";
    case BF_REQ_STATE_CANCELED:
        return "CANCELED";
    default:
        return "UNKNOWN";
    }
}
