/**
 * @file page_cache.h
 * @brief Userspace 4 KB Page Cache with pluggable LRU and Clock eviction.
 */

#ifndef BLOCKFORGE_PAGE_CACHE_H
#define BLOCKFORGE_PAGE_CACHE_H

#include "blockforge/block_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Page Flags & Policies                                                      */
/* ========================================================================== */

#define BF_PAGE_F_CLEAN       (1U << 0)
#define BF_PAGE_F_DIRTY       (1U << 1)
#define BF_PAGE_F_PINNED      (1U << 2)
#define BF_PAGE_F_REFERENCED  (1U << 3)

typedef enum bf_cache_policy {
    BF_CACHE_POLICY_LRU   = 1, /**< Least Recently Used (doubly linked list) */
    BF_CACHE_POLICY_CLOCK = 2  /**< Clock / Second Chance (circular pointer array) */
} bf_cache_policy_t;

typedef struct bf_page {
    uint64_t        lba;            /**< Logical Block Address cached in this page */
    void           *data;           /**< Pointer into contiguous 4 KB arena */
    uint32_t        flags;          /**< BF_PAGE_F_* flags */
    uint32_t        pin_count;      /**< Active reference count (unpinned if 0) */
    struct bf_page *hash_next;      /**< Singly-linked hash collision bucket chain */
    struct bf_page *lru_prev;       /**< Doubly-linked list prev pointer */
    struct bf_page *lru_next;       /**< Doubly-linked list next pointer */
} bf_page_t;

typedef struct bf_cache_stats {
    uint64_t hits;            /**< Cache hits */
    uint64_t misses;          /**< Cache misses */
    uint64_t evictions;       /**< Pages evicted to accommodate misses */
    uint64_t writebacks;      /**< Dirty pages written back to disk */
    uint32_t dirty_pages;     /**< Current count of dirty pages in cache */
    uint32_t clean_pages;     /**< Current count of clean pages in cache */
    uint32_t total_pages;     /**< Total page capacity */
    double   hit_ratio;       /**< Hits / (Hits + Misses) */
} bf_cache_stats_t;

typedef struct bf_page_cache bf_page_cache_t;

/* ========================================================================== */
/* Page Cache API                                                             */
/* ========================================================================== */

/**
 * @brief Allocates and initializes a userspace page cache.
 * @param dev Backing block device for disk reads and writebacks.
 * @param capacity_pages Maximum page capacity (e.g. 1024 pages = 4 MiB).
 * @param policy Eviction policy (BF_CACHE_POLICY_LRU or BF_CACHE_POLICY_CLOCK).
 * @param out_cache Output pointer receiving newly allocated page cache.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_page_cache_create(bf_block_device_t *dev,
                                 uint32_t capacity_pages,
                                 bf_cache_policy_t policy,
                                 bf_page_cache_t **out_cache);

/**
 * @brief Reads contiguous blocks through the page cache.
 * @note Blocks present in cache are copied from RAM; missing blocks are fetched from device.
 */
BF_WARN_UNUSED
bf_status_t bf_page_cache_read(bf_page_cache_t *cache,
                               uint64_t lba,
                               uint32_t num_blocks,
                               void *buf);

/**
 * @brief Writes contiguous blocks through the page cache.
 * @note Employs write-allocate caching; written blocks are marked DIRTY in cache.
 */
BF_WARN_UNUSED
bf_status_t bf_page_cache_write(bf_page_cache_t *cache,
                                uint64_t lba,
                                uint32_t num_blocks,
                                const void *buf);

/**
 * @brief Flushes all dirty pages in the cache to the backing block device.
 */
BF_WARN_UNUSED
bf_status_t bf_page_cache_sync(bf_page_cache_t *cache);

/**
 * @brief Retrieves runtime cache telemetry and hit/miss statistics.
 */
void bf_page_cache_get_stats(const bf_page_cache_t *cache, bf_cache_stats_t *out_stats);

/**
 * @brief Flushes dirty pages, frees the memory arena, and destroys the page cache.
 */
void bf_page_cache_destroy(bf_page_cache_t *cache);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_PAGE_CACHE_H */
