/**
 * @file request_pool.c
 * @brief Implementation of specialized request slab pool.
 */

#include "blockforge/request_pool.h"
#include "blockforge/slab.h"

#include <stdlib.h>
#include <string.h>

struct bf_request_pool {
    bf_slab_cache_t *cache;
};

static void request_slot_ctor(void *obj, void *user_data)
{
    (void)user_data;
    bf_request_t *req = (bf_request_t *)obj;
    memset(req, 0, sizeof(bf_request_t));
}

bf_status_t bf_request_pool_create(size_t initial_requests,
                                   bf_request_pool_t **out_pool)
{
    if (out_pool == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (initial_requests == 0) {
        initial_requests = 64;
    }

    bf_request_pool_t *pool = (bf_request_pool_t *)calloc(1, sizeof(bf_request_pool_t));
    if (pool == NULL) {
        return BF_ERR_NO_MEM;
    }

    /* Enforce 64-byte CPU cache-line alignment */
    bf_status_t status = bf_slab_cache_create("bf_request_pool",
                                              sizeof(bf_request_t),
                                              (size_t)BF_CACHE_LINE_SIZE,
                                              initial_requests,
                                              request_slot_ctor,
                                              NULL,
                                              NULL,
                                              &pool->cache);
    if (status != BF_STATUS_OK) {
        free(pool);
        return status;
    }

    *out_pool = pool;
    return BF_STATUS_OK;
}

bf_request_t *bf_request_pool_alloc(bf_request_pool_t *pool)
{
    if (pool == NULL || pool->cache == NULL) {
        return NULL;
    }

    bf_request_t *req = (bf_request_t *)bf_slab_alloc(pool->cache);
    if (req != NULL) {
        memset(req, 0, sizeof(bf_request_t));
    }
    return req;
}

bf_status_t bf_request_pool_free(bf_request_pool_t *pool, bf_request_t *req)
{
    if (pool == NULL || pool->cache == NULL || req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    memset(req, 0, sizeof(bf_request_t));
    return bf_slab_free(pool->cache, req);
}

size_t bf_request_pool_active_count(const bf_request_pool_t *pool)
{
    if (pool == NULL || pool->cache == NULL) {
        return 0;
    }

    return bf_slab_cache_active_count(pool->cache);
}

void bf_request_pool_destroy(bf_request_pool_t *pool)
{
    if (pool == NULL) {
        return;
    }

    if (pool->cache != NULL) {
        bf_slab_cache_destroy(pool->cache);
    }
    free(pool);
}
