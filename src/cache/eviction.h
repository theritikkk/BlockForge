/**
 * @file eviction.h
 * @brief Internal interface for cache eviction algorithms.
 */

#ifndef BLOCKFORGE_EVICTION_H
#define BLOCKFORGE_EVICTION_H

#include "blockforge/page_cache.h"

typedef struct bf_eviction_policy bf_eviction_policy_t;

typedef struct bf_eviction_ops {
    const char *name;
    void (*insert)(bf_eviction_policy_t *p, bf_page_t *page);
    void (*touch)(bf_eviction_policy_t *p, bf_page_t *page);
    void (*remove)(bf_eviction_policy_t *p, bf_page_t *page);
    bf_page_t *(*select_victim)(bf_eviction_policy_t *p);
    void (*destroy)(bf_eviction_policy_t *p);
} bf_eviction_ops_t;

struct bf_eviction_policy {
    const bf_eviction_ops_t *ops;
    void                    *priv;
};

bf_status_t bf_evict_lru_create(uint32_t capacity, bf_eviction_policy_t **out_policy);
bf_status_t bf_evict_clock_create(uint32_t capacity, bf_eviction_policy_t **out_policy);

#endif /* BLOCKFORGE_EVICTION_H */
