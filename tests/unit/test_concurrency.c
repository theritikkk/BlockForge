/**
 * @file test_concurrency.c
 * @brief Unit and multi-threaded stress tests for lock-free rings and thread pool.
 */

#include "blockforge/block_device.h"
#include "blockforge/ring_buffer.h"
#include "blockforge/thread_pool.h"
#include "test_framework.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <string.h>

/* ========================================================================== */
/* Test 1: SPSC Single-Threaded Semantics & Wrap-Around                       */
/* ========================================================================== */

static void test_spsc_single_thread(void)
{
    bf_spsc_ring_t *ring = NULL;
    ASSERT_EQ(bf_spsc_create(16, &ring), BF_STATUS_OK);
    ASSERT_NOT_NULL(ring);

    ASSERT_EQ(bf_spsc_capacity(ring), 16U);
    ASSERT_EQ(bf_spsc_size(ring), 0U);
    ASSERT_TRUE(bf_spsc_is_empty(ring));
    ASSERT_FALSE(bf_spsc_is_full(ring));

    /* Fill queue */
    for (uintptr_t i = 1; i <= 16; ++i) {
        ASSERT_EQ(bf_spsc_enqueue(ring, (void *)i), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_spsc_size(ring), 16U);
    ASSERT_TRUE(bf_spsc_is_full(ring));

    /* 17th enqueue must return BF_ERR_BUSY */
    ASSERT_EQ(bf_spsc_enqueue(ring, (void *)17), BF_ERR_BUSY);

    /* Dequeue 8 items */
    for (uintptr_t i = 1; i <= 8; ++i) {
        void *val = NULL;
        ASSERT_EQ(bf_spsc_dequeue(ring, &val), BF_STATUS_OK);
        ASSERT_EQ((uintptr_t)val, i);
    }

    ASSERT_EQ(bf_spsc_size(ring), 8U);

    /* Enqueue 8 more items to exercise ring wrap-around */
    for (uintptr_t i = 17; i <= 24; ++i) {
        ASSERT_EQ(bf_spsc_enqueue(ring, (void *)i), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_spsc_size(ring), 16U);
    ASSERT_TRUE(bf_spsc_is_full(ring));

    /* Dequeue all 16 items */
    for (uintptr_t i = 9; i <= 24; ++i) {
        void *val = NULL;
        ASSERT_EQ(bf_spsc_dequeue(ring, &val), BF_STATUS_OK);
        ASSERT_EQ((uintptr_t)val, i);
    }

    ASSERT_EQ(bf_spsc_size(ring), 0U);
    ASSERT_TRUE(bf_spsc_is_empty(ring));

    /* Dequeue on empty queue returns BF_ERR_NOT_FOUND */
    void *val = NULL;
    ASSERT_EQ(bf_spsc_dequeue(ring, &val), BF_ERR_NOT_FOUND);

    bf_spsc_destroy(ring);

    /* Parameter validation */
    bf_spsc_ring_t *bad_ring = NULL;
    ASSERT_EQ(bf_spsc_create(0, &bad_ring), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_spsc_create(15, &bad_ring), BF_ERR_INVALID_ARG); /* Not power of two */
}

/* ========================================================================== */
/* Test 2: SPSC Concurrent Thread Streaming (1 Producer, 1 Consumer)          */
/* ========================================================================== */

#define SPSC_CONCURRENT_OPS 200000U

typedef struct spsc_thread_ctx {
    bf_spsc_ring_t *ring;
    uint32_t count;
    bool order_ok;
} spsc_thread_ctx_t;

static void *spsc_producer_fn(void *arg)
{
    spsc_thread_ctx_t *ctx = (spsc_thread_ctx_t *)arg;
    for (uintptr_t i = 1; i <= ctx->count; ++i) {
        while (bf_spsc_enqueue(ctx->ring, (void *)i) == BF_ERR_BUSY) {
            sched_yield();
        }
    }
    return NULL;
}

static void *spsc_consumer_fn(void *arg)
{
    spsc_thread_ctx_t *ctx = (spsc_thread_ctx_t *)arg;
    ctx->order_ok = true;

    for (uintptr_t expected = 1; expected <= ctx->count; ++expected) {
        void *val = NULL;
        while (bf_spsc_dequeue(ctx->ring, &val) == BF_ERR_NOT_FOUND) {
            sched_yield();
        }
        if ((uintptr_t)val != expected) {
            ctx->order_ok = false;
        }
    }
    return NULL;
}

static void test_spsc_concurrent_threads(void)
{
    bf_spsc_ring_t *ring = NULL;
    ASSERT_EQ(bf_spsc_create(1024, &ring), BF_STATUS_OK);

    spsc_thread_ctx_t ctx;
    ctx.ring = ring;
    ctx.count = SPSC_CONCURRENT_OPS;
    ctx.order_ok = false;

    pthread_t prod_thread, cons_thread;
    ASSERT_EQ(pthread_create(&prod_thread, NULL, spsc_producer_fn, &ctx), 0);
    ASSERT_EQ(pthread_create(&cons_thread, NULL, spsc_consumer_fn, &ctx), 0);

    pthread_join(prod_thread, NULL);
    pthread_join(cons_thread, NULL);

    ASSERT_TRUE(ctx.order_ok);
    ASSERT_TRUE(bf_spsc_is_empty(ring));

    bf_spsc_destroy(ring);
}

/* ========================================================================== */
/* Test 3: MPMC Concurrent Multi-Thread (4 Producers, 4 Consumers)            */
/* ========================================================================== */

#define MPMC_NUM_THREADS    4U
#define MPMC_OPS_PER_THREAD 50000U
#define MPMC_TOTAL_OPS      (MPMC_NUM_THREADS * MPMC_OPS_PER_THREAD)

typedef struct mpmc_bench_ctx {
    bf_mpmc_ring_t *ring;
    atomic_uint_fast64_t sum_received;
    atomic_uint_fast32_t items_received;
    atomic_bool producers_done;
} mpmc_bench_ctx_t;

static void *mpmc_producer_worker(void *arg)
{
    mpmc_bench_ctx_t *ctx = (mpmc_bench_ctx_t *)arg;
    for (uintptr_t i = 1; i <= MPMC_OPS_PER_THREAD; ++i) {
        while (bf_mpmc_enqueue(ctx->ring, (void *)i) == BF_ERR_BUSY) {
            sched_yield();
        }
    }
    return NULL;
}

static void *mpmc_consumer_worker(void *arg)
{
    mpmc_bench_ctx_t *ctx = (mpmc_bench_ctx_t *)arg;

    for (;;) {
        void *val = NULL;
        bf_status_t st = bf_mpmc_dequeue(ctx->ring, &val);
        if (st == BF_STATUS_OK) {
            atomic_fetch_add_explicit(&ctx->sum_received, (uintptr_t)val, memory_order_relaxed);
            uint32_t prev =
                (uint32_t)atomic_fetch_add_explicit(&ctx->items_received, 1U, memory_order_relaxed);
            if (prev + 1U == MPMC_TOTAL_OPS) {
                break;
            }
        } else {
            if (atomic_load_explicit(&ctx->items_received, memory_order_relaxed) >=
                MPMC_TOTAL_OPS) {
                break;
            }
            sched_yield();
        }
    }
    return NULL;
}

static void test_mpmc_concurrent_threads(void)
{
    bf_mpmc_ring_t *ring = NULL;
    ASSERT_EQ(bf_mpmc_create(1024, &ring), BF_STATUS_OK);

    mpmc_bench_ctx_t ctx;
    ctx.ring = ring;
    atomic_init(&ctx.sum_received, 0ULL);
    atomic_init(&ctx.items_received, 0U);
    atomic_init(&ctx.producers_done, false);

    pthread_t producers[MPMC_NUM_THREADS];
    pthread_t consumers[MPMC_NUM_THREADS];

    for (uint32_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        ASSERT_EQ(pthread_create(&consumers[i], NULL, mpmc_consumer_worker, &ctx), 0);
    }

    for (uint32_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        ASSERT_EQ(pthread_create(&producers[i], NULL, mpmc_producer_worker, &ctx), 0);
    }

    for (uint32_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        pthread_join(producers[i], NULL);
    }
    atomic_store_explicit(&ctx.producers_done, true, memory_order_release);

    for (uint32_t i = 0; i < MPMC_NUM_THREADS; ++i) {
        pthread_join(consumers[i], NULL);
    }

    /* Verify conservation of items and total sum */
    ASSERT_EQ(atomic_load(&ctx.items_received), MPMC_TOTAL_OPS);

    /* Expected sum: MPMC_NUM_THREADS * sum(1..MPMC_OPS_PER_THREAD) */
    uint64_t per_thread_sum = ((uint64_t)MPMC_OPS_PER_THREAD * (MPMC_OPS_PER_THREAD + 1ULL)) / 2ULL;
    uint64_t expected_total_sum = (uint64_t)MPMC_NUM_THREADS * per_thread_sum;

    ASSERT_EQ(atomic_load(&ctx.sum_received), expected_total_sum);
    ASSERT_TRUE(bf_mpmc_is_empty(ring));

    bf_mpmc_destroy(ring);
}

/* ========================================================================== */
/* Test 4: Thread Pool Lifecycle and Task Synchronization                     */
/* ========================================================================== */

typedef struct pool_task_arg {
    atomic_uint_fast64_t *counter;
    uint64_t val;
} pool_task_arg_t;

static void increment_task_fn(void *arg)
{
    pool_task_arg_t *task_arg = (pool_task_arg_t *)arg;
    atomic_fetch_add_explicit(task_arg->counter, task_arg->val, memory_order_relaxed);
}

static void test_thread_pool_lifecycle(void)
{
    bf_thread_pool_t *pool = NULL;
    ASSERT_EQ(bf_thread_pool_create(4, 128, &pool), BF_STATUS_OK);
    ASSERT_NOT_NULL(pool);

    atomic_uint_fast64_t counter;
    atomic_init(&counter, 0ULL);

    const size_t NUM_TASKS = 1000;
    pool_task_arg_t args[1000];

    for (size_t i = 0; i < NUM_TASKS; ++i) {
        args[i].counter = &counter;
        args[i].val = 1ULL;

        while (bf_thread_pool_submit(pool, increment_task_fn, &args[i]) == BF_ERR_BUSY) {
            sched_yield();
        }
    }

    /* Wait for all workers to finish */
    ASSERT_EQ(bf_thread_pool_wait_idle(pool), BF_STATUS_OK);

    ASSERT_EQ(atomic_load(&counter), (uint64_t)NUM_TASKS);
    ASSERT_EQ(bf_thread_pool_completed_tasks(pool), (uint64_t)NUM_TASKS);
    ASSERT_EQ(bf_thread_pool_active_workers(pool), 0U);

    bf_thread_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 5: Concurrent Storage I/O Tasks Dispatched via Thread Pool            */
/* ========================================================================== */

#define TEST_CONCUR_IMG    "test_concur_io.img"
#define TEST_CONCUR_BLOCKS 64ULL

typedef struct io_worker_task {
    bf_block_device_t *dev;
    uint64_t lba;
    uint8_t pattern;
    bool success;
} io_worker_task_t;

static void block_write_task(void *arg)
{
    io_worker_task_t *t = (io_worker_task_t *)arg;
    uint8_t buf[4096] __attribute__((aligned(4096)));
    memset(buf, t->pattern, sizeof(buf));

    bf_status_t st = bf_dev_write_blocks(t->dev, t->lba, 1, buf);
    t->success = (st == BF_STATUS_OK);
}

static void block_read_verify_task(void *arg)
{
    io_worker_task_t *t = (io_worker_task_t *)arg;
    uint8_t buf[4096] __attribute__((aligned(4096))) = {0};

    bf_status_t st = bf_dev_read_blocks(t->dev, t->lba, 1, buf);
    if (st != BF_STATUS_OK) {
        t->success = false;
        return;
    }

    t->success = true;
    for (size_t i = 0; i < sizeof(buf); ++i) {
        if (buf[i] != t->pattern) {
            t->success = false;
            break;
        }
    }
}

static void test_thread_pool_io_tasks(void)
{
    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = TEST_CONCUR_BLOCKS * 4096ULL;
    ASSERT_EQ(bf_file_device_open(TEST_CONCUR_IMG, size_bytes, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev),
              BF_STATUS_OK);

    bf_thread_pool_t *pool = NULL;
    ASSERT_EQ(bf_thread_pool_create(4, 64, &pool), BF_STATUS_OK);

    io_worker_task_t tasks[16];

    /* Submit 16 write tasks concurrently */
    for (uint64_t i = 0; i < 16; ++i) {
        tasks[i].dev = dev;
        tasks[i].lba = i;
        tasks[i].pattern = (uint8_t)(0x10 + i);
        tasks[i].success = false;

        ASSERT_EQ(bf_thread_pool_submit(pool, block_write_task, &tasks[i]), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_thread_pool_wait_idle(pool), BF_STATUS_OK);

    for (size_t i = 0; i < 16; ++i) {
        ASSERT_TRUE(tasks[i].success);
    }

    /* Submit 16 read-and-verify tasks concurrently */
    for (uint64_t i = 0; i < 16; ++i) {
        tasks[i].success = false;
        ASSERT_EQ(bf_thread_pool_submit(pool, block_read_verify_task, &tasks[i]), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_thread_pool_wait_idle(pool), BF_STATUS_OK);

    for (size_t i = 0; i < 16; ++i) {
        ASSERT_TRUE(tasks[i].success);
    }

    bf_thread_pool_destroy(pool);
    bf_dev_close(dev);
    bf_dev_destroy(dev);
    unlink(TEST_CONCUR_IMG);
}

/* ========================================================================== */
/* Main Test Runner                                                           */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Concurrency & Lock-Free Ring Subsystem Tests");

    RUN_TEST(test_spsc_single_thread);
    RUN_TEST(test_spsc_concurrent_threads);
    RUN_TEST(test_mpmc_concurrent_threads);
    RUN_TEST(test_thread_pool_lifecycle);
    RUN_TEST(test_thread_pool_io_tasks);

    TEST_SUITE_SUMMARY();
}
