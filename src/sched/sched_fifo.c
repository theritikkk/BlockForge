/**
 * @file sched_fifo.c
 * @brief First-In, First-Out (FIFO) I/O scheduler implementation.
 */

#include <stdlib.h>

#include "blockforge/request_queue.h"
#include "blockforge/scheduler.h"

typedef struct bf_sched_fifo {
    bf_request_queue_t *queue;
} bf_sched_fifo_t;

static bf_status_t fifo_insert(bf_scheduler_t *sched, bf_request_t *req)
{
    bf_sched_fifo_t *fifo = (bf_sched_fifo_t *)sched->priv;
    return bf_request_queue_enqueue(fifo->queue, req);
}

static bf_status_t fifo_next(bf_scheduler_t *sched, bf_request_t **out_req)
{
    bf_sched_fifo_t *fifo = (bf_sched_fifo_t *)sched->priv;
    return bf_request_queue_dequeue(fifo->queue, out_req);
}

static bool fifo_has_work(const bf_scheduler_t *sched)
{
    const bf_sched_fifo_t *fifo = (const bf_sched_fifo_t *)sched->priv;
    return !bf_request_queue_is_empty(fifo->queue);
}

static uint32_t fifo_size(const bf_scheduler_t *sched)
{
    const bf_sched_fifo_t *fifo = (const bf_sched_fifo_t *)sched->priv;
    return bf_request_queue_size(fifo->queue);
}

static void fifo_destroy(bf_scheduler_t *sched)
{
    if (sched == NULL) {
        return;
    }

    if (sched->priv != NULL) {
        bf_sched_fifo_t *fifo = (bf_sched_fifo_t *)sched->priv;
        if (fifo->queue != NULL) {
            bf_request_queue_destroy(fifo->queue);
            fifo->queue = NULL;
        }
        free(fifo);
        sched->priv = NULL;
    }

    free(sched);
}

static const bf_scheduler_ops_t s_fifo_ops = {
    .name     = "FIFO",
    .insert   = fifo_insert,
    .next     = fifo_next,
    .has_work = fifo_has_work,
    .size     = fifo_size,
    .destroy  = fifo_destroy,
};

bf_status_t bf_sched_fifo_create(uint32_t capacity, bf_scheduler_t **out_sched)
{
    if (out_sched == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_sched = NULL;

    bf_sched_fifo_t *fifo = (bf_sched_fifo_t *)calloc(1U, sizeof(bf_sched_fifo_t));
    if (fifo == NULL) {
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = bf_request_queue_create(capacity, &fifo->queue);
    if (st != BF_STATUS_OK) {
        free(fifo);
        return st;
    }

    bf_scheduler_t *sched = (bf_scheduler_t *)calloc(1U, sizeof(bf_scheduler_t));
    if (sched == NULL) {
        bf_request_queue_destroy(fifo->queue);
        free(fifo);
        return BF_ERR_NO_MEM;
    }

    sched->ops  = &s_fifo_ops;
    sched->priv = fifo;

    *out_sched = sched;
    return BF_STATUS_OK;
}
