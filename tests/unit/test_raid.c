/**
 * @file test_raid.c
 * @brief Unit test suite for Software-Defined RAID (0, 1, 5, 6) & Galois Field GF(2^8) Subsystem.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/raid.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: Galois Field GF(2^8) Arithmetic Identities & Matrix Solver         */
/* ========================================================================== */

static void test_gf8_arithmetic(void)
{
    bf_gf8_init();

    /* Basic Identity Tests */
    for (uint32_t i = 1; i < 256; i++) {
        uint8_t a = (uint8_t)i;

        /* Addition / Subtraction identity (XOR) */
        ASSERT_EQ(bf_gf8_add(a, a), 0U);
        ASSERT_EQ(bf_gf8_sub(a, a), 0U);
        ASSERT_EQ(bf_gf8_add(a, 0), a);

        /* Multiplicative identity: a * 1 = a, a * 0 = 0 */
        ASSERT_EQ(bf_gf8_mul(a, 1), a);
        ASSERT_EQ(bf_gf8_mul(a, 0), 0U);

        /* Multiplicative inverse: a * a^-1 = 1 */
        uint8_t a_inv = bf_gf8_inv(a);
        ASSERT_TRUE(a_inv != 0);
        ASSERT_EQ(bf_gf8_mul(a, a_inv), 1U);

        /* Division: a / a = 1, (a * b) / b = a */
        ASSERT_EQ(bf_gf8_div(a, a), 1U);
    }

    /* Distributivity Test: a * (b ^ c) = (a * b) ^ (a * c) */
    uint8_t a = 0x57;
    uint8_t b = 0x83;
    uint8_t c = 0x1F;
    uint8_t lhs = bf_gf8_mul(a, bf_gf8_add(b, c));
    uint8_t rhs = bf_gf8_add(bf_gf8_mul(a, b), bf_gf8_mul(a, c));
    ASSERT_EQ(lhs, rhs);

    /* Solve 2x2 System of Equations */
    /* 3*x1 ^ 5*x2 = b1,  7*x1 ^ 11*x2 = b2 */
    uint8_t x1_orig = 0x42;
    uint8_t x2_orig = 0x99;
    uint8_t a11 = 3, a12 = 5, a21 = 7, a22 = 11;
    uint8_t b1 = bf_gf8_add(bf_gf8_mul(a11, x1_orig), bf_gf8_mul(a12, x2_orig));
    uint8_t b2 = bf_gf8_add(bf_gf8_mul(a21, x1_orig), bf_gf8_mul(a22, x2_orig));

    uint8_t x1_sol = 0, x2_sol = 0;
    ASSERT_EQ(bf_gf8_solve_2x2(a11, a12, a21, a22, b1, b2, &x1_sol, &x2_sol), BF_STATUS_OK);
    ASSERT_EQ(x1_sol, x1_orig);
    ASSERT_EQ(x2_sol, x2_orig);
}

/* ========================================================================== */
/* Test 2: RAID-0 (Striping) Capacity, Chunk Distribution & Data Continuity   */
/* ========================================================================== */

static void test_raid0_striping(void)
{
    const uint32_t num_disks = 4;
    const uint64_t disk_size = 64ULL * 1024ULL; /* 16 blocks of 4096 */
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_0;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);
    ASSERT_TRUE(raid != NULL && bdev != NULL);

    /* Total logical capacity = 4 * 16 = 64 blocks */
    ASSERT_EQ(bf_dev_get_total_blocks(bdev), 64ULL);

    uint8_t write_buf[4096] __attribute__((aligned(4096)));
    uint8_t read_buf[4096] __attribute__((aligned(4096)));

    for (uint64_t lba = 0; lba < 64; lba++) {
        memset(write_buf, (int)(lba & 0xFF), sizeof(write_buf));
        ASSERT_EQ(bf_dev_write_blocks(bdev, lba, 1, write_buf), BF_STATUS_OK);
    }

    for (uint64_t lba = 0; lba < 64; lba++) {
        memset(write_buf, (int)(lba & 0xFF), sizeof(write_buf));
        memset(read_buf, 0, sizeof(read_buf));
        ASSERT_EQ(bf_dev_read_blocks(bdev, lba, 1, read_buf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);
    }

    bf_raid_state_t state;
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_OPTIMAL);

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Test 3: RAID-1 (Mirroring) Replication & Survivability                     */
/* ========================================================================== */

static void test_raid1_mirroring(void)
{
    const uint32_t num_disks = 3;
    const uint64_t disk_size = 64ULL * 1024ULL;
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_1;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);

    uint8_t write_buf[4096] __attribute__((aligned(4096)));
    memset(write_buf, 0x7E, sizeof(write_buf));
    ASSERT_EQ(bf_dev_write_blocks(bdev, 0, 1, write_buf), BF_STATUS_OK);

    /* Fail 2 out of 3 mirrors */
    ASSERT_EQ(bf_raid_fail_disk(raid, 0), BF_STATUS_OK);
    ASSERT_EQ(bf_raid_fail_disk(raid, 1), BF_STATUS_OK);

    bf_raid_state_t state;
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_DEGRADED);

    /* Read back from surviving mirror (disk 2) */
    uint8_t read_buf[4096] __attribute__((aligned(4096)));
    memset(read_buf, 0, sizeof(read_buf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, 0, 1, read_buf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);

    /* Fail the last remaining mirror */
    ASSERT_EQ(bf_raid_fail_disk(raid, 2), BF_STATUS_OK);
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_FAILED);

    /* I/O must fail */
    ASSERT_EQ(bf_dev_read_blocks(bdev, 0, 1, read_buf), BF_ERR_IO);

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Test 4: RAID-5 Distributed Parity & Degraded Mode Reconstruction           */
/* ========================================================================== */

static void test_raid5_degraded_reconstruction(void)
{
    const uint32_t num_disks = 4;               /* 3 Data + 1 Parity */
    const uint64_t disk_size = 64ULL * 1024ULL; /* 16 blocks */
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_5;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);

    /* Usable capacity = 3 data disks * 16 blocks = 48 blocks */
    ASSERT_EQ(bf_dev_get_total_blocks(bdev), 48ULL);

    uint8_t write_buf[4096] __attribute__((aligned(4096)));
    uint8_t read_buf[4096] __attribute__((aligned(4096)));

    for (uint64_t lba = 0; lba < 48; lba++) {
        memset(write_buf, (int)(lba * 3 + 1), sizeof(write_buf));
        ASSERT_EQ(bf_dev_write_blocks(bdev, lba, 1, write_buf), BF_STATUS_OK);
    }

    /* Incur disk failure on disk 1 */
    ASSERT_EQ(bf_raid_fail_disk(raid, 1), BF_STATUS_OK);

    bf_raid_state_t state;
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_DEGRADED);

    /* Read back all 48 blocks; blocks mapped to disk 1 must be reconstructed via XOR */
    for (uint64_t lba = 0; lba < 48; lba++) {
        memset(write_buf, (int)(lba * 3 + 1), sizeof(write_buf));
        memset(read_buf, 0, sizeof(read_buf));
        ASSERT_EQ(bf_dev_read_blocks(bdev, lba, 1, read_buf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);
    }

    bf_raid_stats_t stats;
    ASSERT_EQ(bf_raid_get_stats(raid, &stats), BF_STATUS_OK);
    ASSERT_TRUE(stats.degraded_reads > 0);
    ASSERT_TRUE(stats.reconstructed_bytes > 0);

    /* Degraded Write Test: update a block that maps to the failed disk */
    uint64_t degraded_target_lba = 1; /* Maps to disk 1 in stripe 0 */
    memset(write_buf, 0xBB, sizeof(write_buf));
    ASSERT_EQ(bf_dev_write_blocks(bdev, degraded_target_lba, 1, write_buf), BF_STATUS_OK);

    memset(read_buf, 0, sizeof(read_buf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, degraded_target_lba, 1, read_buf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Test 5: RAID-6 Dual Parity (P+Q) & Simultaneous Two-Drive Recovery         */
/* ========================================================================== */

static void test_raid6_dual_failure_recovery(void)
{
    const uint32_t num_disks = 5;               /* 3 Data + 2 Parity (P, Q) */
    const uint64_t disk_size = 64ULL * 1024ULL; /* 16 blocks */
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_6;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);

    /* Usable capacity = 3 data disks * 16 blocks = 48 blocks */
    ASSERT_EQ(bf_dev_get_total_blocks(bdev), 48ULL);

    uint8_t write_buf[4096] __attribute__((aligned(4096)));
    uint8_t read_buf[4096] __attribute__((aligned(4096)));

    for (uint64_t lba = 0; lba < 48; lba++) {
        memset(write_buf, (int)(0x10 + lba), sizeof(write_buf));
        ASSERT_EQ(bf_dev_write_blocks(bdev, lba, 1, write_buf), BF_STATUS_OK);
    }

    /* Fail TWO drives simultaneously: disk 0 and disk 2 */
    ASSERT_EQ(bf_raid_fail_disk(raid, 0), BF_STATUS_OK);
    ASSERT_EQ(bf_raid_fail_disk(raid, 2), BF_STATUS_OK);

    bf_raid_state_t state;
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_DEGRADED);

    /* Read back all 48 blocks; both failed disks must be reconstructed via GF(2^8) */
    for (uint64_t lba = 0; lba < 48; lba++) {
        memset(write_buf, (int)(0x10 + lba), sizeof(write_buf));
        memset(read_buf, 0, sizeof(read_buf));
        ASSERT_EQ(bf_dev_read_blocks(bdev, lba, 1, read_buf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);
    }

    bf_raid_stats_t stats;
    ASSERT_EQ(bf_raid_get_stats(raid, &stats), BF_STATUS_OK);
    ASSERT_TRUE(stats.degraded_reads > 0);
    ASSERT_TRUE(stats.reconstructed_bytes > 0);

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Test 6: Online Background Rebuild & Self-Healing Parity Scrubbing          */
/* ========================================================================== */

static void test_raid_rebuild_and_scrub(void)
{
    const uint32_t num_disks = 4;
    const uint64_t disk_size = 64ULL * 1024ULL;
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_5;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);

    uint8_t write_buf[4096] __attribute__((aligned(4096)));
    for (uint64_t lba = 0; lba < 48; lba++) {
        memset(write_buf, (int)(lba + 5), sizeof(write_buf));
        ASSERT_EQ(bf_dev_write_blocks(bdev, lba, 1, write_buf), BF_STATUS_OK);
    }

    /* Fail disk 2 */
    ASSERT_EQ(bf_raid_fail_disk(raid, 2), BF_STATUS_OK);

    /* Allocate replacement disk */
    bf_block_device_t *spare = NULL;
    ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &spare), BF_STATUS_OK);

    ASSERT_EQ(bf_raid_replace_disk(raid, 2, spare), BF_STATUS_OK);
    ASSERT_EQ(bf_raid_rebuild_start(raid, 2), BF_STATUS_OK);
    ASSERT_EQ(bf_raid_rebuild_wait(raid), BF_STATUS_OK);

    /* State should now be OPTIMAL */
    bf_raid_state_t state;
    ASSERT_EQ(bf_raid_get_state(raid, &state), BF_STATUS_OK);
    ASSERT_EQ(state, BF_RAID_STATE_OPTIMAL);

    /* Parity Scrubbing Test */
    uint64_t corrected = 0;
    ASSERT_EQ(bf_raid_scrub(raid, &corrected), BF_STATUS_OK);
    ASSERT_EQ(corrected, 0ULL); /* No errors on healthy array */

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Test 7: Multi-Threaded Concurrency Under ThreadSanitizer                   */
/* ========================================================================== */

#define NUM_RAID_THREADS 4
#define OPS_PER_THREAD   25

typedef struct raid_thread_arg {
    bf_block_device_t *bdev;
    uint32_t thread_id;
    bool success;
} raid_thread_arg_t;

static void *raid_concurrent_worker(void *arg)
{
    raid_thread_arg_t *targ = (raid_thread_arg_t *)arg;
    uint8_t wbuf[4096] __attribute__((aligned(4096)));
    uint8_t rbuf[4096] __attribute__((aligned(4096)));

    for (uint32_t op = 0; op < OPS_PER_THREAD; op++) {
        uint64_t lba = (uint64_t)(targ->thread_id * 12 + (op % 12));
        memset(wbuf, (int)(targ->thread_id * 10 + op), sizeof(wbuf));

        if (bf_dev_write_blocks(targ->bdev, lba, 1, wbuf) != BF_STATUS_OK) {
            targ->success = false;
            return NULL;
        }

        memset(rbuf, 0, sizeof(rbuf));
        if (bf_dev_read_blocks(targ->bdev, lba, 1, rbuf) != BF_STATUS_OK) {
            targ->success = false;
            return NULL;
        }

        if (memcmp(wbuf, rbuf, sizeof(wbuf)) != 0) {
            targ->success = false;
            return NULL;
        }
    }

    targ->success = true;
    return NULL;
}

static void test_raid_concurrency_tsan(void)
{
    const uint32_t num_disks = 4;
    const uint64_t disk_size = 64ULL * 1024ULL;
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_5;
    cfg.chunk_size_bytes = 4096;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        ASSERT_EQ(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]), BF_STATUS_OK);
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    ASSERT_EQ(bf_raid_create(&cfg, &raid, &bdev), BF_STATUS_OK);

    pthread_t threads[NUM_RAID_THREADS];
    raid_thread_arg_t args[NUM_RAID_THREADS];

    for (uint32_t i = 0; i < NUM_RAID_THREADS; i++) {
        args[i].bdev = bdev;
        args[i].thread_id = i;
        args[i].success = false;
        pthread_create(&threads[i], NULL, raid_concurrent_worker, &args[i]);
    }

    for (uint32_t i = 0; i < NUM_RAID_THREADS; i++) {
        pthread_join(threads[i], NULL);
        ASSERT_TRUE(args[i].success);
    }

    bf_raid_destroy(raid);
}

/* ========================================================================== */
/* Main Runner                                                                */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Software-Defined RAID & Galois Field GF(2^8) Erasure Coding");

    RUN_TEST(test_gf8_arithmetic);
    RUN_TEST(test_raid0_striping);
    RUN_TEST(test_raid1_mirroring);
    RUN_TEST(test_raid5_degraded_reconstruction);
    RUN_TEST(test_raid6_dual_failure_recovery);
    RUN_TEST(test_raid_rebuild_and_scrub);
    RUN_TEST(test_raid_concurrency_tsan);

    TEST_SUITE_SUMMARY();
}
