/**
 * @file engine.c
 * @brief BlockForge asynchronous request execution engine implementation.
 */

#include <stdlib.h>
#include <time.h>

#include "blockforge/engine.h"
#include "blockforge/scheduler.h"

struct bf_engine {
    bf_block_device_t  *dev;
    bf_request_queue_t *sub_q;
    bf_request_queue_t *comp_q;
    bf_scheduler_t     *sched;
    uint64_t            next_req_id;
};

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

bf_status_t bf_engine_create(bf_block_device_t *dev, uint32_t queue_depth, bf_engine_t **out_engine)
{
    if (dev == NULL || out_engine == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_engine = NULL;

    bf_engine_t *engine = (bf_engine_t *)calloc(1U, sizeof(bf_engine_t));
    if (engine == NULL) {
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = bf_request_queue_create(queue_depth, &engine->sub_q);
    if (st != BF_STATUS_OK) {
        free(engine);
        return st;
    }

    st = bf_request_queue_create(queue_depth, &engine->comp_q);
    if (st != BF_STATUS_OK) {
        bf_request_queue_destroy(engine->sub_q);
        free(engine);
        return st;
    }

    engine->dev         = dev;
    engine->sched       = NULL;
    engine->next_req_id = 1ULL;

    *out_engine = engine;
    return BF_STATUS_OK;
}

void bf_engine_set_scheduler(bf_engine_t *engine, bf_scheduler_t *sched)
{
    if (engine != NULL) {
        engine->sched = sched;
    }
}

bf_scheduler_t *bf_engine_get_scheduler(const bf_engine_t *engine)
{
    return (engine != NULL) ? engine->sched : NULL;
}

bf_status_t bf_engine_submit(bf_engine_t *engine, bf_request_t *req)
{
    if (engine == NULL || req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (req->state != BF_REQ_STATE_INIT) {
        return BF_ERR_INVALID_ARG;
    }

    uint64_t now_ns = get_monotonic_ns();

    req->id             = engine->next_req_id++;
    req->submit_time_ns = now_ns;
    req->state          = BF_REQ_STATE_QUEUED;

    bf_status_t st = BF_STATUS_OK;
    if (engine->sched != NULL) {
        st = bf_sched_insert(engine->sched, req);
    } else {
        st = bf_request_queue_enqueue(engine->sub_q, req);
    }

    if (st != BF_STATUS_OK) {
        /* Backpressure or error: restore init state */
        req->state          = BF_REQ_STATE_INIT;
        req->submit_time_ns = 0ULL;
        return st;
    }

    return BF_STATUS_OK;
}

static inline bool engine_has_work(const bf_engine_t *engine)
{
    if (engine->sched != NULL) {
        return bf_sched_has_work(engine->sched);
    }
    return !bf_request_queue_is_empty(engine->sub_q);
}

static inline bf_status_t engine_fetch_next(bf_engine_t *engine, bf_request_t **out_req)
{
    if (engine->sched != NULL) {
        return bf_sched_next(engine->sched, out_req);
    }
    return bf_request_queue_dequeue(engine->sub_q, out_req);
}

bf_status_t bf_engine_process(bf_engine_t *engine, uint32_t max_batch, uint32_t *out_processed)
{
    if (engine == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t processed = 0U;
    uint32_t limit = (max_batch == 0U) ? UINT32_MAX : max_batch;

    /*
     * Backpressure: only dispatch while the completion queue has room, so every
     * finished request stays reapable. The caller reaps and calls again.
     */
    while (processed < limit && engine_has_work(engine) && !bf_request_queue_is_full(engine->comp_q)) {
        bf_request_t *req = NULL;
        bf_status_t st = engine_fetch_next(engine, &req);
        if (st != BF_STATUS_OK || req == NULL) {
            break;
        }

        req->state = BF_REQ_STATE_IN_FLIGHT;

        bf_status_t op_status = BF_STATUS_OK;
        switch (req->op) {
        case BF_OP_READ:
            op_status = bf_dev_read_blocks(engine->dev, req->lba, req->num_blocks, req->buf);
            break;
        case BF_OP_WRITE:
            op_status = bf_dev_write_blocks(engine->dev, req->lba, req->num_blocks, req->buf);
            break;
        case BF_OP_FLUSH:
            op_status = bf_dev_flush(engine->dev);
            break;
        default:
            op_status = BF_ERR_INVALID_ARG;
            break;
        }

        req->status           = op_status;
        req->complete_time_ns = get_monotonic_ns();
        req->state            = (op_status == BF_STATUS_OK) ? BF_REQ_STATE_COMPLETED : BF_REQ_STATE_FAILED;

        if (req->callback != NULL) {
            req->callback(req, req->user_data);
        }

        st = bf_request_queue_enqueue(engine->comp_q, req);
        if (st != BF_STATUS_OK) {
            return st; /* unreachable: capacity was checked before dispatch */
        }
        processed++;
    }

    if (out_processed != NULL) {
        *out_processed = processed;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_engine_reap(bf_engine_t *engine, bf_request_t **out_req)
{
    if (engine == NULL || out_req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    return bf_request_queue_dequeue(engine->comp_q, out_req);
}

bf_status_t bf_engine_cancel_all(bf_engine_t *engine, uint32_t *out_canceled)
{
    if (engine == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t count = 0U;
    while (engine_has_work(engine) && !bf_request_queue_is_full(engine->comp_q)) {
        bf_request_t *req = NULL;
        bf_status_t st = engine_fetch_next(engine, &req);
        if (st != BF_STATUS_OK || req == NULL) {
            break;
        }

        req->state            = BF_REQ_STATE_CANCELED;
        req->status           = BF_ERR_INTERNAL;
        req->complete_time_ns = get_monotonic_ns();

        if (req->callback != NULL) {
            req->callback(req, req->user_data);
        }

        st = bf_request_queue_enqueue(engine->comp_q, req);
        if (st != BF_STATUS_OK) {
            return st; /* unreachable: capacity was checked above */
        }
        count++;
    }

    if (out_canceled != NULL) {
        *out_canceled = count;
    }

    return BF_STATUS_OK;
}

uint32_t bf_engine_get_pending_count(const bf_engine_t *engine)
{
    if (engine == NULL) {
        return 0U;
    }
    if (engine->sched != NULL) {
        return bf_sched_size(engine->sched);
    }
    return bf_request_queue_size(engine->sub_q);
}

uint32_t bf_engine_get_completed_count(const bf_engine_t *engine)
{
    return (engine != NULL) ? bf_request_queue_size(engine->comp_q) : 0U;
}

void bf_engine_destroy(bf_engine_t *engine)
{
    if (engine == NULL) {
        return;
    }

    (void)bf_engine_cancel_all(engine, NULL);

    if (engine->sub_q != NULL) {
        bf_request_queue_destroy(engine->sub_q);
        engine->sub_q = NULL;
    }

    if (engine->comp_q != NULL) {
        bf_request_queue_destroy(engine->comp_q);
        engine->comp_q = NULL;
    }

    free(engine);
}
