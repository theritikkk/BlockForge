/**
 * @file page_cache.c
 * @brief Userspace page cache implementation with O(1) hash indexing and writeback.
 */

#include <stdlib.h>
#include <string.h>

#include "blockforge/page_cache.h"
#include "eviction.h"

struct bf_page_cache {
    bf_block_device_t    *dev;
    uint32_t              capacity;
    uint32_t              count;
    uint32_t              block_size;
    bf_page_t            *pages;
    uint8_t              *data_arena;
    bf_page_t           **hash_buckets;
    uint32_t              num_buckets;
    uint32_t              bucket_mask;
    bf_eviction_policy_t *eviction;
    bf_cache_stats_t      stats;
};

static inline uint32_t hash_lba(uint64_t lba, uint32_t mask)
{
    /* Fibonacci / golden ratio multiplicative hashing for 64-bit integers */
    return (uint32_t)((lba * 11400714819323198485ULL) & (uint64_t)mask);
}

static bf_page_t *lookup_page(const bf_page_cache_t *cache, uint64_t lba)
{
    uint32_t bucket = hash_lba(lba, cache->bucket_mask);
    bf_page_t *curr = cache->hash_buckets[bucket];

    while (curr != NULL) {
        if (curr->lba == lba) {
            return curr;
        }
        curr = curr->hash_next;
    }

    return NULL;
}

static void hash_insert(bf_page_cache_t *cache, bf_page_t *page)
{
    uint32_t bucket = hash_lba(page->lba, cache->bucket_mask);
    page->hash_next = cache->hash_buckets[bucket];
    cache->hash_buckets[bucket] = page;
}

static void hash_remove(bf_page_cache_t *cache, bf_page_t *page)
{
    uint32_t bucket = hash_lba(page->lba, cache->bucket_mask);
    bf_page_t **curr_ptr = &cache->hash_buckets[bucket];

    while (*curr_ptr != NULL) {
        if (*curr_ptr == page) {
            *curr_ptr = page->hash_next;
            page->hash_next = NULL;
            return;
        }
        curr_ptr = &(*curr_ptr)->hash_next;
    }
}

static bf_status_t get_or_evict_page(bf_page_cache_t *cache, bf_page_t **out_page)
{
    if (cache->count < cache->capacity) {
        *out_page = &cache->pages[cache->count++];
        return BF_STATUS_OK;
    }

    /* Cache is saturated: select eviction victim */
    bf_page_t *victim = cache->eviction->ops->select_victim(cache->eviction);
    if (victim == NULL) {
        return BF_ERR_BUSY; /* All pages in cache are pinned */
    }

    /* If victim is dirty, synchronously write it back before repurposing frame */
    if ((victim->flags & BF_PAGE_F_DIRTY) != 0U) {
        bf_status_t st = bf_dev_write_blocks(cache->dev, victim->lba, 1U, victim->data);
        if (st != BF_STATUS_OK) {
            return st;
        }
        cache->stats.writebacks++;
        cache->stats.dirty_pages--;
    }

    hash_remove(cache, victim);
    cache->stats.evictions++;

    victim->flags     = BF_PAGE_F_CLEAN;
    victim->pin_count = 0U;
    victim->hash_next = NULL;
    victim->lru_prev  = NULL;
    victim->lru_next  = NULL;

    *out_page = victim;
    return BF_STATUS_OK;
}

bf_status_t bf_page_cache_create(bf_block_device_t *dev,
                                 uint32_t capacity_pages,
                                 bf_cache_policy_t policy,
                                 bf_page_cache_t **out_cache)
{
    if (dev == NULL || out_cache == NULL || capacity_pages < 2U) {
        return BF_ERR_INVALID_ARG;
    }

    *out_cache = NULL;

    bf_page_cache_t *cache = (bf_page_cache_t *)calloc(1U, sizeof(bf_page_cache_t));
    if (cache == NULL) {
        return BF_ERR_NO_MEM;
    }

    cache->dev        = dev;
    cache->capacity   = capacity_pages;
    cache->count      = 0U;
    cache->block_size = bf_dev_get_block_size(dev);

    /* Allocate page descriptors */
    cache->pages = (bf_page_t *)calloc(capacity_pages, sizeof(bf_page_t));
    if (cache->pages == NULL) {
        free(cache);
        return BF_ERR_NO_MEM;
    }

    /* Preallocate contiguous 4 KB aligned data arena */
    size_t arena_bytes = (size_t)capacity_pages * (size_t)cache->block_size;
    if (posix_memalign((void **)&cache->data_arena, cache->block_size, arena_bytes) != 0) {
        free(cache->pages);
        free(cache);
        return BF_ERR_NO_MEM;
    }
    memset(cache->data_arena, 0, arena_bytes);

    /* Slice contiguous arena into 4 KB page frames */
    for (uint32_t i = 0; i < capacity_pages; ++i) {
        cache->pages[i].data  = cache->data_arena + ((size_t)i * (size_t)cache->block_size);
        cache->pages[i].flags = BF_PAGE_F_CLEAN;
    }

    /* Initialize hash buckets (power-of-two >= capacity * 2) */
    uint32_t buckets = 16U;
    while (buckets < capacity_pages * 2U) {
        buckets <<= 1U;
    }
    cache->num_buckets  = buckets;
    cache->bucket_mask  = buckets - 1U;
    cache->hash_buckets = (bf_page_t **)calloc(buckets, sizeof(bf_page_t *));
    if (cache->hash_buckets == NULL) {
        free(cache->data_arena);
        free(cache->pages);
        free(cache);
        return BF_ERR_NO_MEM;
    }

    /* Initialize eviction policy */
    bf_status_t st = BF_STATUS_OK;
    if (policy == BF_CACHE_POLICY_CLOCK) {
        st = bf_evict_clock_create(capacity_pages, &cache->eviction);
    } else {
        st = bf_evict_lru_create(capacity_pages, &cache->eviction);
    }

    if (st != BF_STATUS_OK) {
        free(cache->hash_buckets);
        free(cache->data_arena);
        free(cache->pages);
        free(cache);
        return st;
    }

    cache->stats.total_pages = capacity_pages;

    *out_cache = cache;
    return BF_STATUS_OK;
}

bf_status_t bf_page_cache_read(bf_page_cache_t *cache,
                               uint64_t lba,
                               uint32_t num_blocks,
                               void *buf)
{
    if (cache == NULL || buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (num_blocks == 0U) {
        return BF_STATUS_OK;
    }

    uint8_t *dest = (uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; ++i) {
        uint64_t curr_lba = lba + (uint64_t)i;
        bf_page_t *page = lookup_page(cache, curr_lba);

        if (page != NULL) {
            /* Cache Hit */
            memcpy(dest + ((size_t)i * (size_t)cache->block_size), page->data, cache->block_size);
            cache->eviction->ops->touch(cache->eviction, page);
            cache->stats.hits++;
        } else {
            /* Cache Miss */
            cache->stats.misses++;

            bf_page_t *new_page = NULL;
            bf_status_t st = get_or_evict_page(cache, &new_page);
            if (st != BF_STATUS_OK) {
                return st;
            }

            st = bf_dev_read_blocks(cache->dev, curr_lba, 1U, new_page->data);
            if (st != BF_STATUS_OK) {
                return st;
            }

            new_page->lba   = curr_lba;
            new_page->flags = BF_PAGE_F_CLEAN;

            hash_insert(cache, new_page);
            cache->eviction->ops->insert(cache->eviction, new_page);

            memcpy(dest + ((size_t)i * (size_t)cache->block_size), new_page->data, cache->block_size);
        }
    }

    return BF_STATUS_OK;
}

bf_status_t bf_page_cache_write(bf_page_cache_t *cache,
                                uint64_t lba,
                                uint32_t num_blocks,
                                const void *buf)
{
    if (cache == NULL || buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (num_blocks == 0U) {
        return BF_STATUS_OK;
    }

    const uint8_t *src = (const uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; ++i) {
        uint64_t curr_lba = lba + (uint64_t)i;
        bf_page_t *page = lookup_page(cache, curr_lba);

        if (page != NULL) {
            /* Hit on existing cached page */
            memcpy(page->data, src + ((size_t)i * (size_t)cache->block_size), cache->block_size);
            if ((page->flags & BF_PAGE_F_DIRTY) == 0U) {
                page->flags |= BF_PAGE_F_DIRTY;
                page->flags &= ~BF_PAGE_F_CLEAN;
                cache->stats.dirty_pages++;
            }
            cache->eviction->ops->touch(cache->eviction, page);
            cache->stats.hits++;
        } else {
            /* Write-allocate on miss */
            cache->stats.misses++;

            bf_page_t *new_page = NULL;
            bf_status_t st = get_or_evict_page(cache, &new_page);
            if (st != BF_STATUS_OK) {
                return st;
            }

            new_page->lba   = curr_lba;
            memcpy(new_page->data, src + ((size_t)i * (size_t)cache->block_size), cache->block_size);
            new_page->flags = BF_PAGE_F_DIRTY;
            cache->stats.dirty_pages++;

            hash_insert(cache, new_page);
            cache->eviction->ops->insert(cache->eviction, new_page);
        }
    }

    return BF_STATUS_OK;
}

bf_status_t bf_page_cache_sync(bf_page_cache_t *cache)
{
    if (cache == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    for (uint32_t i = 0; i < cache->count; ++i) {
        bf_page_t *page = &cache->pages[i];
        if ((page->flags & BF_PAGE_F_DIRTY) != 0U) {
            bf_status_t st = bf_dev_write_blocks(cache->dev, page->lba, 1U, page->data);
            if (st != BF_STATUS_OK) {
                return st;
            }
            page->flags &= ~BF_PAGE_F_DIRTY;
            page->flags |= BF_PAGE_F_CLEAN;
            cache->stats.writebacks++;
            cache->stats.dirty_pages--;
        }
    }

    return bf_dev_flush(cache->dev);
}

void bf_page_cache_get_stats(const bf_page_cache_t *cache, bf_cache_stats_t *out_stats)
{
    if (cache == NULL || out_stats == NULL) {
        return;
    }

    *out_stats = cache->stats;
    out_stats->clean_pages = cache->count - cache->stats.dirty_pages;

    uint64_t total_ops = cache->stats.hits + cache->stats.misses;
    if (total_ops > 0ULL) {
        out_stats->hit_ratio = (double)cache->stats.hits / (double)total_ops;
    } else {
        out_stats->hit_ratio = 0.0;
    }
}

void bf_page_cache_destroy(bf_page_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }

    /* Best-effort writeback; a destructor has no caller to report to */
    BF_IGNORE_STATUS(bf_page_cache_sync(cache));

    if (cache->eviction != NULL) {
        cache->eviction->ops->destroy(cache->eviction);
        cache->eviction = NULL;
    }

    if (cache->hash_buckets != NULL) {
        free(cache->hash_buckets);
        cache->hash_buckets = NULL;
    }

    if (cache->data_arena != NULL) {
        free(cache->data_arena);
        cache->data_arena = NULL;
    }

    if (cache->pages != NULL) {
        free(cache->pages);
        cache->pages = NULL;
    }

    free(cache);
}
