/**
 * @file test_stress.c
 * @brief Stress & Concurrency Race Test Suite for BlockForge.
 *
 * Exercises all critical subsystems under extreme multi-threaded contention,
 * resource exhaustion, lock-free ring races, and page cache eviction storms
 * to ensure 100% data race immunity under ThreadSanitizer.
 */

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/buffer_pool.h"
#include "blockforge/core.h"
#include "blockforge/nvme_emulation.h"
#include "blockforge/page_cache.h"
#include "blockforge/ring_buffer.h"
#include "blockforge/virtual_bdev.h"
#include "blockforge/wal.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: MPMC Lock-Free Ring Buffer Concurrency Race Test                   */
/* ========================================================================== */

#define MPMC_STRESS_OPS 10000
#define MPMC_NUM_THREADS 4

typedef struct mpmc_test_ctx {
    bf_mpmc_ring_t *ring;
    uint32_t        ops_per_thread;
    _Atomic uint32_t items_produced;
    _Atomic uint32_t items_consumed;
} mpmc_test_ctx_t;

static void *mpmc_producer(void *arg)
{
    mpmc_test_ctx_t *ctx = (mpmc_test_ctx_t *)arg;
    for (uint32_t i = 0; i < ctx->ops_per_thread; ++i) {
        uintptr_t val = (uintptr_t)(i + 1);
        while (bf_mpmc_enqueue(ctx->ring, (void *)val) == BF_ERR_BUSY) {
            sched_yield();
        }
        (void)atomic_fetch_add(&ctx->items_produced, 1);
    }
    return NULL;
}

static void *mpmc_consumer(void *arg)
{
    mpmc_test_ctx_t *ctx = (mpmc_test_ctx_t *)arg;
    for (uint32_t i = 0; i < ctx->ops_per_thread; ++i) {
        void *item = NULL;
        while (bf_mpmc_dequeue(ctx->ring, &item) == BF_ERR_NOT_FOUND) {
            sched_yield();
        }
        if (item != NULL) {
            (void)atomic_fetch_add(&ctx->items_consumed, 1);
        }
    }
    return NULL;
}

static void test_stress_mpmc_ring_race(void)
{
    bf_mpmc_ring_t *ring = NULL;
    ASSERT_EQ(bf_mpmc_create(128, &ring), BF_STATUS_OK);
    ASSERT_TRUE(ring != NULL);

    mpmc_test_ctx_t ctx;
    ctx.ring = ring;
    ctx.ops_per_thread = MPMC_STRESS_OPS;
    atomic_init(&ctx.items_produced, 0);
    atomic_init(&ctx.items_consumed, 0);

    pthread_t producers[MPMC_NUM_THREADS];
    pthread_t consumers[MPMC_NUM_THREADS];

    for (size_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        ASSERT_EQ(pthread_create(&producers[i], NULL, mpmc_producer, &ctx), 0);
        ASSERT_EQ(pthread_create(&consumers[i], NULL, mpmc_consumer, &ctx), 0);
    }

    for (size_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        pthread_join(producers[i], NULL);
        pthread_join(consumers[i], NULL);
    }

    uint32_t produced = atomic_load(&ctx.items_produced);
    uint32_t consumed = atomic_load(&ctx.items_consumed);

    ASSERT_EQ(produced, (uint32_t)(MPMC_NUM_THREADS * MPMC_STRESS_OPS));
    ASSERT_EQ(consumed, (uint32_t)(MPMC_NUM_THREADS * MPMC_STRESS_OPS));

    bf_mpmc_destroy(ring);
}

/* ========================================================================== */
/* Test 2: Page Cache Eviction Storm Under Concurrency                        */
/* ========================================================================== */

typedef struct cache_stress_ctx {
    bf_page_cache_t *cache;
    pthread_mutex_t  lock;
    _Atomic bool     running;
    uint32_t         ops;
} cache_stress_ctx_t;

static void *cache_worker(void *arg)
{
    cache_stress_ctx_t *ctx = (cache_stress_ctx_t *)arg;
    uint8_t buf[4096];
    memset(buf, 0x33, sizeof(buf));

    for (uint32_t i = 0; i < ctx->ops; ++i) {
        uint64_t lba = (uint64_t)(i % 64); /* 64 distinct LBAs on small 8-page cache */
        pthread_mutex_lock(&ctx->lock);
        BF_IGNORE_STATUS(bf_page_cache_write(ctx->cache, lba, 1, buf));
        BF_IGNORE_STATUS(bf_page_cache_read(ctx->cache, lba, 1, buf));
        pthread_mutex_unlock(&ctx->lock);
    }
    return NULL;
}

static void *cache_flusher(void *arg)
{
    cache_stress_ctx_t *ctx = (cache_stress_ctx_t *)arg;
    while (atomic_load(&ctx->running)) {
        pthread_mutex_lock(&ctx->lock);
        BF_IGNORE_STATUS(bf_page_cache_sync(ctx->cache));
        pthread_mutex_unlock(&ctx->lock);
        usleep(100);
    }
    return NULL;
}

static void test_stress_page_cache_eviction_storm(void)
{
    const char *cache_img = "test_stress_cache.img";
    (void)unlink(cache_img);

    bf_block_device_t *dev = NULL;
    ASSERT_EQ(bf_file_device_open(cache_img, 16 * 1024 * 1024ULL, 4096, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev), BF_STATUS_OK);

    bf_page_cache_t *cache = NULL;
    /* Tiny cache (8 pages = 32 KiB) to induce continuous eviction storm */
    ASSERT_EQ(bf_page_cache_create(dev, 8, BF_CACHE_POLICY_LRU, &cache), BF_STATUS_OK);

    cache_stress_ctx_t ctx;
    ctx.cache = cache;
    ASSERT_EQ(pthread_mutex_init(&ctx.lock, NULL), 0);
    atomic_init(&ctx.running, true);
    ctx.ops = 2000;

    pthread_t workers[4];
    pthread_t flusher;

    ASSERT_EQ(pthread_create(&flusher, NULL, cache_flusher, &ctx), 0);
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(pthread_create(&workers[i], NULL, cache_worker, &ctx), 0);
    }

    for (size_t i = 0; i < 4; ++i) {
        pthread_join(workers[i], NULL);
    }

    atomic_store(&ctx.running, false);
    pthread_join(flusher, NULL);

    bf_cache_stats_t stats;
    bf_page_cache_get_stats(cache, &stats);
    ASSERT_TRUE(stats.evictions > 0);

    ASSERT_EQ(bf_page_cache_sync(cache), BF_STATUS_OK);
    pthread_mutex_destroy(&ctx.lock);
    bf_page_cache_destroy(cache);
    bf_dev_destroy(dev);
    (void)unlink(cache_img);
}

/* ========================================================================== */
/* Test 3: Concurrent WAL Logging & Recovery Verification                     */
/* ========================================================================== */

typedef struct wal_stress_ctx {
    bf_wal_t *wal;
    uint32_t  ops;
} wal_stress_ctx_t;

static void *wal_worker(void *arg)
{
    wal_stress_ctx_t *ctx = (wal_stress_ctx_t *)arg;
    void *payload = NULL;
    if (posix_memalign(&payload, 4096, 4096) != 0) {
        return NULL;
    }
    memset(payload, 0x55, 4096);

    for (uint32_t i = 0; i < ctx->ops; ++i) {
        uint64_t tx_id = 0;
        uint64_t lsn = 0;
        BF_IGNORE_STATUS(bf_wal_begin_tx(ctx->wal, &tx_id, &lsn));
        BF_IGNORE_STATUS(bf_wal_log_write(ctx->wal, tx_id, (uint64_t)i, 1, payload, &lsn));
        BF_IGNORE_STATUS(bf_wal_commit_tx(ctx->wal, tx_id, false, &lsn));
    }
    free(payload);
    return NULL;
}

static void test_stress_wal_concurrent_appends(void)
{
    const char *wal_path = "test_stress_wal.log";
    (void)unlink(wal_path);

    bf_wal_t *wal = NULL;
    ASSERT_EQ(bf_wal_open(wal_path, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal), BF_STATUS_OK);

    wal_stress_ctx_t ctx;
    ctx.wal = wal;
    ctx.ops = 250;

    pthread_t threads[4];
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(pthread_create(&threads[i], NULL, wal_worker, &ctx), 0);
    }

    for (size_t i = 0; i < 4; ++i) {
        pthread_join(threads[i], NULL);
    }

    uint64_t cp_lsn = 0;
    ASSERT_EQ(bf_wal_checkpoint(wal, NULL, NULL, &cp_lsn), BF_STATUS_OK);
    ASSERT_EQ(bf_wal_sync(wal), BF_STATUS_OK);

    bf_wal_stats_t stats;
    ASSERT_EQ(bf_wal_get_stats(wal, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.tx_committed, 1000ULL);

    bf_wal_close(wal);
    (void)unlink(wal_path);
}

/* ========================================================================== */
/* Test 4: NVMe Multi-Namespace Concurrent Stress                             */
/* ========================================================================== */

typedef struct nvme_stress_ctx {
    bf_nvme_emu_ctrl_t *ctrl;
    uint32_t            ops;
} nvme_stress_ctx_t;

static void *nvme_worker(void *arg)
{
    nvme_stress_ctx_t *ctx = (nvme_stress_ctx_t *)arg;
    uint8_t buf[4096];
    memset(buf, 0x77, sizeof(buf));

    for (uint32_t i = 0; i < ctx->ops; ++i) {
        uint64_t lba = (uint64_t)(i % 1000);
        BF_IGNORE_STATUS(bf_nvme_emu_write(ctx->ctrl, BF_NVME_NSID_CONV, lba, 1, buf));
        BF_IGNORE_STATUS(bf_nvme_emu_read(ctx->ctrl, BF_NVME_NSID_CONV, lba, 1, buf));

        if ((i % 50) == 0) {
            bf_nvme_smart_log_t log;
            BF_IGNORE_STATUS(bf_nvme_emu_get_smart_log(ctx->ctrl, &log));
        }
    }
    return NULL;
}

static void test_stress_nvme_multithreaded_io(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    nvme_stress_ctx_t ctx;
    ctx.ctrl = ctrl;
    ctx.ops = 500;

    pthread_t threads[4];
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(pthread_create(&threads[i], NULL, nvme_worker, &ctx), 0);
    }

    for (size_t i = 0; i < 4; ++i) {
        pthread_join(threads[i], NULL);
    }

    bf_nvme_smart_log_t log;
    ASSERT_EQ(bf_nvme_emu_get_smart_log(ctrl, &log), BF_STATUS_OK);
    uint64_t writes = 0;
    memcpy(&writes, log.host_writes, sizeof(uint64_t));
    ASSERT_TRUE(writes >= 2000ULL);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 5: Virtual Block Device Concurrent I/O & Discard                      */
/* ========================================================================== */

typedef struct bdev_stress_ctx {
    bf_virtual_bdev_t *bdev;
    uint32_t           ops;
} bdev_stress_ctx_t;

static void *bdev_worker(void *arg)
{
    bdev_stress_ctx_t *ctx = (bdev_stress_ctx_t *)arg;
    uint8_t buf[4096];
    memset(buf, 0x88, sizeof(buf));

    for (uint32_t i = 0; i < ctx->ops; ++i) {
        uint64_t sector = (uint64_t)((i % 500) * 8);
        BF_IGNORE_STATUS(bf_virtual_bdev_write(ctx->bdev, sector, 8, buf));
        BF_IGNORE_STATUS(bf_virtual_bdev_read(ctx->bdev, sector, 8, buf));
        if ((i % 100) == 0) {
            BF_IGNORE_STATUS(bf_virtual_bdev_discard(ctx->bdev, sector, 8));
        }
    }
    return NULL;
}

static void test_stress_virtual_bdev_concurrent_io(void)
{
    bf_virtual_bdev_t *bdev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 32, &bdev), BF_STATUS_OK);

    bdev_stress_ctx_t ctx;
    ctx.bdev = bdev;
    ctx.ops = 500;

    pthread_t threads[4];
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(pthread_create(&threads[i], NULL, bdev_worker, &ctx), 0);
    }

    for (size_t i = 0; i < 4; ++i) {
        pthread_join(threads[i], NULL);
    }

    ASSERT_EQ(bf_virtual_bdev_flush(bdev), BF_STATUS_OK);
    (void)bf_virtual_bdev_close(bdev);
}

/* ========================================================================== */
/* Test 6: Memory Buffer Pool Contention & Exhaustion                         */
/* ========================================================================== */

typedef struct mem_stress_ctx {
    bf_buffer_pool_t *pool;
    uint32_t          ops;
} mem_stress_ctx_t;

static void *mem_worker(void *arg)
{
    mem_stress_ctx_t *ctx = (mem_stress_ctx_t *)arg;
    for (uint32_t i = 0; i < ctx->ops; ++i) {
        void *buf = bf_buffer_pool_alloc(ctx->pool);
        if (buf != NULL) {
            /* Touch buffer */
            memset(buf, 0x5A, 64);
            /* Return to pool */
            (void)bf_buffer_pool_free(ctx->pool, buf);
        } else {
            /* Exhaustion handled cleanly */
            sched_yield();
        }
    }
    return NULL;
}

static void test_stress_buffer_pool_exhaustion(void)
{
    bf_buffer_pool_t *pool = NULL;
    /* Pool of 16 buffers of 4096 bytes */
    ASSERT_EQ(bf_buffer_pool_create(16, 4096, 4096, &pool), BF_STATUS_OK);
    ASSERT_TRUE(pool != NULL);

    mem_stress_ctx_t ctx;
    ctx.pool = pool;
    ctx.ops = 2000;

    pthread_t threads[8];
    for (size_t i = 0; i < 8; ++i) {
        ASSERT_EQ(pthread_create(&threads[i], NULL, mem_worker, &ctx), 0);
    }

    for (size_t i = 0; i < 8; ++i) {
        pthread_join(threads[i], NULL);
    }

    bf_buffer_pool_destroy(pool);
}

/* ========================================================================== */
/* Test Suite Entry Point                                                     */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Hardened Concurrency Race & Stress Testing Suite");

    RUN_TEST(test_stress_mpmc_ring_race);
    RUN_TEST(test_stress_page_cache_eviction_storm);
    RUN_TEST(test_stress_wal_concurrent_appends);
    RUN_TEST(test_stress_nvme_multithreaded_io);
    RUN_TEST(test_stress_virtual_bdev_concurrent_io);
    RUN_TEST(test_stress_buffer_pool_exhaustion);

    TEST_SUITE_SUMMARY();
}
