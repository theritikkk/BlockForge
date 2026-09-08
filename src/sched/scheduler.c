/**
 * @file scheduler.c
 * @brief Common scheduler wrapper functions.
 */

#include "blockforge/scheduler.h"

bf_status_t bf_sched_insert(bf_scheduler_t *sched, bf_request_t *req)
{
    if (sched == NULL || req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (sched->ops == NULL || sched->ops->insert == NULL) {
        return BF_ERR_UNSUPPORTED;
    }

    return sched->ops->insert(sched, req);
}

bf_status_t bf_sched_next(bf_scheduler_t *sched, bf_request_t **out_req)
{
    if (sched == NULL || out_req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (sched->ops == NULL || sched->ops->next == NULL) {
        return BF_ERR_UNSUPPORTED;
    }

    return sched->ops->next(sched, out_req);
}

bool bf_sched_has_work(const bf_scheduler_t *sched)
{
    if (sched == NULL || sched->ops == NULL || sched->ops->has_work == NULL) {
        return false;
    }
    return sched->ops->has_work(sched);
}

uint32_t bf_sched_size(const bf_scheduler_t *sched)
{
    if (sched == NULL || sched->ops == NULL || sched->ops->size == NULL) {
        return 0U;
    }
    return sched->ops->size(sched);
}

const char *bf_sched_get_name(const bf_scheduler_t *sched)
{
    if (sched == NULL || sched->ops == NULL || sched->ops->name == NULL) {
        return "UNKNOWN";
    }
    return sched->ops->name;
}

void bf_sched_destroy(bf_scheduler_t *sched)
{
    if (sched == NULL) {
        return;
    }

    if (sched->ops != NULL && sched->ops->destroy != NULL) {
        sched->ops->destroy(sched);
    }
}
