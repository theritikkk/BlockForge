/**
 * @file test_memory.c
 * @brief Unit tests for BlockForge buffer pools, slab allocators, and request pools.
 */

#include "blockforge/buffer_pool.h"
#include "blockforge/request_pool.h"
#include "blockforge/slab.h"
#include "test_framework.h"

#include <string.h>

/* ========================================================================== */
/* Test 1: Buffer Pool Lifecycle, Alignment, and Exhaustion                   */
/* ========================================================================== */

static void test_buffer_pool_lifecycle(void)
{
    bf_buffer_pool_t *pool = NULL;
    const size_t TOTAL_BUFS = 16;
    const size_t BUF_SIZE = 4096;

    ASSERT_EQ(bf_buffer_pool_create(TOTAL_BUFS, BUF_SIZE, 4096, &pool), BF_STATUS_OK);
    ASSERT_NOT_NULL(pool);

    ASSERT_EQ(bf_buffer_pool_available(pool), TOTAL_BUFS);

    void *bufs[16];
    for (size_t i = 0; i < TOTAL_BUFS; ++i) {
        bufs[i] = bf_buffer_pool_alloc(pool);
        ASSERT_NOT_NULL(bufs[i]);

        /* Must be strictly 4096-byte page aligned */
        ASSERT_TRUE(BF_IS_ALIGNED(bufs[i], 4096));

        /* Verify buffers are unique */
        for (size_t j = 0; j < i; ++j) {
            ASSERT_NE(bufs[i], bufs[j]);
        }

        /* Write pattern to confirm buffer is writable and pre-faulted */
        memset(bufs[i], 0x5A, BUF_SIZE);
        ASSERT_EQ(((uint8_t *)bufs[i])[0], 0x5A);
        ASSERT_EQ(((uint8_t *)bufs[i])[BUF_SIZE - 1], 0x5A);
    }

    ASSERT_EQ(bf_buffer_pool_available(pool), 0);

    /* Pool is exhausted; 17th allocation must return NULL */
    void *overflow_buf = bf_buffer_pool_alloc(pool);
    ASSERT_NULL(overflow_buf);

    bf_buffer_pool_stats_t stats;
    ASSERT_EQ(bf_buffer_pool_get_stats(pool, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.allocated_count, TOTAL_BUFS);
    ASSERT_EQ(stats.peak_allocated, TOTAL_BUFS);
    ASSERT_EQ(stats.total_alloc_ops, TOTAL_BUFS);
    ASSERT_EQ(stats.alloc_failures, 1);

    /* Release half of the buffers (8 buffers) */
    for (size_t i = 0; i < 8; ++i) {
        ASSERT_EQ(bf_buffer_pool_free(pool, bufs[i]), BF_STATUS_OK);
    }
    ASSERT_EQ(bf_buffer_pool_available(pool), 8);

    /* Reallocate the 8 released buffers */
    for (size_t i = 0; i < 8; ++i) {
        bufs[i] = bf_buffer_pool_alloc(pool);
        ASSERT_NOT_NULL(bufs[i]);
        ASSERT_TRUE(BF_IS_ALIGNED(bufs[i], 4096));
    }
    ASSERT_EQ(bf_buffer_pool_available(pool), 0);

    /* Free all 16 buffers */
    for (size_t i = 0; i < TOTAL_BUFS; ++i) {
        ASSERT_EQ(bf_buffer_pool_free(pool, bufs[i]), BF_STATUS_OK);
    }
    ASSERT_EQ(bf_buffer_pool_available(pool), TOTAL_BUFS);

    bf_buffer_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 2: Double-Free Detection and Argument Validation                      */
/* ========================================================================== */

static void test_buffer_pool_double_free_and_validation(void)
{
    bf_buffer_pool_t *pool = NULL;
    ASSERT_EQ(bf_buffer_pool_create(4, 4096, 4096, &pool), BF_STATUS_OK);
    ASSERT_NOT_NULL(pool);

    void *b0 = bf_buffer_pool_alloc(pool);
    ASSERT_NOT_NULL(b0);

    /* Free successfully */
    ASSERT_EQ(bf_buffer_pool_free(pool, b0), BF_STATUS_OK);

    /* Attempt double-free -> must be rejected */
    ASSERT_EQ(bf_buffer_pool_free(pool, b0), BF_ERR_INVALID_ARG);

    /* Free NULL pointer -> rejected */
    ASSERT_EQ(bf_buffer_pool_free(pool, NULL), BF_ERR_INVALID_ARG);

    /* Free address outside pool arena -> rejected */
    int stack_var = 42;
    ASSERT_EQ(bf_buffer_pool_free(pool, &stack_var), BF_ERR_INVALID_ARG);

    /* Free misaligned address inside arena -> rejected */
    ASSERT_EQ(bf_buffer_pool_free(pool, (uint8_t *)b0 + 128), BF_ERR_INVALID_ARG);

    bf_buffer_pool_destroy(pool);

    /* Validation of creation parameters */
    bf_buffer_pool_t *bad_pool = NULL;
    ASSERT_EQ(bf_buffer_pool_create(0, 4096, 4096, &bad_pool), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_buffer_pool_create(4, 0, 4096, &bad_pool), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_buffer_pool_create(4, 4096, 1000, &bad_pool), BF_ERR_INVALID_ARG); /* Not power of 2 */
    ASSERT_EQ(bf_buffer_pool_create(4, 5000, 4096, &bad_pool), BF_ERR_ALIGNMENT);     /* 5000 not multiple of 4096 */
}

/* ========================================================================== */
/* Test 3: Slab Allocator Slot Alignment, Padding, and Lifecycle              */
/* ========================================================================== */

typedef struct test_item {
    uint64_t id;
    char     name[64];
} test_item_t;

static void item_ctor(void *obj, void *user_data)
{
    (void)user_data;
    test_item_t *item = (test_item_t *)obj;
    item->id = 0xDEADBEEF;
}

static void test_slab_cache_alloc_free(void)
{
    bf_slab_cache_t *cache = NULL;
    /* 72-byte struct with 64-byte alignment => padded to 128 bytes */
    ASSERT_EQ(bf_slab_cache_create("test_item_cache",
                                   sizeof(test_item_t),
                                   (size_t)BF_CACHE_LINE_SIZE,
                                   16,
                                   item_ctor,
                                   NULL,
                                   NULL,
                                   &cache),
              BF_STATUS_OK);
    ASSERT_NOT_NULL(cache);

    test_item_t *items[10];
    for (size_t i = 0; i < 10; ++i) {
        items[i] = (test_item_t *)bf_slab_alloc(cache);
        ASSERT_NOT_NULL(items[i]);

        /* Must be strictly 64-byte cache-line aligned */
        ASSERT_TRUE(BF_IS_ALIGNED(items[i], BF_CACHE_LINE_SIZE));

        /* Constructor must have executed */
        ASSERT_EQ(items[i]->id, 0xDEADBEEF);

        /* Write data */
        items[i]->id = (uint64_t)i;
        snprintf(items[i]->name, sizeof(items[i]->name), "item_%zu", i);
    }

    ASSERT_EQ(bf_slab_cache_active_count(cache), 10);

    /* Free all 10 items */
    for (size_t i = 0; i < 10; ++i) {
        ASSERT_EQ(bf_slab_free(cache, items[i]), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_slab_cache_active_count(cache), 0);

    /* Double free test */
    ASSERT_EQ(bf_slab_free(cache, items[0]), BF_ERR_INVALID_ARG);

    /* Foreign pointer test */
    int foreign_data = 123;
    ASSERT_EQ(bf_slab_free(cache, &foreign_data), BF_ERR_INVALID_ARG);

    bf_slab_cache_destroy(cache);
}

/* ========================================================================== */
/* Test 4: Dynamic Slab Growth and Watermark Reaping                          */
/* ========================================================================== */

static void test_slab_cache_dynamic_growth_and_reap(void)
{
    bf_slab_cache_t *cache = NULL;
    const size_t OBJS_PER_SLAB = 8;
    const size_t TOTAL_ALLOCS = 64; /* Requires 8 slabs */

    ASSERT_EQ(bf_slab_cache_create("growth_cache",
                                   32,
                                   (size_t)BF_CACHE_LINE_SIZE,
                                   OBJS_PER_SLAB,
                                   NULL,
                                   NULL,
                                   NULL,
                                   &cache),
              BF_STATUS_OK);
    ASSERT_NOT_NULL(cache);

    void *ptrs[64];
    for (size_t i = 0; i < TOTAL_ALLOCS; ++i) {
        ptrs[i] = bf_slab_alloc(cache);
        ASSERT_NOT_NULL(ptrs[i]);
        ASSERT_TRUE(BF_IS_ALIGNED(ptrs[i], BF_CACHE_LINE_SIZE));

        for (size_t j = 0; j < i; ++j) {
            ASSERT_NE(ptrs[i], ptrs[j]);
        }
    }

    bf_slab_stats_t stats;
    ASSERT_EQ(bf_slab_cache_get_stats(cache, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.active_objects, TOTAL_ALLOCS);
    ASSERT_TRUE(stats.total_slabs >= 8);

    /* Free all objects; excess empty slabs beyond watermark (2) should be freed */
    for (size_t i = 0; i < TOTAL_ALLOCS; ++i) {
        ASSERT_EQ(bf_slab_free(cache, ptrs[i]), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_slab_cache_active_count(cache), 0);

    ASSERT_EQ(bf_slab_cache_get_stats(cache, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.active_objects, 0);
    /* Reaping keeps at most max_empty (2) slabs */
    ASSERT_TRUE(stats.total_slabs <= 2);

    bf_slab_cache_destroy(cache);
}

/* ========================================================================== */
/* Test 5: Dedicated Request Pool Lifecycle & Cache-Line Padding              */
/* ========================================================================== */

static void test_request_pool_lifecycle(void)
{
    bf_request_pool_t *rpool = NULL;
    ASSERT_EQ(bf_request_pool_create(16, &rpool), BF_STATUS_OK);
    ASSERT_NOT_NULL(rpool);

    ASSERT_EQ(bf_request_pool_active_count(rpool), 0);

    bf_request_t *req1 = bf_request_pool_alloc(rpool);
    ASSERT_NOT_NULL(req1);

    /* Strictly aligned to 64 bytes */
    ASSERT_TRUE(BF_IS_ALIGNED(req1, BF_CACHE_LINE_SIZE));

    /* Initialize and simulate request lifecycle */
    char buf[4096] __attribute__((aligned(4096))) = {0};
    ASSERT_EQ(bf_request_init(req1, BF_OP_WRITE, 512, 1, buf, NULL, NULL), BF_STATUS_OK);
    req1->id = 1001;
    req1->state = BF_REQ_STATE_IN_FLIGHT;
    req1->submit_time_ns = 100000;
    req1->complete_time_ns = 200000;
    req1->status = BF_STATUS_OK;

    ASSERT_EQ(bf_request_pool_active_count(rpool), 1);

    /* Free back to pool */
    ASSERT_EQ(bf_request_pool_free(rpool, req1), BF_STATUS_OK);
    ASSERT_EQ(bf_request_pool_active_count(rpool), 0);

    /* Double-free should fail */
    ASSERT_EQ(bf_request_pool_free(rpool, req1), BF_ERR_INVALID_ARG);

    /* Reallocate: request must be freshly reset */
    bf_request_t *req2 = bf_request_pool_alloc(rpool);
    ASSERT_NOT_NULL(req2);
    ASSERT_EQ(req2->state, BF_REQ_STATE_INIT);
    ASSERT_EQ(req2->op, 0);
    ASSERT_EQ(req2->lba, 0ULL);
    ASSERT_EQ(req2->num_blocks, 0U);
    ASSERT_EQ(req2->submit_time_ns, 0ULL);

    ASSERT_EQ(bf_request_pool_free(rpool, req2), BF_STATUS_OK);
    bf_request_pool_destroy(rpool);
}

/* ========================================================================== */
/* Main Test Runner                                                           */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Memory Management Subsystem Tests");

    RUN_TEST(test_buffer_pool_lifecycle);
    RUN_TEST(test_buffer_pool_double_free_and_validation);
    RUN_TEST(test_slab_cache_alloc_free);
    RUN_TEST(test_slab_cache_dynamic_growth_and_reap);
    RUN_TEST(test_request_pool_lifecycle);

    TEST_SUITE_SUMMARY();
}
