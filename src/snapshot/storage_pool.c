/**
 * @file storage_pool.c
 * @brief Reference-counted physical block storage pool with atomic bitmap allocation.
 */

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/snapshot.h"
#include "snapshot_internal.h"

/* ========================================================================== */
/* Helper Functions for Bitmap Operations                                     */
/* ========================================================================== */

static inline bool bitmap_get(const uint8_t *bitmap, uint64_t index)
{
    return (bitmap[index >> 3U] & (uint8_t)(1U << (index & 7U))) != 0;
}

static inline void bitmap_set(uint8_t *bitmap, uint64_t index)
{
    bitmap[index >> 3U] |= (uint8_t)(1U << (index & 7U));
}

static inline void bitmap_clear(uint8_t *bitmap, uint64_t index)
{
    bitmap[index >> 3U] &= (uint8_t)~(1U << (index & 7U));
}

/* ========================================================================== */
/* Public Pool Management APIs                                                */
/* ========================================================================== */

bf_status_t bf_pool_create(const bf_pool_config_t *cfg, bf_storage_pool_t **out_pool)
{
    if (cfg == NULL || out_pool == NULL || cfg->dev == NULL ||
        cfg->block_size == 0 || cfg->total_physical_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    if (cfg->block_size != cfg->dev->block_size) {
        return BF_ERR_INVALID_ARG;
    }

    if (cfg->total_physical_blocks > cfg->dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    bf_storage_pool_t *pool = (bf_storage_pool_t *)calloc(1, sizeof(bf_storage_pool_t));
    if (pool == NULL) {
        return BF_ERR_NO_MEM;
    }

    size_t bitmap_bytes = (size_t)((cfg->total_physical_blocks + 7ULL) / 8ULL);
    pool->bitmap = (uint8_t *)calloc(1, bitmap_bytes);
    if (pool->bitmap == NULL) {
        free(pool);
        return BF_ERR_NO_MEM;
    }

    pool->ref_counts = (uint32_t *)calloc((size_t)cfg->total_physical_blocks, sizeof(uint32_t));
    if (pool->ref_counts == NULL) {
        free(pool->bitmap);
        free(pool);
        return BF_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&pool->lock, NULL) != 0) {
        free(pool->ref_counts);
        free(pool->bitmap);
        free(pool);
        return BF_ERR_INTERNAL;
    }

    pool->dev = cfg->dev;
    pool->block_size = cfg->block_size;
    pool->total_physical_blocks = cfg->total_physical_blocks;
    pool->allocated_blocks = 0;
    pool->cow_allocations = 0;
    pool->total_virt_provisioned = 0;
    pool->take_ownership = cfg->take_ownership;

    *out_pool = pool;
    return BF_STATUS_OK;
}

bf_status_t bf_pool_get_stats(const bf_storage_pool_t *pool, bf_pool_stats_t *out_stats)
{
    if (pool == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_storage_pool_t *non_const = (bf_storage_pool_t *)pool;
    pthread_mutex_lock(&non_const->lock);

    uint64_t shared = 0;
    for (uint64_t i = 0; i < pool->total_physical_blocks; i++) {
        if (pool->ref_counts[i] > 1U) {
            shared++;
        }
    }

    out_stats->total_blocks = pool->total_physical_blocks;
    out_stats->allocated_blocks = pool->allocated_blocks;
    out_stats->free_blocks = (pool->total_physical_blocks >= pool->allocated_blocks)
                             ? (pool->total_physical_blocks - pool->allocated_blocks)
                             : 0;
    out_stats->shared_blocks = shared;
    out_stats->cow_allocations = pool->cow_allocations;
    out_stats->overcommit_ratio = (pool->total_physical_blocks > 0)
                                  ? ((double)pool->total_virt_provisioned / (double)pool->total_physical_blocks)
                                  : 0.0;

    pthread_mutex_unlock(&non_const->lock);
    return BF_STATUS_OK;
}

void bf_pool_destroy(bf_storage_pool_t *pool)
{
    if (pool == NULL) {
        return;
    }

    pthread_mutex_destroy(&pool->lock);
    free(pool->bitmap);
    free(pool->ref_counts);

    if (pool->take_ownership && pool->dev != NULL) {
        if (pool->dev->ops != NULL && pool->dev->ops->destroy != NULL) {
            pool->dev->ops->destroy(pool->dev);
        }
    }

    free(pool);
}

/* ========================================================================== */
/* Internal Pool Helpers                                                      */
/* ========================================================================== */

bf_status_t bf_pool_alloc_block(bf_storage_pool_t *pool, uint64_t *out_phys_block)
{
    if (pool == NULL || out_phys_block == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&pool->lock);

    if (pool->allocated_blocks >= pool->total_physical_blocks) {
        pthread_mutex_unlock(&pool->lock);
        return BF_ERR_NO_MEM;
    }

    /* Scan for free block using 64-bit words */
    uint64_t num_words = (pool->total_physical_blocks + 63ULL) / 64ULL;
    const uint64_t *words = (const uint64_t *)(const void *)pool->bitmap;
    uint64_t free_index = UINT64_MAX;

    for (uint64_t w = 0; w < num_words; w++) {
        if (words[w] != UINT64_MAX) {
            /* Find first zero bit */
            uint64_t inverted = ~words[w];
            unsigned int bit = (unsigned int)__builtin_ctzll(inverted); /* inverted != 0 here */
            uint64_t candidate = (w * 64U) + (uint64_t)bit;
            if (candidate < pool->total_physical_blocks) {
                free_index = candidate;
                break;
            }
        }
    }

    if (free_index == UINT64_MAX) {
        /* Fallback linear bit scan for edge boundary */
        for (uint64_t i = 0; i < pool->total_physical_blocks; i++) {
            if (!bitmap_get(pool->bitmap, i)) {
                free_index = i;
                break;
            }
        }
    }

    if (free_index == UINT64_MAX) {
        pthread_mutex_unlock(&pool->lock);
        return BF_ERR_NO_MEM;
    }

    bitmap_set(pool->bitmap, free_index);
    pool->ref_counts[free_index] = 1U;
    pool->allocated_blocks++;

    *out_phys_block = free_index;
    pthread_mutex_unlock(&pool->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_pool_ref_block(bf_storage_pool_t *pool, uint64_t phys_block)
{
    if (pool == NULL || phys_block >= pool->total_physical_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&pool->lock);
    if (!bitmap_get(pool->bitmap, phys_block)) {
        pthread_mutex_unlock(&pool->lock);
        return BF_ERR_CORRUPT;
    }

    pool->ref_counts[phys_block]++;
    pthread_mutex_unlock(&pool->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_pool_free_block(bf_storage_pool_t *pool, uint64_t phys_block)
{
    if (pool == NULL || phys_block >= pool->total_physical_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&pool->lock);
    if (!bitmap_get(pool->bitmap, phys_block) || pool->ref_counts[phys_block] == 0) {
        pthread_mutex_unlock(&pool->lock);
        return BF_ERR_CORRUPT;
    }

    pool->ref_counts[phys_block]--;
    if (pool->ref_counts[phys_block] == 0) {
        bitmap_clear(pool->bitmap, phys_block);
        if (pool->allocated_blocks > 0) {
            pool->allocated_blocks--;
        }
    }

    pthread_mutex_unlock(&pool->lock);
    return BF_STATUS_OK;
}

uint32_t bf_pool_get_block_ref(bf_storage_pool_t *pool, uint64_t phys_block)
{
    if (pool == NULL || phys_block >= pool->total_physical_blocks) {
        return 0;
    }

    pthread_mutex_lock(&pool->lock);
    uint32_t ref = pool->ref_counts[phys_block];
    pthread_mutex_unlock(&pool->lock);
    return ref;
}

bf_status_t bf_pool_read_block(bf_storage_pool_t *pool, uint64_t phys_block, void *buf)
{
    if (pool == NULL || pool->dev == NULL || buf == NULL ||
        phys_block >= pool->total_physical_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    return bf_dev_read_blocks(pool->dev, phys_block, 1, buf);
}

bf_status_t bf_pool_write_block(bf_storage_pool_t *pool, uint64_t phys_block, const void *buf)
{
    if (pool == NULL || pool->dev == NULL || buf == NULL ||
        phys_block >= pool->total_physical_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    return bf_dev_write_blocks(pool->dev, phys_block, 1, buf);
}

void bf_pool_register_virtual(bf_storage_pool_t *pool, uint64_t virt_blocks)
{
    if (pool == NULL) return;
    pthread_mutex_lock(&pool->lock);
    pool->total_virt_provisioned += virt_blocks;
    pthread_mutex_unlock(&pool->lock);
}

void bf_pool_unregister_virtual(bf_storage_pool_t *pool, uint64_t virt_blocks)
{
    if (pool == NULL) return;
    pthread_mutex_lock(&pool->lock);
    if (pool->total_virt_provisioned >= virt_blocks) {
        pool->total_virt_provisioned -= virt_blocks;
    } else {
        pool->total_virt_provisioned = 0;
    }
    pthread_mutex_unlock(&pool->lock);
}

void bf_pool_record_cow(bf_storage_pool_t *pool)
{
    if (pool == NULL) return;
    pthread_mutex_lock(&pool->lock);
    pool->cow_allocations++;
    pthread_mutex_unlock(&pool->lock);
}
