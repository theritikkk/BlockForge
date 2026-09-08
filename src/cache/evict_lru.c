/**
 * @file evict_lru.c
 * @brief Least Recently Used (LRU) eviction algorithm using doubly-linked list.
 */

#include <stdlib.h>

#include "eviction.h"

typedef struct bf_lru_context {
    bf_page_t head; /**< Sentinel head (most recently used) */
    bf_page_t tail; /**< Sentinel tail (least recently used) */
    uint32_t  count;
} bf_lru_context_t;

static void lru_insert_head(bf_lru_context_t *lru, bf_page_t *page)
{
    page->lru_next = lru->head.lru_next;
    page->lru_prev = &lru->head;
    lru->head.lru_next->lru_prev = page;
    lru->head.lru_next = page;
    lru->count++;
}

static void lru_detach(bf_lru_context_t *lru, bf_page_t *page)
{
    if (page->lru_prev != NULL && page->lru_next != NULL) {
        page->lru_prev->lru_next = page->lru_next;
        page->lru_next->lru_prev = page->lru_prev;
        page->lru_prev = NULL;
        page->lru_next = NULL;
        if (lru->count > 0U) {
            lru->count--;
        }
    }
}

static void lru_insert(bf_eviction_policy_t *p, bf_page_t *page)
{
    bf_lru_context_t *lru = (bf_lru_context_t *)p->priv;
    lru_insert_head(lru, page);
}

static void lru_touch(bf_eviction_policy_t *p, bf_page_t *page)
{
    bf_lru_context_t *lru = (bf_lru_context_t *)p->priv;
    lru_detach(lru, page);
    lru_insert_head(lru, page);
}

static void lru_remove(bf_eviction_policy_t *p, bf_page_t *page)
{
    bf_lru_context_t *lru = (bf_lru_context_t *)p->priv;
    lru_detach(lru, page);
}

static bf_page_t *lru_select_victim(bf_eviction_policy_t *p)
{
    bf_lru_context_t *lru = (bf_lru_context_t *)p->priv;

    /* Traverse backwards from tail to find first unpinned page */
    bf_page_t *curr = lru->tail.lru_prev;
    while (curr != &lru->head) {
        if (curr->pin_count == 0U && (curr->flags & BF_PAGE_F_PINNED) == 0U) {
            lru_detach(lru, curr);
            return curr;
        }
        curr = curr->lru_prev;
    }

    return NULL;
}

static void lru_destroy(bf_eviction_policy_t *p)
{
    if (p == NULL) {
        return;
    }

    if (p->priv != NULL) {
        free(p->priv);
        p->priv = NULL;
    }

    free(p);
}

static const bf_eviction_ops_t s_lru_ops = {
    .name          = "LRU",
    .insert        = lru_insert,
    .touch         = lru_touch,
    .remove        = lru_remove,
    .select_victim = lru_select_victim,
    .destroy       = lru_destroy,
};

bf_status_t bf_evict_lru_create(uint32_t capacity, bf_eviction_policy_t **out_policy)
{
    (void)capacity;
    if (out_policy == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_policy = NULL;

    bf_lru_context_t *lru = (bf_lru_context_t *)calloc(1U, sizeof(bf_lru_context_t));
    if (lru == NULL) {
        return BF_ERR_NO_MEM;
    }

    /* Setup sentinels */
    lru->head.lru_next = &lru->tail;
    lru->head.lru_prev = NULL;
    lru->tail.lru_prev = &lru->head;
    lru->tail.lru_next = NULL;
    lru->count         = 0U;

    bf_eviction_policy_t *p = (bf_eviction_policy_t *)calloc(1U, sizeof(bf_eviction_policy_t));
    if (p == NULL) {
        free(lru);
        return BF_ERR_NO_MEM;
    }

    p->ops  = &s_lru_ops;
    p->priv = lru;

    *out_policy = p;
    return BF_STATUS_OK;
}
