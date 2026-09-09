/**
 * @file test_fuzz.c
 * @brief Unit tests for Hardened Fuzzing Subsystem.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/fuzz.h"
#include "blockforge/virtual_bdev.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: Mutator Sanity & PRNG Uniformity                                   */
/* ========================================================================== */

static void test_fuzz_mutator_sanity(void)
{
    bf_fuzz_mutator_t mut;
    bf_fuzz_mutator_init(&mut, 0x123456789ABCDEF0ULL);

    uint8_t orig_buf[64];
    uint8_t mut_buf[64];
    memset(orig_buf, 0xAA, sizeof(orig_buf));
    memcpy(mut_buf, orig_buf, sizeof(orig_buf));

    /* Apply 10 mutations */
    for (int i = 0; i < 10; ++i) {
        bf_fuzz_mutate_buffer(&mut, mut_buf, sizeof(mut_buf));
    }

    /* Buffer must differ from original */
    ASSERT_TRUE(memcmp(orig_buf, mut_buf, sizeof(orig_buf)) != 0);
    ASSERT_EQ(mut.total_mutations, 10ULL);
}

/* ========================================================================== */
/* Test 2: Fuzzing WAL Binary Record Decoder (10,000 Iterations)              */
/* ========================================================================== */

static void test_fuzz_wal_record_target(void)
{
    bf_fuzz_mutator_t mut;
    bf_fuzz_mutator_init(&mut, 0xDEADBEEFCAFE0001ULL);

    bf_fuzz_stats_t stats;
    ASSERT_EQ(bf_fuzz_run_wal_target(&mut, 10000, &stats), BF_STATUS_OK);

    ASSERT_EQ(stats.iterations, 10000ULL);
    ASSERT_EQ(stats.crashes_detected, 0ULL);
    ASSERT_TRUE(stats.errors_handled > 0);
    ASSERT_TRUE(stats.iterations_per_sec > 100000.0);
}

/* ========================================================================== */
/* Test 3: Fuzzing NVMe SQE Command Parsing (5,000 Iterations)                */
/* ========================================================================== */

static void test_fuzz_nvme_sqe_target(void)
{
    bf_fuzz_mutator_t mut;
    bf_fuzz_mutator_init(&mut, 0xCAFEBABE11223344ULL);

    bf_fuzz_stats_t stats;
    ASSERT_EQ(bf_fuzz_run_nvme_target(&mut, 5000, &stats), BF_STATUS_OK);

    ASSERT_EQ(stats.iterations, 5000ULL);
    ASSERT_EQ(stats.crashes_detected, 0ULL);
    ASSERT_TRUE(stats.errors_handled > 0);
}

/* ========================================================================== */
/* Test 4: Fuzzing CLI Argument Parser (5,000 Iterations)                     */
/* ========================================================================== */

static void test_fuzz_argparse_target(void)
{
    bf_fuzz_mutator_t mut;
    bf_fuzz_mutator_init(&mut, 0x9988776655443322ULL);

    bf_fuzz_stats_t stats;
    ASSERT_EQ(bf_fuzz_run_argparse_target(&mut, 5000, &stats), BF_STATUS_OK);

    ASSERT_EQ(stats.iterations, 5000ULL);
    ASSERT_EQ(stats.crashes_detected, 0ULL);
    ASSERT_TRUE(stats.errors_handled > 0);
}

/* ========================================================================== */
/* Test 5: Fuzzing Block Device I/O Parameters                                */
/* ========================================================================== */

static void test_fuzz_block_device_bounds(void)
{
    bf_virtual_bdev_t *bdev = NULL;
    ASSERT_EQ(bf_virtual_bdev_open(NULL, 16, &bdev), BF_STATUS_OK);
    ASSERT_TRUE(bdev != NULL);

    bf_fuzz_mutator_t mut;
    bf_fuzz_mutator_init(&mut, 0x5566778899AABBCCULL);

    uint8_t buf[4096];
    memset(buf, 0x55, sizeof(buf));

    /* Send 1,000 mutated/boundary I/O requests */
    for (int i = 0; i < 1000; ++i) {
        uint64_t sector = bf_fuzz_rand64(&mut);
        uint32_t num_sectors = (uint32_t)(bf_fuzz_rand64(&mut) % 1000);

        bf_status_t st = bf_virtual_bdev_read(bdev, sector, num_sectors, buf);
        /* If sector is within 16 MiB (32768 sectors), may succeed; else must return BF_ERR_OUT_OF_BOUNDS */
        if (sector + num_sectors > 32768ULL || num_sectors == 0) {
            ASSERT_TRUE(st == BF_ERR_OUT_OF_BOUNDS || st == BF_ERR_INVALID_ARG);
        }

        st = bf_virtual_bdev_write(bdev, sector, num_sectors, buf);
        if (sector + num_sectors > 32768ULL || num_sectors == 0) {
            ASSERT_TRUE(st == BF_ERR_OUT_OF_BOUNDS || st == BF_ERR_INVALID_ARG);
        }
    }

    (void)bf_virtual_bdev_close(bdev);
}

/* ========================================================================== */
/* Test Suite Entry Point                                                     */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Hardened Fuzzing & Mutation Testing Suite");

    RUN_TEST(test_fuzz_mutator_sanity);
    RUN_TEST(test_fuzz_wal_record_target);
    RUN_TEST(test_fuzz_nvme_sqe_target);
    RUN_TEST(test_fuzz_argparse_target);
    RUN_TEST(test_fuzz_block_device_bounds);

    TEST_SUITE_SUMMARY();
}
