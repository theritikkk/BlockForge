/**
 * @file sched_scan.c
 * @brief Elevator / SCAN I/O scheduler minimizing LBA seek distance.
 */

#include <stdlib.h>

#include "blockforge/scheduler.h"

typedef enum bf_scan_direction {
    BF_SCAN_DIR_UP   = 1,
    BF_SCAN_DIR_DOWN = 2
} bf_scan_direction_t;

typedef struct bf_sched_scan {
    bf_request_t       **reqs;
    uint32_t             capacity;
    uint32_t             count;
    uint64_t             current_lba;
    bf_scan_direction_t  direction;
} bf_sched_scan_t;

static bf_status_t scan_insert(bf_scheduler_t *sched, bf_request_t *req)
{
    bf_sched_scan_t *scan = (bf_sched_scan_t *)sched->priv;

    if (scan->count >= scan->capacity) {
        return BF_ERR_BUSY;
    }

    scan->reqs[scan->count++] = req;
    return BF_STATUS_OK;
}

static bf_status_t scan_next(bf_scheduler_t *sched, bf_request_t **out_req)
{
    bf_sched_scan_t *scan = (bf_sched_scan_t *)sched->priv;

    if (scan->count == 0U) {
        *out_req = NULL;
        return BF_ERR_NOT_FOUND;
    }

    uint32_t best_idx = UINT32_MAX;
    uint64_t min_distance = UINT64_MAX;

    if (scan->direction == BF_SCAN_DIR_UP) {
        /* Find closest request ahead of current_lba */
        for (uint32_t i = 0; i < scan->count; ++i) {
            if (scan->reqs[i]->lba >= scan->current_lba) {
                uint64_t dist = scan->reqs[i]->lba - scan->current_lba;
                if (dist < min_distance) {
                    min_distance = dist;
                    best_idx = i;
                }
            }
        }

        /* If none ahead, reverse direction to DOWN */
        if (best_idx == UINT32_MAX) {
            scan->direction = BF_SCAN_DIR_DOWN;
            for (uint32_t i = 0; i < scan->count; ++i) {
                if (scan->reqs[i]->lba <= scan->current_lba) {
                    uint64_t dist = scan->current_lba - scan->reqs[i]->lba;
                    if (dist < min_distance) {
                        min_distance = dist;
                        best_idx = i;
                    }
                }
            }
        }
    } else {
        /* Find closest request behind current_lba */
        for (uint32_t i = 0; i < scan->count; ++i) {
            if (scan->reqs[i]->lba <= scan->current_lba) {
                uint64_t dist = scan->current_lba - scan->reqs[i]->lba;
                if (dist < min_distance) {
                    min_distance = dist;
                    best_idx = i;
                }
            }
        }

        /* If none behind, reverse direction to UP */
        if (best_idx == UINT32_MAX) {
            scan->direction = BF_SCAN_DIR_UP;
            for (uint32_t i = 0; i < scan->count; ++i) {
                if (scan->reqs[i]->lba >= scan->current_lba) {
                    uint64_t dist = scan->reqs[i]->lba - scan->current_lba;
                    if (dist < min_distance) {
                        min_distance = dist;
                        best_idx = i;
                    }
                }
            }
        }
    }

    /* Fallback if still not found (e.g. all remaining requests were on opposite side) */
    if (best_idx == UINT32_MAX) {
        best_idx = 0U;
    }

    bf_request_t *selected = scan->reqs[best_idx];
    scan->current_lba = selected->lba;

    /* Remove from array by shifting remaining elements left */
    for (uint32_t i = best_idx; i + 1U < scan->count; ++i) {
        scan->reqs[i] = scan->reqs[i + 1U];
    }
    scan->count--;

    *out_req = selected;
    return BF_STATUS_OK;
}

static bool scan_has_work(const bf_scheduler_t *sched)
{
    const bf_sched_scan_t *scan = (const bf_sched_scan_t *)sched->priv;
    return scan->count > 0U;
}

static uint32_t scan_size(const bf_scheduler_t *sched)
{
    const bf_sched_scan_t *scan = (const bf_sched_scan_t *)sched->priv;
    return scan->count;
}

static void scan_destroy(bf_scheduler_t *sched)
{
    if (sched == NULL) {
        return;
    }

    if (sched->priv != NULL) {
        bf_sched_scan_t *scan = (bf_sched_scan_t *)sched->priv;
        if (scan->reqs != NULL) {
            free(scan->reqs);
            scan->reqs = NULL;
        }
        free(scan);
        sched->priv = NULL;
    }

    free(sched);
}

static const bf_scheduler_ops_t s_scan_ops = {
    .name     = "SCAN",
    .insert   = scan_insert,
    .next     = scan_next,
    .has_work = scan_has_work,
    .size     = scan_size,
    .destroy  = scan_destroy,
};

bf_status_t bf_sched_scan_create(uint32_t capacity, bf_scheduler_t **out_sched)
{
    if (out_sched == NULL || capacity == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    *out_sched = NULL;

    bf_sched_scan_t *scan = (bf_sched_scan_t *)calloc(1U, sizeof(bf_sched_scan_t));
    if (scan == NULL) {
        return BF_ERR_NO_MEM;
    }

    scan->reqs = (bf_request_t **)calloc(capacity, sizeof(bf_request_t *));
    if (scan->reqs == NULL) {
        free(scan);
        return BF_ERR_NO_MEM;
    }

    scan->capacity    = capacity;
    scan->count       = 0U;
    scan->current_lba = 0ULL;
    scan->direction   = BF_SCAN_DIR_UP;

    bf_scheduler_t *sched = (bf_scheduler_t *)calloc(1U, sizeof(bf_scheduler_t));
    if (sched == NULL) {
        free(scan->reqs);
        free(scan);
        return BF_ERR_NO_MEM;
    }

    sched->ops  = &s_scan_ops;
    sched->priv = scan;

    *out_sched = sched;
    return BF_STATUS_OK;
}
