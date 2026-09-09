/**
 * @file test_snapshot.c
 * @brief Unit test suite for Copy-on-Write (CoW) Snapshots, Thin Provisioning, and Clones.
 */

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/raid.h"
#include "blockforge/snapshot.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: Thin Provisioning, Sparse Reads & Dynamic Allocation               */
/* ========================================================================== */

static void test_thin_provisioning_sparse_reads(void)
{
    const uint64_t phys_blocks = 256;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size; /* 1 MiB physical */

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    /* Provision a 1 GiB virtual volume over a 1 MiB physical pool (1024x overcommit) */
    const uint64_t virt_blocks = 262144; /* 1 GiB */
    bf_volume_config_t vol_cfg = {
        .name = "thin_vol_0",
        .virtual_blocks = virt_blocks,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);

    bf_block_device_t *bdev = bf_thin_volume_get_bdev(vol);
    ASSERT_TRUE(bdev != NULL);
    ASSERT_EQ(bf_dev_get_total_blocks(bdev), virt_blocks);

    /* Sparse Reads: Unmapped blocks must return zeroes */
    uint8_t rbuf[4096] __attribute__((aligned(4096)));
    memset(rbuf, 0xEE, sizeof(rbuf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, 0, 1, rbuf), BF_STATUS_OK);
    for (size_t b = 0; b < sizeof(rbuf); b++) {
        ASSERT_EQ(rbuf[b], 0U);
    }

    memset(rbuf, 0xEE, sizeof(rbuf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, 200000, 1, rbuf), BF_STATUS_OK);
    for (size_t b = 0; b < sizeof(rbuf); b++) {
        ASSERT_EQ(rbuf[b], 0U);
    }

    /* Write to LBA 42: allocates physical block dynamically */
    uint8_t wbuf[4096] __attribute__((aligned(4096)));
    memset(wbuf, 0xA5, sizeof(wbuf));
    ASSERT_EQ(bf_dev_write_blocks(bdev, 42, 1, wbuf), BF_STATUS_OK);

    memset(rbuf, 0, sizeof(rbuf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, 42, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(wbuf, rbuf, sizeof(wbuf)), 0);

    /* Adjacent block 43 must still be unmapped zero */
    memset(rbuf, 0xEE, sizeof(rbuf));
    ASSERT_EQ(bf_dev_read_blocks(bdev, 43, 1, rbuf), BF_STATUS_OK);
    for (size_t b = 0; b < sizeof(rbuf); b++) {
        ASSERT_EQ(rbuf[b], 0U);
    }

    bf_volume_stats_t vstats;
    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.mapped_blocks, 1ULL);
    ASSERT_TRUE(vstats.sparse_reads >= 2ULL);

    bf_pool_stats_t pstats;
    ASSERT_EQ(bf_pool_get_stats(pool, &pstats), BF_STATUS_OK);
    ASSERT_EQ(pstats.allocated_blocks, 1ULL);
    ASSERT_EQ(pstats.free_blocks, phys_blocks - 1ULL);
    ASSERT_TRUE(pstats.overcommit_ratio > 200.0);

    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 2: Zero-Block Deduplication & TRIM/Discard Space Reclamation          */
/* ========================================================================== */

static void test_zero_block_dedup_and_discard(void)
{
    const uint64_t phys_blocks = 128;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "dedup_vol",
        .virtual_blocks = 1000,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);
    bf_block_device_t *bdev = bf_thin_volume_get_bdev(vol);

    uint8_t wbuf[4096] __attribute__((aligned(4096)));
    memset(wbuf, 0x77, sizeof(wbuf));
    ASSERT_EQ(bf_dev_write_blocks(bdev, 10, 1, wbuf), BF_STATUS_OK);

    bf_volume_stats_t vstats;
    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.mapped_blocks, 1ULL);

    /* Overwrite LBA 10 with all-zeros: must trigger automatic zero-dedup unmapping */
    uint8_t zero_buf[4096] __attribute__((aligned(4096)));
    memset(zero_buf, 0, sizeof(zero_buf));
    ASSERT_EQ(bf_dev_write_blocks(bdev, 10, 1, zero_buf), BF_STATUS_OK);

    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.mapped_blocks, 0ULL);
    ASSERT_TRUE(vstats.zero_blocks_deduped > 0);

    /* Allocate 5 contiguous blocks 20..24 */
    for (uint64_t i = 0; i < 5; i++) {
        memset(wbuf, (int)(i + 1), sizeof(wbuf));
        ASSERT_EQ(bf_dev_write_blocks(bdev, 20 + i, 1, wbuf), BF_STATUS_OK);
    }
    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.mapped_blocks, 5ULL);

    /* Discard / TRIM blocks 20..24 */
    ASSERT_EQ(bf_thin_volume_discard(vol, 20, 5), BF_STATUS_OK);
    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.mapped_blocks, 0ULL);
    ASSERT_EQ(vstats.discard_blocks, 5ULL);

    /* Reading back discarded blocks must return zeros */
    uint8_t rbuf[4096] __attribute__((aligned(4096)));
    for (uint64_t i = 0; i < 5; i++) {
        memset(rbuf, 0xFF, sizeof(rbuf));
        ASSERT_EQ(bf_dev_read_blocks(bdev, 20 + i, 1, rbuf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(zero_buf, rbuf, sizeof(zero_buf)), 0);
    }

    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 3: Copy-on-Write (CoW) Point-in-Time Snapshot Isolation               */
/* ========================================================================== */

static void test_cow_snapshot_isolation(void)
{
    const uint64_t phys_blocks = 256;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "source_vol",
        .virtual_blocks = 500,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);
    bf_block_device_t *vol_bdev = bf_thin_volume_get_bdev(vol);

    /* Write original data across blocks 0..9 */
    uint8_t orig_data[10][4096] __attribute__((aligned(4096)));
    for (uint64_t lba = 0; lba < 10; lba++) {
        memset(orig_data[lba], (int)(0x10 + lba), 4096);
        ASSERT_EQ(bf_dev_write_blocks(vol_bdev, lba, 1, orig_data[lba]), BF_STATUS_OK);
    }

    /* Create Snapshot "snap_v1" */
    bf_snapshot_t *snap = NULL;
    ASSERT_EQ(bf_snapshot_create(vol, "snap_v1", &snap), BF_STATUS_OK);
    ASSERT_TRUE(snap != NULL);
    bf_block_device_t *snap_bdev = bf_snapshot_get_bdev(snap);
    ASSERT_TRUE(snap_bdev != NULL);

    /* Snapshot write must be rejected as read-only */
    uint8_t dummy[4096] __attribute__((aligned(4096)));
    memset(dummy, 0xFF, sizeof(dummy));
    ASSERT_EQ(bf_dev_write_blocks(snap_bdev, 0, 1, dummy), BF_ERR_UNSUPPORTED);

    /* Overwrite blocks 0..4 on the live volume with new data */
    uint8_t new_data[5][4096] __attribute__((aligned(4096)));
    for (uint64_t lba = 0; lba < 5; lba++) {
        memset(new_data[lba], (int)(0x80 + lba), 4096);
        ASSERT_EQ(bf_dev_write_blocks(vol_bdev, lba, 1, new_data[lba]), BF_STATUS_OK);
    }

    /* Verify: Live volume must read new data */
    uint8_t rbuf[4096] __attribute__((aligned(4096)));
    for (uint64_t lba = 0; lba < 5; lba++) {
        memset(rbuf, 0, sizeof(rbuf));
        ASSERT_EQ(bf_dev_read_blocks(vol_bdev, lba, 1, rbuf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(new_data[lba], rbuf, sizeof(rbuf)), 0);
    }

    /* Verify: Snapshot must read the FROZEN ORIGINAL data (100% Bit-Perfect Isolation) */
    for (uint64_t lba = 0; lba < 10; lba++) {
        memset(rbuf, 0, sizeof(rbuf));
        ASSERT_EQ(bf_dev_read_blocks(snap_bdev, lba, 1, rbuf), BF_STATUS_OK);
        ASSERT_EQ(memcmp(orig_data[lba], rbuf, sizeof(rbuf)), 0);
    }

    bf_volume_stats_t vstats;
    ASSERT_EQ(bf_thin_volume_get_stats(vol, &vstats), BF_STATUS_OK);
    ASSERT_EQ(vstats.cow_triggers, 5ULL); /* Exactly 5 CoWs triggered */

    bf_snapshot_destroy(snap);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 4: Writable Zero-Copy Clone Branching & Multi-Branch Divergence        */
/* ========================================================================== */

static void test_zero_copy_clone_branching(void)
{
    const uint64_t phys_blocks = 256;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "base_vol",
        .virtual_blocks = 100,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);
    bf_block_device_t *vol_bdev = bf_thin_volume_get_bdev(vol);

    /* Write shared baseline block */
    uint8_t base_data[4096] __attribute__((aligned(4096)));
    memset(base_data, 0x33, sizeof(base_data));
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 5, 1, base_data), BF_STATUS_OK);

    /* Snapshot baseline */
    bf_snapshot_t *snap = NULL;
    ASSERT_EQ(bf_snapshot_create(vol, "snap_base", &snap), BF_STATUS_OK);

    /* Create TWO independent writable clones from the snapshot */
    bf_clone_t *clone1 = NULL;
    bf_clone_t *clone2 = NULL;
    ASSERT_EQ(bf_clone_create(pool, snap, "clone_dev1", &clone1), BF_STATUS_OK);
    ASSERT_EQ(bf_clone_create(pool, snap, "clone_dev2", &clone2), BF_STATUS_OK);

    bf_block_device_t *bdev1 = bf_clone_get_bdev(clone1);
    bf_block_device_t *bdev2 = bf_clone_get_bdev(clone2);
    ASSERT_TRUE(bdev1 != NULL && bdev2 != NULL);

    /* Both clones initially read identical base data */
    uint8_t rbuf[4096] __attribute__((aligned(4096)));
    ASSERT_EQ(bf_dev_read_blocks(bdev1, 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(base_data, rbuf, sizeof(rbuf)), 0);
    ASSERT_EQ(bf_dev_read_blocks(bdev2, 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(base_data, rbuf, sizeof(rbuf)), 0);

    /* Mutate LBA 5 on clone 1, mutate LBA 5 differently on clone 2 */
    uint8_t c1_data[4096] __attribute__((aligned(4096)));
    uint8_t c2_data[4096] __attribute__((aligned(4096)));
    memset(c1_data, 0x11, sizeof(c1_data));
    memset(c2_data, 0x22, sizeof(c2_data));

    ASSERT_EQ(bf_dev_write_blocks(bdev1, 5, 1, c1_data), BF_STATUS_OK);
    ASSERT_EQ(bf_dev_write_blocks(bdev2, 5, 1, c2_data), BF_STATUS_OK);

    /* Verify each branch has distinct data at LBA 5 */
    ASSERT_EQ(bf_dev_read_blocks(bdev1, 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(c1_data, rbuf, sizeof(rbuf)), 0);

    ASSERT_EQ(bf_dev_read_blocks(bdev2, 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(c2_data, rbuf, sizeof(rbuf)), 0);

    /* Snapshot and parent volume remain unchanged */
    ASSERT_EQ(bf_dev_read_blocks(bf_snapshot_get_bdev(snap), 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(base_data, rbuf, sizeof(rbuf)), 0);
    ASSERT_EQ(bf_dev_read_blocks(vol_bdev, 5, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(base_data, rbuf, sizeof(rbuf)), 0);

    bf_clone_destroy(clone1);
    bf_clone_destroy(clone2);
    bf_snapshot_destroy(snap);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 5: Instantaneous Snapshot Rollback                                    */
/* ========================================================================== */

static void test_snapshot_rollback(void)
{
    const uint64_t phys_blocks = 256;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "rollback_vol",
        .virtual_blocks = 100,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);
    bf_block_device_t *vol_bdev = bf_thin_volume_get_bdev(vol);

    /* State 1: Write initial pattern */
    uint8_t state1[4096] __attribute__((aligned(4096)));
    memset(state1, 0x11, sizeof(state1));
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 7, 1, state1), BF_STATUS_OK);

    /* Take snapshot at State 1 */
    bf_snapshot_t *snap1 = NULL;
    ASSERT_EQ(bf_snapshot_create(vol, "state1_checkpoint", &snap1), BF_STATUS_OK);

    /* State 2: Overwrite with new pattern */
    uint8_t state2[4096] __attribute__((aligned(4096)));
    memset(state2, 0x22, sizeof(state2));
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 7, 1, state2), BF_STATUS_OK);

    uint8_t rbuf[4096] __attribute__((aligned(4096)));
    ASSERT_EQ(bf_dev_read_blocks(vol_bdev, 7, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(state2, rbuf, sizeof(rbuf)), 0);

    /* Rollback volume to State 1 */
    ASSERT_EQ(bf_snapshot_rollback(vol, snap1), BF_STATUS_OK);

    /* Verify volume now reads State 1 again */
    ASSERT_EQ(bf_dev_read_blocks(vol_bdev, 7, 1, rbuf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(state1, rbuf, sizeof(rbuf)), 0);

    bf_snapshot_destroy(snap1);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 6: Change Block Tracking (CBT) Delta Diff Between Snapshots           */
/* ========================================================================== */

static void test_change_block_tracking_diff(void)
{
    const uint64_t phys_blocks = 256;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "cbt_vol",
        .virtual_blocks = 100,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);
    bf_block_device_t *vol_bdev = bf_thin_volume_get_bdev(vol);

    uint8_t buf[4096] __attribute__((aligned(4096)));
    memset(buf, 0x44, sizeof(buf));

    /* Write LBAs 10 and 20 */
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 10, 1, buf), BF_STATUS_OK);
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 20, 1, buf), BF_STATUS_OK);

    bf_snapshot_t *snap1 = NULL;
    ASSERT_EQ(bf_snapshot_create(vol, "cbt_snap1", &snap1), BF_STATUS_OK);

    /* Modify LBA 10, write new LBA 30, and write new LBA 40 */
    memset(buf, 0x55, sizeof(buf));
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 10, 1, buf), BF_STATUS_OK);
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 30, 1, buf), BF_STATUS_OK);
    ASSERT_EQ(bf_dev_write_blocks(vol_bdev, 40, 1, buf), BF_STATUS_OK);

    bf_snapshot_t *snap2 = NULL;
    ASSERT_EQ(bf_snapshot_create(vol, "cbt_snap2", &snap2), BF_STATUS_OK);

    /* Compute CBT delta diff */
    uint64_t *changed_lbas = NULL;
    size_t count = 0;
    ASSERT_EQ(bf_snapshot_diff(snap1, snap2, &changed_lbas, &count), BF_STATUS_OK);
    ASSERT_TRUE(changed_lbas != NULL);
    ASSERT_EQ(count, 3ULL);

    /* Changed LBAs must be exactly 10, 30, 40 */
    ASSERT_EQ(changed_lbas[0], 10ULL);
    ASSERT_EQ(changed_lbas[1], 30ULL);
    ASSERT_EQ(changed_lbas[2], 40ULL);

    free(changed_lbas);
    bf_snapshot_destroy(snap1);
    bf_snapshot_destroy(snap2);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Test 7: Multi-Threaded Concurrency Under ThreadSanitizer                   */
/* ========================================================================== */

#define NUM_THIN_THREADS 4
#define OPS_PER_THREAD   30

typedef struct thin_thread_arg {
    bf_thin_volume_t  *vol;
    uint32_t           thread_id;
    bool               success;
} thin_thread_arg_t;

static void *thin_concurrent_worker(void *arg)
{
    thin_thread_arg_t *targ = (thin_thread_arg_t *)arg;
    bf_block_device_t *bdev = bf_thin_volume_get_bdev(targ->vol);
    uint8_t wbuf[4096] __attribute__((aligned(4096)));
    uint8_t rbuf[4096] __attribute__((aligned(4096)));

    for (uint32_t op = 0; op < OPS_PER_THREAD; op++) {
        uint64_t lba = (uint64_t)(targ->thread_id * 16 + (op % 16));
        memset(wbuf, (int)(targ->thread_id * 10 + op + 1), sizeof(wbuf));

        if (bf_dev_write_blocks(bdev, lba, 1, wbuf) != BF_STATUS_OK) {
            targ->success = false;
            return NULL;
        }

        memset(rbuf, 0, sizeof(rbuf));
        if (bf_dev_read_blocks(bdev, lba, 1, rbuf) != BF_STATUS_OK) {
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

static void test_thin_concurrency_tsan(void)
{
    const uint64_t phys_blocks = 512;
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    ASSERT_EQ(bf_ram_device_create(phys_size, block_size, &ram_dev), BF_STATUS_OK);

    bf_pool_config_t pool_cfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    ASSERT_EQ(bf_pool_create(&pool_cfg, &pool), BF_STATUS_OK);

    bf_volume_config_t vol_cfg = {
        .name = "tsan_vol",
        .virtual_blocks = 200,
    };
    bf_thin_volume_t *vol = NULL;
    ASSERT_EQ(bf_thin_volume_create(pool, &vol_cfg, &vol), BF_STATUS_OK);

    pthread_t threads[NUM_THIN_THREADS];
    thin_thread_arg_t args[NUM_THIN_THREADS];

    for (uint32_t i = 0; i < NUM_THIN_THREADS; i++) {
        args[i].vol = vol;
        args[i].thread_id = i;
        args[i].success = false;
        pthread_create(&threads[i], NULL, thin_concurrent_worker, &args[i]);
    }

    for (uint32_t i = 0; i < NUM_THIN_THREADS; i++) {
        pthread_join(threads[i], NULL);
        ASSERT_TRUE(args[i].success);
    }

    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);
}

/* ========================================================================== */
/* Main Runner                                                                */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Copy-on-Write (CoW) Snapshots, Thin Provisioning & Clones");

    RUN_TEST(test_thin_provisioning_sparse_reads);
    RUN_TEST(test_zero_block_dedup_and_discard);
    RUN_TEST(test_cow_snapshot_isolation);
    RUN_TEST(test_zero_copy_clone_branching);
    RUN_TEST(test_snapshot_rollback);
    RUN_TEST(test_change_block_tracking_diff);
    RUN_TEST(test_thin_concurrency_tsan);

    TEST_SUITE_SUMMARY();
}
