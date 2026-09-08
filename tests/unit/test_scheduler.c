/**
 * @file test_scheduler.c
 * @brief Unit tests for BlockForge pluggable I/O schedulers (FIFO, Deadline, SCAN).
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/engine.h"
#include "blockforge/request.h"
#include "blockforge/scheduler.h"
#include "test_framework.h"

#define TEST_SCHED_IMG "test_sched_dev.img"

static void cleanup_test_file(void)
{
    (void)unlink(TEST_SCHED_IMG);
}

static void test_fifo_scheduler(void)
{
    bf_scheduler_t *sched = NULL;
    ASSERT_OK(bf_sched_fifo_create(8U, &sched));
    ASSERT_NOT_NULL(sched);
    ASSERT_EQ(strcmp(bf_sched_get_name(sched), "FIFO"), 0);
    ASSERT_FALSE(bf_sched_has_work(sched));
    ASSERT_EQ(bf_sched_size(sched), 0U);

    bf_request_t r1, r2, r3;
    ASSERT_OK(bf_request_init(&r1, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&r2, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&r3, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));

    ASSERT_OK(bf_sched_insert(sched, &r1));
    ASSERT_OK(bf_sched_insert(sched, &r2));
    ASSERT_OK(bf_sched_insert(sched, &r3));
    ASSERT_EQ(bf_sched_size(sched), 3U);
    ASSERT_TRUE(bf_sched_has_work(sched));

    bf_request_t *out = NULL;
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r1);

    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r2);

    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r3);

    ASSERT_FALSE(bf_sched_has_work(sched));
    ASSERT_EQ(bf_sched_next(sched, &out), BF_ERR_NOT_FOUND);

    bf_sched_destroy(sched);
}

static void test_deadline_starvation_and_priority(void)
{
    bf_scheduler_t *sched = NULL;
    /* 50ms read expiry, 500ms write expiry, force write after 2 consecutive reads */
    ASSERT_OK(bf_sched_deadline_create(16U, 50000000ULL, 500000000ULL, 2U, &sched));
    ASSERT_NOT_NULL(sched);
    ASSERT_EQ(strcmp(bf_sched_get_name(sched), "Deadline"), 0);

    char dummy_buf[4096];
    bf_request_t w1, w2, r1, r2, r3;
    ASSERT_OK(bf_request_init(&w1, BF_OP_WRITE, 0, 1, dummy_buf, NULL, NULL));
    ASSERT_OK(bf_request_init(&w2, BF_OP_WRITE, 1, 1, dummy_buf, NULL, NULL));
    ASSERT_OK(bf_request_init(&r1, BF_OP_READ,  2, 1, dummy_buf, NULL, NULL));
    ASSERT_OK(bf_request_init(&r2, BF_OP_READ,  3, 1, dummy_buf, NULL, NULL));
    ASSERT_OK(bf_request_init(&r3, BF_OP_READ,  4, 1, dummy_buf, NULL, NULL));

    /* Insert writes first, then reads */
    ASSERT_OK(bf_sched_insert(sched, &w1));
    ASSERT_OK(bf_sched_insert(sched, &w2));
    ASSERT_OK(bf_sched_insert(sched, &r1));
    ASSERT_OK(bf_sched_insert(sched, &r2));
    ASSERT_OK(bf_sched_insert(sched, &r3));

    bf_request_t *out = NULL;

    /* 1. Reads have priority over non-expired writes: r1 first */
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r1);

    /* 2. r2 second (streak count = 2) */
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r2);

    /* 3. Starvation limit reached (2 reads): write w1 MUST be forced! */
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &w1);

    /* 4. Now read r3 can be serviced */
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &r3);

    /* 5. Remaining write w2 */
    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &w2);

    /* 6. Verify preemption when read is explicitly expired */
    bf_request_t exp_read, fresh_write;
    ASSERT_OK(bf_request_init(&fresh_write, BF_OP_WRITE, 10, 1, dummy_buf, NULL, NULL));
    ASSERT_OK(bf_request_init(&exp_read, BF_OP_READ, 11, 1, dummy_buf, NULL, NULL));
    exp_read.submit_time_ns = 1ULL; /* Far in the past: guaranteed expired */

    ASSERT_OK(bf_sched_insert(sched, &fresh_write));
    ASSERT_OK(bf_sched_insert(sched, &exp_read));

    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &exp_read);

    ASSERT_OK(bf_sched_next(sched, &out));
    ASSERT_EQ(out, &fresh_write);

    ASSERT_FALSE(bf_sched_has_work(sched));
    bf_sched_destroy(sched);
}

static void test_scan_lba_sweep(void)
{
    bf_scheduler_t *sched = NULL;
    ASSERT_OK(bf_sched_scan_create(16U, &sched));
    ASSERT_NOT_NULL(sched);
    ASSERT_EQ(strcmp(bf_sched_get_name(sched), "SCAN"), 0);

    char dummy_buf[4096];
    bf_request_t r[5];
    uint64_t scrambled_lbas[5] = { 100ULL, 10ULL, 50ULL, 20ULL, 80ULL };

    for (size_t i = 0; i < 5; ++i) {
        ASSERT_OK(bf_request_init(&r[i], BF_OP_WRITE, scrambled_lbas[i], 1, dummy_buf, NULL, NULL));
        ASSERT_OK(bf_sched_insert(sched, &r[i]));
    }

    ASSERT_EQ(bf_sched_size(sched), 5U);

    /* Sweep UP: starting at 0, should visit 10, 20, 50, 80, 100 */
    uint64_t expected_up[5] = { 10ULL, 20ULL, 50ULL, 80ULL, 100ULL };
    for (size_t i = 0; i < 5; ++i) {
        bf_request_t *out = NULL;
        ASSERT_OK(bf_sched_next(sched, &out));
        ASSERT_EQ(out->lba, expected_up[i]);
    }

    ASSERT_FALSE(bf_sched_has_work(sched));

    /* Now current_lba is 100. Insert requests behind current_lba: 15, 75, 30 */
    bf_request_t r_rev[3];
    uint64_t behind_lbas[3] = { 15ULL, 75ULL, 30ULL };
    for (size_t i = 0; i < 3; ++i) {
        ASSERT_OK(bf_request_init(&r_rev[i], BF_OP_WRITE, behind_lbas[i], 1, dummy_buf, NULL, NULL));
        ASSERT_OK(bf_sched_insert(sched, &r_rev[i]));
    }

    /* Direction should reverse to DOWN: visiting 75, 30, 15 */
    uint64_t expected_down[3] = { 75ULL, 30ULL, 15ULL };
    for (size_t i = 0; i < 3; ++i) {
        bf_request_t *out = NULL;
        ASSERT_OK(bf_sched_next(sched, &out));
        ASSERT_EQ(out->lba, expected_down[i]);
    }

    ASSERT_FALSE(bf_sched_has_work(sched));
    bf_sched_destroy(sched);
}

static void test_engine_scheduler_integration(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 128ULL * 1024ULL; /* 32 blocks */
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_SCHED_IMG,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    bf_engine_t *engine = NULL;
    ASSERT_OK(bf_engine_create(dev, 16U, &engine));

    /* Attach SCAN scheduler */
    bf_scheduler_t *scan_sched = NULL;
    ASSERT_OK(bf_sched_scan_create(16U, &scan_sched));
    bf_engine_set_scheduler(engine, scan_sched);
    ASSERT_EQ(bf_engine_get_scheduler(engine), scan_sched);

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Submit scrambled writes */
    bf_request_t reqs[4];
    uint64_t lbas[4] = { 12ULL, 3ULL, 9ULL, 1ULL };

    for (size_t i = 0; i < 4; ++i) {
        ASSERT_OK(bf_request_init(&reqs[i], BF_OP_WRITE, lbas[i], 1, buf, NULL, NULL));
        ASSERT_OK(bf_engine_submit(engine, &reqs[i]));
    }

    ASSERT_EQ(bf_engine_get_pending_count(engine), 4U);

    uint32_t processed = 0U;
    ASSERT_OK(bf_engine_process(engine, 0U, &processed));
    ASSERT_EQ(processed, 4U);
    ASSERT_EQ(bf_engine_get_completed_count(engine), 4U);

    /* Verify reaped order is sorted by SCAN: 1, 3, 9, 12 */
    uint64_t expected[4] = { 1ULL, 3ULL, 9ULL, 12ULL };
    for (size_t i = 0; i < 4; ++i) {
        bf_request_t *reaped = NULL;
        ASSERT_OK(bf_engine_reap(engine, &reaped));
        ASSERT_EQ(reaped->lba, expected[i]);
        ASSERT_EQ(reaped->state, BF_REQ_STATE_COMPLETED);
    }

    bf_engine_destroy(engine);
    bf_sched_destroy(scan_sched);
    bf_dev_destroy(dev);
    free(buf);
    cleanup_test_file();
}

int main(void)
{
    TEST_SUITE_INIT("I/O Scheduler Tests");

    RUN_TEST(test_fifo_scheduler);
    RUN_TEST(test_deadline_starvation_and_priority);
    RUN_TEST(test_scan_lba_sweep);
    RUN_TEST(test_engine_scheduler_integration);

    TEST_SUITE_SUMMARY();
}
