/**
 * @file evict_clock.c
 * @brief Clock / Second-Chance eviction algorithm using circular pointer array.
 */

#include <stdlib.h>

#include "eviction.h"

typedef struct bf_clock_context {
    bf_page_t **ring;
    uint32_t    capacity;
    uint32_t    hand;
    uint32_t    count;
} bf_clock_context_t;

static void clock_insert(bf_eviction_policy_t *p, bf_page_t *page)
{
    bf_clock_context_t *clock = (bf_clock_context_t *)p->priv;

    page->flags |= BF_PAGE_F_REFERENCED;

    /* Find next empty slot in ring */
    for (uint32_t i = 0; i < clock->capacity; ++i) {
        uint32_t idx = (clock->hand + i) % clock->capacity;
        if (clock->ring[idx] == NULL) {
            clock->ring[idx] = page;
            clock->count++;
            clock->hand = (idx + 1U) % clock->capacity;
            return;
        }
    }
}

static void clock_touch(bf_eviction_policy_t *p, bf_page_t *page)
{
    (void)p;
    /* In Clock algorithm, touch is a fast bitwise operation with zero pointer updates */
    page->flags |= BF_PAGE_F_REFERENCED;
}

static void clock_remove(bf_eviction_policy_t *p, bf_page_t *page)
{
    bf_clock_context_t *clock = (bf_clock_context_t *)p->priv;

    for (uint32_t i = 0; i < clock->capacity; ++i) {
        if (clock->ring[i] == page) {
            clock->ring[i] = NULL;
            if (clock->count > 0U) {
                clock->count--;
            }
            return;
        }
    }
}

static bf_page_t *clock_select_victim(bf_eviction_policy_t *p)
{
    bf_clock_context_t *clock = (bf_clock_context_t *)p->priv;

    if (clock->count == 0U) {
        return NULL;
    }

    /* Scan up to two full rotations */
    uint32_t max_steps = clock->capacity * 2U;
    for (uint32_t step = 0; step < max_steps; ++step) {
        uint32_t idx = clock->hand;
        clock->hand = (clock->hand + 1U) % clock->capacity;

        bf_page_t *page = clock->ring[idx];
        if (page == NULL) {
            continue;
        }

        /* Pinned pages cannot be evicted */
        if (page->pin_count > 0U || (page->flags & BF_PAGE_F_PINNED) != 0U) {
            continue;
        }

        /* If referenced bit is set, clear it and grant a second chance */
        if ((page->flags & BF_PAGE_F_REFERENCED) != 0U) {
            page->flags &= ~BF_PAGE_F_REFERENCED;
            continue;
        }

        /* Found unreferenced, unpinned victim */
        clock->ring[idx] = NULL;
        clock->count--;
        return page;
    }

    return NULL;
}

static void clock_destroy(bf_eviction_policy_t *p)
{
    if (p == NULL) {
        return;
    }

    if (p->priv != NULL) {
        bf_clock_context_t *clock = (bf_clock_context_t *)p->priv;
        if (clock->ring != NULL) {
            free(clock->ring);
            clock->ring = NULL;
        }
        free(clock);
        p->priv = NULL;
    }

    free(p);
}

static const bf_eviction_ops_t s_clock_ops = {
    .name          = "Clock",
    .insert        = clock_insert,
    .touch         = clock_touch,
    .remove        = clock_remove,
    .select_victim = clock_select_victim,
    .destroy       = clock_destroy,
};

bf_status_t bf_evict_clock_create(uint32_t capacity, bf_eviction_policy_t **out_policy)
{
    if (out_policy == NULL || capacity == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    *out_policy = NULL;

    bf_clock_context_t *clock = (bf_clock_context_t *)calloc(1U, sizeof(bf_clock_context_t));
    if (clock == NULL) {
        return BF_ERR_NO_MEM;
    }

    clock->ring = (bf_page_t **)calloc(capacity, sizeof(bf_page_t *));
    if (clock->ring == NULL) {
        free(clock);
        return BF_ERR_NO_MEM;
    }

    clock->capacity = capacity;
    clock->hand     = 0U;
    clock->count    = 0U;

    bf_eviction_policy_t *p = (bf_eviction_policy_t *)calloc(1U, sizeof(bf_eviction_policy_t));
    if (p == NULL) {
        free(clock->ring);
        free(clock);
        return BF_ERR_NO_MEM;
    }

    p->ops  = &s_clock_ops;
    p->priv = clock;

    *out_policy = p;
    return BF_STATUS_OK;
}
