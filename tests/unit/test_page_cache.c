/**
 * @file test_page_cache.c
 * @brief Unit tests for BlockForge userspace page cache, LRU, Clock, and writeback.
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/page_cache.h"
#include "test_framework.h"

#define TEST_CACHE_IMG "test_cache_dev.img"

static void cleanup_test_file(void)
{
    (void)unlink(TEST_CACHE_IMG);
}

static void test_cache_hit_miss(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL; /* 16 blocks */
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_CACHE_IMG, size_bytes, block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Write known pattern directly to disk at LBA 2 */
    memset(buf, 0x33, block_size);
    ASSERT_OK(bf_dev_write_blocks(dev, 2ULL, 1U, buf));
    ASSERT_OK(bf_dev_flush(dev));

    /* Create Page Cache with LRU */
    bf_page_cache_t *cache = NULL;
    ASSERT_OK(bf_page_cache_create(dev, 4U, BF_CACHE_POLICY_LRU, &cache));
    ASSERT_NOT_NULL(cache);

    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, block_size, block_size), 0);
    memset(read_buf, 0, block_size);

    /* 1. First read: Cold miss */
    ASSERT_OK(bf_page_cache_read(cache, 2ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf, block_size), 0);

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.misses, 1ULL);
    ASSERT_EQ(stats.hits, 0ULL);

    /* 2. Second read: Warm hit */
    memset(read_buf, 0, block_size);
    ASSERT_OK(bf_page_cache_read(cache, 2ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf, block_size), 0);

    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.misses, 1ULL);
    ASSERT_EQ(stats.hits, 1ULL);
    ASSERT_TRUE(stats.hit_ratio > 0.49 && stats.hit_ratio < 0.51);

    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    free(buf);
    free(read_buf);
    cleanup_test_file();
}

static void test_cache_write_allocate_and_sync(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_CACHE_IMG, size_bytes, block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    bf_page_cache_t *cache = NULL;
    ASSERT_OK(bf_page_cache_create(dev, 4U, BF_CACHE_POLICY_LRU, &cache));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, block_size, block_size), 0);
    ASSERT_EQ(posix_memalign(&rbuf, block_size, block_size), 0);

    memset(wbuf, 0x77, block_size);

    /* Write-allocate at LBA 5 */
    ASSERT_OK(bf_page_cache_write(cache, 5ULL, 1U, wbuf));

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.dirty_pages, 1U);

    /* Read back through cache: instant hit */
    ASSERT_OK(bf_page_cache_read(cache, 5ULL, 1U, rbuf));
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    /* Read directly from disk before sync: must be unwritten (zeros) */
    memset(rbuf, 0xFF, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 5ULL, 1U, rbuf));
    memset(wbuf, 0, block_size);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    /* Flush dirty pages to disk via sync */
    ASSERT_OK(bf_page_cache_sync(cache));
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.dirty_pages, 0U);
    ASSERT_EQ(stats.writebacks, 1ULL);

    /* Read directly from disk after sync: data is now persisted! */
    memset(wbuf, 0x77, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 5ULL, 1U, rbuf));
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    free(wbuf);
    free(rbuf);
    cleanup_test_file();
}

static void test_lru_eviction_order(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_CACHE_IMG, size_bytes, block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    /* Capacity = 3 pages */
    bf_page_cache_t *cache = NULL;
    ASSERT_OK(bf_page_cache_create(dev, 3U, BF_CACHE_POLICY_LRU, &cache));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Read LBA 0 (miss) */
    ASSERT_OK(bf_page_cache_read(cache, 0ULL, 1U, buf));
    /* Read LBA 1 (miss) */
    ASSERT_OK(bf_page_cache_read(cache, 1ULL, 1U, buf));
    /* Read LBA 2 (miss) -> Cache has [2, 1, 0] */
    ASSERT_OK(bf_page_cache_read(cache, 2ULL, 1U, buf));

    /* Touch LBA 0 (hit) -> Moves LBA 0 to MRU, LRU is now LBA 1: [0, 2, 1] */
    ASSERT_OK(bf_page_cache_read(cache, 0ULL, 1U, buf));

    /* Read LBA 3 (miss) -> Must evict LRU (LBA 1)! */
    ASSERT_OK(bf_page_cache_read(cache, 3ULL, 1U, buf));

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.evictions, 1ULL);

    /* Reading LBA 0 must still be a HIT */
    uint64_t hits_before = stats.hits;
    ASSERT_OK(bf_page_cache_read(cache, 0ULL, 1U, buf));
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.hits, hits_before + 1ULL);

    /* Reading evicted LBA 1 must be a MISS */
    uint64_t misses_before = stats.misses;
    ASSERT_OK(bf_page_cache_read(cache, 1ULL, 1U, buf));
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.misses, misses_before + 1ULL);

    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    free(buf);
    cleanup_test_file();
}

static void test_clock_eviction_policy(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_CACHE_IMG, size_bytes, block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    /* Capacity = 3 pages with Clock policy */
    bf_page_cache_t *cache = NULL;
    ASSERT_OK(bf_page_cache_create(dev, 3U, BF_CACHE_POLICY_CLOCK, &cache));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Fill cache */
    ASSERT_OK(bf_page_cache_read(cache, 0ULL, 1U, buf));
    ASSERT_OK(bf_page_cache_read(cache, 1ULL, 1U, buf));
    ASSERT_OK(bf_page_cache_read(cache, 2ULL, 1U, buf));

    /* Touch LBA 0 to refresh reference bit */
    ASSERT_OK(bf_page_cache_read(cache, 0ULL, 1U, buf));

    /* Access LBA 3 (causes clock hand sweep) */
    ASSERT_OK(bf_page_cache_read(cache, 3ULL, 1U, buf));

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.evictions, 1ULL);

    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    free(buf);
    cleanup_test_file();
}

static void test_dirty_eviction_writeback(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_CACHE_IMG, size_bytes, block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    /* Small cache: capacity = 2 pages */
    bf_page_cache_t *cache = NULL;
    ASSERT_OK(bf_page_cache_create(dev, 2U, BF_CACHE_POLICY_LRU, &cache));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, block_size, block_size), 0);
    ASSERT_EQ(posix_memalign(&rbuf, block_size, block_size), 0);

    /* Dirty page at LBA 0 */
    memset(wbuf, 0xAA, block_size);
    ASSERT_OK(bf_page_cache_write(cache, 0ULL, 1U, wbuf));

    /* Dirty page at LBA 1 */
    memset(wbuf, 0xBB, block_size);
    ASSERT_OK(bf_page_cache_write(cache, 1ULL, 1U, wbuf));

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.dirty_pages, 2U);
    ASSERT_EQ(stats.writebacks, 0ULL);

    /* Write to LBA 2 -> Forces eviction of LBA 0! */
    memset(wbuf, 0xCC, block_size);
    ASSERT_OK(bf_page_cache_write(cache, 2ULL, 1U, wbuf));

    /* Since LBA 0 was dirty, it MUST have been written back to disk before being evicted! */
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_EQ(stats.evictions, 1ULL);
    ASSERT_EQ(stats.writebacks, 1ULL);

    /* Verify LBA 0 is on disk */
    memset(rbuf, 0, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, rbuf));
    memset(wbuf, 0xAA, block_size);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    free(wbuf);
    free(rbuf);
    cleanup_test_file();
}

int main(void)
{
    TEST_SUITE_INIT("Page Cache Tests");

    RUN_TEST(test_cache_hit_miss);
    RUN_TEST(test_cache_write_allocate_and_sync);
    RUN_TEST(test_lru_eviction_order);
    RUN_TEST(test_clock_eviction_policy);
    RUN_TEST(test_dirty_eviction_writeback);

    TEST_SUITE_SUMMARY();
}
