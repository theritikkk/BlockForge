/**
 * @file sched_deadline.c
 * @brief Deadline-based I/O scheduler preventing read starvation.
 */

#include <stdlib.h>
#include <time.h>

#include "blockforge/request_queue.h"
#include "blockforge/scheduler.h"

typedef struct bf_sched_deadline {
    bf_request_queue_t *read_q;
    bf_request_queue_t *write_q;
    uint64_t            read_expire_ns;
    uint64_t            write_expire_ns;
    uint32_t            write_starve_limit;
    uint32_t            reads_dispatched_streak;
} bf_sched_deadline_t;

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static bf_status_t deadline_insert(bf_scheduler_t *sched, bf_request_t *req)
{
    bf_sched_deadline_t *dl = (bf_sched_deadline_t *)sched->priv;

    if (req->submit_time_ns == 0ULL) {
        req->submit_time_ns = get_monotonic_ns();
    }

    if (req->op == BF_OP_READ) {
        return bf_request_queue_enqueue(dl->read_q, req);
    }

    /* Writes and flushes go into write queue */
    return bf_request_queue_enqueue(dl->write_q, req);
}

static bf_status_t deadline_next(bf_scheduler_t *sched, bf_request_t **out_req)
{
    bf_sched_deadline_t *dl = (bf_sched_deadline_t *)sched->priv;
    uint64_t now_ns = get_monotonic_ns();

    bf_request_t *front_read = NULL;
    bf_request_t *front_write = NULL;

    /* An empty queue leaves the front pointer NULL, which is handled below */
    BF_IGNORE_STATUS(bf_request_queue_peek(dl->read_q, &front_read));
    BF_IGNORE_STATUS(bf_request_queue_peek(dl->write_q, &front_write));

    if (front_read == NULL && front_write == NULL) {
        *out_req = NULL;
        return BF_ERR_NOT_FOUND;
    }

    bool read_expired = (front_read != NULL) && (front_read->submit_time_ns > 0ULL) &&
        (now_ns >= front_read->submit_time_ns + dl->read_expire_ns);

    bool write_expired = (front_write != NULL) && (front_write->submit_time_ns > 0ULL) &&
        (now_ns >= front_write->submit_time_ns + dl->write_expire_ns);

    /* 1. Expired read takes highest priority */
    if (read_expired) {
        dl->reads_dispatched_streak = 0U;
        return bf_request_queue_dequeue(dl->read_q, out_req);
    }

    /* 2. Expired write takes second priority */
    if (write_expired) {
        dl->reads_dispatched_streak = 0U;
        return bf_request_queue_dequeue(dl->write_q, out_req);
    }

    /* 3. Normal read dispatch, respecting write starvation limit */
    if (front_read != NULL) {
        if (front_write != NULL && dl->reads_dispatched_streak >= dl->write_starve_limit) {
            /* Force write to prevent write starvation */
            dl->reads_dispatched_streak = 0U;
            return bf_request_queue_dequeue(dl->write_q, out_req);
        }

        dl->reads_dispatched_streak++;
        return bf_request_queue_dequeue(dl->read_q, out_req);
    }

    /* 4. Only writes remaining */
    dl->reads_dispatched_streak = 0U;
    return bf_request_queue_dequeue(dl->write_q, out_req);
}

static bool deadline_has_work(const bf_scheduler_t *sched)
{
    const bf_sched_deadline_t *dl = (const bf_sched_deadline_t *)sched->priv;
    return !bf_request_queue_is_empty(dl->read_q) || !bf_request_queue_is_empty(dl->write_q);
}

static uint32_t deadline_size(const bf_scheduler_t *sched)
{
    const bf_sched_deadline_t *dl = (const bf_sched_deadline_t *)sched->priv;
    return bf_request_queue_size(dl->read_q) + bf_request_queue_size(dl->write_q);
}

static void deadline_destroy(bf_scheduler_t *sched)
{
    if (sched == NULL) {
        return;
    }

    if (sched->priv != NULL) {
        bf_sched_deadline_t *dl = (bf_sched_deadline_t *)sched->priv;
        if (dl->read_q != NULL) {
            bf_request_queue_destroy(dl->read_q);
            dl->read_q = NULL;
        }
        if (dl->write_q != NULL) {
            bf_request_queue_destroy(dl->write_q);
            dl->write_q = NULL;
        }
        free(dl);
        sched->priv = NULL;
    }

    free(sched);
}

static const bf_scheduler_ops_t s_deadline_ops = {
    .name     = "Deadline",
    .insert   = deadline_insert,
    .next     = deadline_next,
    .has_work = deadline_has_work,
    .size     = deadline_size,
    .destroy  = deadline_destroy,
};

bf_status_t bf_sched_deadline_create(uint32_t capacity,
                                     uint64_t read_expire_ns,
                                     uint64_t write_expire_ns,
                                     uint32_t write_starve_limit,
                                     bf_scheduler_t **out_sched)
{
    if (out_sched == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_sched = NULL;

    bf_sched_deadline_t *dl = (bf_sched_deadline_t *)calloc(1U, sizeof(bf_sched_deadline_t));
    if (dl == NULL) {
        return BF_ERR_NO_MEM;
    }

    /* Allocate half capacity for read queue, half for write queue */
    uint32_t sub_cap = capacity / 2U;
    if (sub_cap < 2U) {
        sub_cap = 2U;
    }

    bf_status_t st = bf_request_queue_create(sub_cap, &dl->read_q);
    if (st != BF_STATUS_OK) {
        free(dl);
        return st;
    }

    st = bf_request_queue_create(sub_cap, &dl->write_q);
    if (st != BF_STATUS_OK) {
        bf_request_queue_destroy(dl->read_q);
        free(dl);
        return st;
    }

    dl->read_expire_ns          = (read_expire_ns > 0ULL) ? read_expire_ns : 50000000ULL;   /* 50ms default */
    dl->write_expire_ns         = (write_expire_ns > 0ULL) ? write_expire_ns : 500000000ULL; /* 500ms default */
    dl->write_starve_limit      = (write_starve_limit > 0U) ? write_starve_limit : 4U;
    dl->reads_dispatched_streak = 0U;

    bf_scheduler_t *sched = (bf_scheduler_t *)calloc(1U, sizeof(bf_scheduler_t));
    if (sched == NULL) {
        bf_request_queue_destroy(dl->read_q);
        bf_request_queue_destroy(dl->write_q);
        free(dl);
        return BF_ERR_NO_MEM;
    }

    sched->ops  = &s_deadline_ops;
    sched->priv = dl;

    *out_sched = sched;
    return BF_STATUS_OK;
}
