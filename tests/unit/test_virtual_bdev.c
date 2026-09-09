/**
 * @file test_virtual_bdev.c
 * @brief Unit tests for BlockForge blk-mq Virtual Block Device subsystem.
 */

#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/virtual_bdev.h"
#include "test_framework.h"

static void test_bdev_geometry_and_capacity(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 64U, &dev), BF_STATUS_OK);
    ASSERT_TRUE(dev != NULL);

    bf_bdev_geometry_t geo;
    ASSERT_EQ(bf_virtual_bdev_get_geometry(dev, &geo), BF_STATUS_OK);
    ASSERT_EQ(geo.capacity_bytes, 64ULL * 1024ULL * 1024ULL);
    ASSERT_EQ(geo.total_sectors, 131072ULL);
    ASSERT_EQ(geo.logical_block_size, 512U);
    ASSERT_EQ(geo.physical_block_size, 4096U);
    ASSERT_EQ(geo.hw_queues, 4U);
    ASSERT_EQ(geo.queue_depth, 64U);
    ASSERT_TRUE(strlen(geo.device_name) > 0U);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_close(NULL), BF_STATUS_OK);
}

static void test_bdev_sector_read_write_persistence(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 16U, &dev), BF_STATUS_OK);

    /* Single sector write & read */
    uint8_t wbuf[512];
    uint8_t rbuf[512];
    for (size_t i = 0; i < sizeof(wbuf); i++) {
        wbuf[i] = (uint8_t)((i * 17U) & 0xFFU);
    }
    memset(rbuf, 0, sizeof(rbuf));

    ASSERT_EQ(bf_virtual_bdev_write(dev, 10ULL, 1U, wbuf), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_read(dev, 10ULL, 1U, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(wbuf, rbuf, sizeof(wbuf)), 0);

    /* Multi-sector (16 sectors = 8 KiB) write & read */
    uint8_t multi_wbuf[16 * 512];
    uint8_t multi_rbuf[16 * 512];
    for (size_t i = 0; i < sizeof(multi_wbuf); i++) {
        multi_wbuf[i] = (uint8_t)((i * 31U) & 0xFFU);
    }
    memset(multi_rbuf, 0, sizeof(multi_rbuf));

    ASSERT_EQ(bf_virtual_bdev_write(dev, 256ULL, 16U, multi_wbuf), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_read(dev, 256ULL, 16U, multi_rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(multi_wbuf, multi_rbuf, sizeof(multi_wbuf)), 0);

    /* Verify stats */
    bf_bdev_stats_t stats;
    ASSERT_EQ(bf_virtual_bdev_get_stats(dev, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.write_ops, 2ULL);
    ASSERT_EQ(stats.read_ops, 2ULL);
    ASSERT_EQ(stats.write_bytes, 512ULL + (16ULL * 512ULL));
    ASSERT_EQ(stats.read_bytes, 512ULL + (16ULL * 512ULL));

    ASSERT_EQ(bf_virtual_bdev_reset_stats(dev), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_get_stats(dev, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.write_ops, 0ULL);
    ASSERT_EQ(stats.read_ops, 0ULL);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

static void test_bdev_bounds_and_overflow(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 1U, &dev), BF_STATUS_OK);

    bf_bdev_geometry_t geo;
    ASSERT_EQ(bf_virtual_bdev_get_geometry(dev, &geo), BF_STATUS_OK);
    uint64_t max_sec = geo.total_sectors;

    uint8_t buf[512];

    /* Out of bounds at exact capacity */
    ASSERT_EQ(bf_virtual_bdev_read(dev, max_sec, 1U, buf), BF_ERR_OUT_OF_BOUNDS);
    ASSERT_EQ(bf_virtual_bdev_write(dev, max_sec, 1U, buf), BF_ERR_OUT_OF_BOUNDS);

    /* Partial overflow */
    ASSERT_EQ(bf_virtual_bdev_read(dev, max_sec - 1ULL, 2U, buf), BF_ERR_OUT_OF_BOUNDS);
    ASSERT_EQ(bf_virtual_bdev_write(dev, max_sec - 1ULL, 2U, buf), BF_ERR_OUT_OF_BOUNDS);

    /* Invalid arguments */
    ASSERT_EQ(bf_virtual_bdev_read(NULL, 0ULL, 1U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_read(dev, 0ULL, 0U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_read(dev, 0ULL, 1U, NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_write(NULL, 0ULL, 1U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_write(dev, 0ULL, 0U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_write(dev, 0ULL, 1U, NULL), BF_ERR_INVALID_ARG);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

static void test_bdev_discard_and_zeroing(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 4U, &dev), BF_STATUS_OK);

    uint8_t wbuf[4 * 512];
    uint8_t rbuf[4 * 512];
    memset(wbuf, 0xEE, sizeof(wbuf));

    /* Write non-zero data */
    ASSERT_EQ(bf_virtual_bdev_write(dev, 50ULL, 4U, wbuf), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_read(dev, 50ULL, 4U, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(wbuf, rbuf, sizeof(wbuf)), 0);

    /* Discard / TRIM */
    ASSERT_EQ(bf_virtual_bdev_discard(dev, 50ULL, 4U), BF_STATUS_OK);

    /* Read back - must be zeroed */
    ASSERT_EQ(bf_virtual_bdev_read(dev, 50ULL, 4U, rbuf), BF_STATUS_OK);
    for (size_t i = 0; i < sizeof(rbuf); i++) {
        ASSERT_EQ(rbuf[i], 0U);
    }

    /* Out of bounds discard */
    bf_bdev_geometry_t geo;
    ASSERT_EQ(bf_virtual_bdev_get_geometry(dev, &geo), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_discard(dev, geo.total_sectors, 1U), BF_ERR_OUT_OF_BOUNDS);
    ASSERT_EQ(bf_virtual_bdev_discard(dev, 0ULL, 0U), BF_ERR_INVALID_ARG);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

static void test_bdev_flush_and_sync(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 2U, &dev), BF_STATUS_OK);

    ASSERT_EQ(bf_virtual_bdev_flush(dev), BF_STATUS_OK);
    ASSERT_EQ(bf_virtual_bdev_flush(NULL), BF_ERR_INVALID_ARG);

    bf_bdev_stats_t stats;
    ASSERT_EQ(bf_virtual_bdev_get_stats(dev, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.flush_ops, 1ULL);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

static void test_bdev_mbr_partition_table(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 16U, &dev), BF_STATUS_OK);

    /* Format MBR with 1 Linux partition at 2048 (1 MiB alignment) */
    uint32_t start_sec = 2048U;
    uint32_t num_sec = 25000U;
    uint8_t ptype = BF_MBR_PARTITION_TYPE_LINUX;

    ASSERT_EQ(bf_virtual_bdev_write_mbr(dev, start_sec, num_sec, ptype), BF_STATUS_OK);

    /* Read back MBR partition entry 0 */
    bf_bdev_partition_t part;
    ASSERT_EQ(bf_virtual_bdev_read_mbr(dev, 0U, &part), BF_STATUS_OK);
    ASSERT_EQ(part.status, 0x80U);
    ASSERT_EQ(part.partition_type, ptype);
    ASSERT_EQ(part.lba_start, start_sec);
    ASSERT_EQ(part.num_sectors, num_sec);

    /* Invalid partition indices */
    ASSERT_EQ(bf_virtual_bdev_read_mbr(dev, 4U, &part), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_virtual_bdev_read_mbr(NULL, 0U, &part), BF_ERR_INVALID_ARG);

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

typedef struct thread_worker_arg {
    bf_virtual_bdev_t *dev;
    uint64_t base_sector;
    uint32_t ops;
} thread_worker_arg_t;

static void *worker_thread_func(void *arg)
{
    thread_worker_arg_t *warg = (thread_worker_arg_t *)arg;
    uint8_t wbuf[512];
    uint8_t rbuf[512];

    for (uint32_t i = 0; i < warg->ops; i++) {
        uint64_t sec = warg->base_sector + (uint64_t)(i * 2U);
        memset(wbuf, (int)(i & 0xFFU), sizeof(wbuf));

        if (bf_virtual_bdev_write(warg->dev, sec, 1U, wbuf) != BF_STATUS_OK) {
            return (void *)1;
        }
        if (bf_virtual_bdev_read(warg->dev, sec, 1U, rbuf) != BF_STATUS_OK) {
            return (void *)1;
        }
        if (memcmp(wbuf, rbuf, sizeof(wbuf)) != 0) {
            return (void *)1;
        }
    }
    return NULL;
}

static void test_bdev_multithreaded_concurrent_io(void)
{
    bf_virtual_bdev_t *dev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 32U, &dev), BF_STATUS_OK);

    const uint32_t num_threads = 4U; /* 4 blk-mq hardware queues */
    const uint32_t ops_per_thread = 50U;
    pthread_t threads[4];
    thread_worker_arg_t args[4];

    for (uint32_t i = 0; i < num_threads; i++) {
        args[i].dev = dev;
        args[i].base_sector = (uint64_t)i * 1000ULL;
        args[i].ops = ops_per_thread;
        ASSERT_EQ(pthread_create(&threads[i], NULL, worker_thread_func, &args[i]), 0);
    }

    for (uint32_t i = 0; i < num_threads; i++) {
        void *res = NULL;
        ASSERT_EQ(pthread_join(threads[i], &res), 0);
        ASSERT_TRUE(res == NULL);
    }

    bf_bdev_stats_t stats;
    ASSERT_EQ(bf_virtual_bdev_get_stats(dev, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.write_ops, (uint64_t)(num_threads * ops_per_thread));
    ASSERT_EQ(stats.read_ops, (uint64_t)(num_threads * ops_per_thread));

    ASSERT_EQ(bf_virtual_bdev_close(dev), BF_STATUS_OK);
}

int main(void)
{
    TEST_SUITE_INIT("blk-mq Virtual Block Device (/dev/blockforge0)");

    RUN_TEST(test_bdev_geometry_and_capacity);
    RUN_TEST(test_bdev_sector_read_write_persistence);
    RUN_TEST(test_bdev_bounds_and_overflow);
    RUN_TEST(test_bdev_discard_and_zeroing);
    RUN_TEST(test_bdev_flush_and_sync);
    RUN_TEST(test_bdev_mbr_partition_table);
    RUN_TEST(test_bdev_multithreaded_concurrent_io);

    TEST_SUITE_SUMMARY();
}
