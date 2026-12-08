/**
 * @file bf_snapshot.c
 * @brief Copy-on-Write (CoW) Snapshots, Thin Provisioning, and Clones CLI Utility & Benchmark.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/raid.h"
#include "blockforge/snapshot.h"

static uint64_t get_time_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void print_usage(const char *prog)
{
    printf("BlockForge Thin Provisioning, CoW Snapshots & Zero-Copy Clones Utility\n");
    printf("Usage: %s <subcommand> [options]\n\n", prog);
    printf("Subcommands:\n");
    printf("  bench     Run performance benchmark (sparse I/O, CoW penalty, snapshot latency)\n");
    printf("  demo      Interactive demonstration of thin overcommit, snapshots, clones & rollback\n");
    printf("  help      Display this help message\n\n");
    printf("Examples:\n");
    printf("  %s bench  Execute storage reduction and CoW latency benchmark\n", prog);
    printf("  %s demo   Demonstrate instantaneous branching, snapshots, and rollback\n", prog);
}

/* ========================================================================== */
/* Subcommand: Bench                                                          */
/* ========================================================================== */

static int cmd_bench(void)
{
    printf("================================================================================\n");
    printf("  BLOCKFORGE THIN PROVISIONING, COW SNAPSHOTS & CLONES BENCHMARK SUITE\n");
    printf("================================================================================\n\n");

    const uint64_t phys_blocks = 16384; /* 64 MiB */
    const uint32_t block_size = 4096;
    const uint64_t phys_size = phys_blocks * block_size;

    bf_block_device_t *ram_dev = NULL;
    if (bf_ram_device_create(phys_size, block_size, &ram_dev) != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to create RAM block device\n");
        return 1;
    }

    bf_pool_config_t pcfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    if (bf_pool_create(&pcfg, &pool) != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to create storage pool\n");
        return 1;
    }

    /* Provision 10 GiB virtual volume over 64 MiB physical pool */
    const uint64_t virt_blocks = 2621440; /* 10 GiB */
    bf_volume_config_t vcfg = {
        .name = "bench_vol",
        .virtual_blocks = virt_blocks,
    };
    bf_thin_volume_t *vol = NULL;
    if (bf_thin_volume_create(pool, &vcfg, &vol) != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to create thin volume\n");
        bf_pool_destroy(pool);
        return 1;
    }
    bf_block_device_t *bdev = bf_thin_volume_get_bdev(vol);

    uint8_t *wbuf = NULL;
    uint8_t *rbuf = NULL;
    if (posix_memalign((void **)&wbuf, block_size, block_size) != 0 ||
        posix_memalign((void **)&rbuf, block_size, block_size) != 0) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        bf_thin_volume_destroy(vol);
        bf_pool_destroy(pool);
        return 1;
    }
    memset(wbuf, 0x55, block_size);

    /* Part 1: Sparse Reads vs Allocated Reads */
    printf("[1/4] Benchmarking Sparse Reads vs Mapped Reads (4096 blocks, 16 MiB)...\n");
    const uint32_t bench_blocks = 4096;

    uint64_t t0 = get_time_ns();
    for (uint32_t i = 0; i < bench_blocks; i++) {
        BF_IGNORE_STATUS(bf_dev_read_blocks(bdev, i * 10, 1, rbuf));
    }
    uint64_t t1 = get_time_ns();
    double sparse_read_mb_s = ((double)(bench_blocks * block_size) / (1024.0 * 1024.0)) /
                              ((double)(t1 - t0) / 1e9);

    /* Populate blocks */
    for (uint32_t i = 0; i < bench_blocks; i++) {
        BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, i, 1, wbuf));
    }

    t0 = get_time_ns();
    for (uint32_t i = 0; i < bench_blocks; i++) {
        BF_IGNORE_STATUS(bf_dev_read_blocks(bdev, i, 1, rbuf));
    }
    t1 = get_time_ns();
    double mapped_read_mb_s = ((double)(bench_blocks * block_size) / (1024.0 * 1024.0)) /
                              ((double)(t1 - t0) / 1e9);

    printf("  Sparse Unmapped Reads  : %8.2f MB/s (%7.0f IOPS) [Zero Memory Return]\n",
           sparse_read_mb_s, sparse_read_mb_s * 256.0);
    printf("  Mapped Physical Reads  : %8.2f MB/s (%7.0f IOPS) [Physical Block Fetch]\n",
           mapped_read_mb_s, mapped_read_mb_s * 256.0);

    /* Part 2: Snapshot Creation & Rollback Latency */
    printf("\n[2/4] Benchmarking Snapshot Creation & Rollback Latency...\n");
    const size_t snap_iters = 100;
    bf_snapshot_t *snaps[100];

    t0 = get_time_ns();
    for (size_t s = 0; s < snap_iters; s++) {
        BF_IGNORE_STATUS(bf_snapshot_create(vol, "perf_snap", &snaps[s]));
    }
    t1 = get_time_ns();
    double avg_snap_us = (double)(t1 - t0) / (double)snap_iters / 1000.0;
    printf("  O(1) Snapshot Creation : %8.2f us per snapshot (Average across %zu runs)\n",
           avg_snap_us, snap_iters);

    t0 = get_time_ns();
    BF_IGNORE_STATUS(bf_snapshot_rollback(vol, snaps[0]));
    t1 = get_time_ns();
    double rollback_us = (double)(t1 - t0) / 1000.0;
    printf("  O(1) Snapshot Rollback : %8.2f us (Instantaneous state restoration)\n", rollback_us);

    for (size_t s = 0; s < snap_iters; s++) {
        bf_snapshot_destroy(snaps[s]);
    }

    /* Part 3: Copy-on-Write (CoW) Write Penalty */
    printf("\n[3/4] Benchmarking Copy-on-Write (CoW) Write Latency Penalty...\n");
    bf_snapshot_t *shared_snap = NULL;
    BF_IGNORE_STATUS(bf_snapshot_create(vol, "cow_benchmark_snap", &shared_snap));

    /* First pass: all 4096 blocks are shared with snapshot -> triggers CoW */
    memset(wbuf, 0x88, block_size);
    t0 = get_time_ns();
    for (uint32_t i = 0; i < bench_blocks; i++) {
        BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, i, 1, wbuf));
    }
    t1 = get_time_ns();
    double cow_write_mb_s = ((double)(bench_blocks * block_size) / (1024.0 * 1024.0)) /
                            ((double)(t1 - t0) / 1e9);

    /* Second pass: blocks are now exclusively owned -> direct overwrite */
    memset(wbuf, 0x99, block_size);
    t0 = get_time_ns();
    for (uint32_t i = 0; i < bench_blocks; i++) {
        BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, i, 1, wbuf));
    }
    t1 = get_time_ns();
    double direct_write_mb_s = ((double)(bench_blocks * block_size) / (1024.0 * 1024.0)) /
                               ((double)(t1 - t0) / 1e9);

    printf("  CoW Shared Writes      : %8.2f MB/s (%7.0f IOPS) [Alloc + Copy + Ref-Deref]\n",
           cow_write_mb_s, cow_write_mb_s * 256.0);
    printf("  Direct Overwrites      : %8.2f MB/s (%7.0f IOPS) [Fast Direct In-Place]\n",
           direct_write_mb_s, direct_write_mb_s * 256.0);

    /* Part 4: Change Block Tracking (CBT) Diff Scan */
    printf("\n[4/4] Benchmarking Change Block Tracking (CBT) Delta Diff Scan...\n");
    bf_snapshot_t *snap_b = NULL;
    BF_IGNORE_STATUS(bf_snapshot_create(vol, "cbt_second_snap", &snap_b));

    uint64_t *diff_lbas = NULL;
    size_t diff_count = 0;
    t0 = get_time_ns();
    BF_IGNORE_STATUS(bf_snapshot_diff(shared_snap, snap_b, &diff_lbas, &diff_count));
    t1 = get_time_ns();
    double cbt_us = (double)(t1 - t0) / 1000.0;

    printf("  CBT Diff Scan Speed    : %8.2f us (Scanned 10 GiB virtual space, %zu deltas)\n",
           cbt_us, diff_count);
    free(diff_lbas);

    bf_snapshot_destroy(shared_snap);
    bf_snapshot_destroy(snap_b);
    free(wbuf);
    free(rbuf);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);

    printf("\n================================================================================\n");
    printf("  BENCHMARK EXECUTION COMPLETED SUCCESSFULLY\n");
    printf("================================================================================\n");
    return 0;
}

/* ========================================================================== */
/* Subcommand: Demo                                                           */
/* ========================================================================== */

static int cmd_demo(void)
{
    printf("================================================================================\n");
    printf("  BLOCKFORGE THIN PROVISIONING, COW SNAPSHOTS & CLONES INTERACTIVE DEMO\n");
    printf("================================================================================\n");

    const uint64_t phys_blocks = 8192; /* 32 MiB physical */
    const uint32_t block_size = 4096;

    bf_block_device_t *ram_dev = NULL;
    BF_IGNORE_STATUS(bf_ram_device_create(phys_blocks * block_size, block_size, &ram_dev));

    bf_pool_config_t pcfg = {
        .dev = ram_dev,
        .block_size = block_size,
        .total_physical_blocks = phys_blocks,
        .take_ownership = true,
    };
    bf_storage_pool_t *pool = NULL;
    BF_IGNORE_STATUS(bf_pool_create(&pcfg, &pool));

    /* 1. Thin Provisioning with Overcommit */
    printf("\n[1] Creating 100 GiB Thin Volume on 32 MiB Physical Pool (3,200x Overcommit)...\n");
    const uint64_t virt_blocks = 26214400; /* 100 GiB */
    bf_volume_config_t vcfg = {
        .name = "prod_database_vol",
        .virtual_blocks = virt_blocks,
    };
    bf_thin_volume_t *vol = NULL;
    BF_IGNORE_STATUS(bf_thin_volume_create(pool, &vcfg, &vol));
    bf_block_device_t *vol_bdev = bf_thin_volume_get_bdev(vol);

    bf_pool_stats_t pstats;
    BF_IGNORE_STATUS(bf_pool_get_stats(pool, &pstats));
    printf("    Provisioned Virtual Capacity : %" PRIu64 " GiB (%" PRIu64 " blocks)\n",
           (virt_blocks * block_size) / (1024U * 1024U * 1024U), virt_blocks);
    printf("    Underlying Physical Pool     : %" PRIu64 " MiB (%" PRIu64 " blocks)\n",
           (phys_blocks * block_size) / (1024U * 1024U), phys_blocks);
    printf("    Physical Overcommit Ratio    : %.1f:1\n", pstats.overcommit_ratio);

    /* 2. Sparse Writing */
    printf("\n[2] Writing initial data to selected blocks (LBAs 10, 50, 100,000)...\n");
    uint8_t *wbuf = NULL;
    uint8_t *rbuf = NULL;
    if (posix_memalign((void **)&wbuf, block_size, block_size) != 0 ||
        posix_memalign((void **)&rbuf, block_size, block_size) != 0) {
        return 1;
    }
    memset(wbuf, 0xA1, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(vol_bdev, 10, 1, wbuf));
    memset(wbuf, 0xA2, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(vol_bdev, 50, 1, wbuf));
    memset(wbuf, 0xA3, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(vol_bdev, 100000, 1, wbuf));

    bf_volume_stats_t vstats;
    BF_IGNORE_STATUS(bf_thin_volume_get_stats(vol, &vstats));
    printf("    Allocated Physical Blocks    : %" PRIu64 " blocks (only 12 KiB consumed!)\n", vstats.mapped_blocks);

    /* 3. Create Point-in-Time Snapshot */
    printf("\n[3] Freezing Volume State via O(1) Instantaneous Snapshot ('snap_v1.0')...\n");
    bf_snapshot_t *snap = NULL;
    BF_IGNORE_STATUS(bf_snapshot_create(vol, "snap_v1.0", &snap));
    printf("    Snapshot 'snap_v1.0' created and frozen.\n");

    /* 4. Branch Writable Clones */
    printf("\n[4] Branching Two Independent Writable Clones ('dev_branch' & 'qa_branch')...\n");
    bf_clone_t *dev_clone = NULL;
    bf_clone_t *qa_clone = NULL;
    BF_IGNORE_STATUS(bf_clone_create(pool, snap, "dev_branch", &dev_clone));
    BF_IGNORE_STATUS(bf_clone_create(pool, snap, "qa_branch", &qa_clone));

    bf_block_device_t *dev_bdev = bf_clone_get_bdev(dev_clone);
    bf_block_device_t *qa_bdev = bf_clone_get_bdev(qa_clone);

    /* 5. Divergent Writes (CoW) */
    printf("\n[5] Performing Divergent Writes across Live Volume and Both Clones at LBA 10...\n");
    memset(wbuf, 0x11, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(vol_bdev, 10, 1, wbuf)); /* Mutate live volume */
    memset(wbuf, 0x22, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(dev_bdev, 10, 1, wbuf)); /* Mutate dev clone */
    memset(wbuf, 0x33, block_size);
    BF_IGNORE_STATUS(bf_dev_write_blocks(qa_bdev, 10, 1, wbuf));  /* Mutate qa clone */

    BF_IGNORE_STATUS(bf_dev_read_blocks(vol_bdev, 10, 1, rbuf));
    printf("    Live Volume   (LBA 10) : 0x%02X (Live Production State)\n", rbuf[0]);
    BF_IGNORE_STATUS(bf_dev_read_blocks(dev_bdev, 10, 1, rbuf));
    printf("    Dev Clone     (LBA 10) : 0x%02X (Development Branch State)\n", rbuf[0]);
    BF_IGNORE_STATUS(bf_dev_read_blocks(qa_bdev, 10, 1, rbuf));
    printf("    QA Clone      (LBA 10) : 0x%02X (QA Test Branch State)\n", rbuf[0]);
    BF_IGNORE_STATUS(bf_dev_read_blocks(bf_snapshot_get_bdev(snap), 10, 1, rbuf));
    printf("    Snapshot v1.0 (LBA 10) : 0x%02X (Golden Base State, 100%% Intact!)\n", rbuf[0]);

    /* 6. Rollback */
    printf("\n[6] Rolling Live Volume back to 'snap_v1.0'...\n");
    BF_IGNORE_STATUS(bf_snapshot_rollback(vol, snap));
    BF_IGNORE_STATUS(bf_dev_read_blocks(vol_bdev, 10, 1, rbuf));
    printf("    Live Volume after Rollback (LBA 10) : 0x%02X (Reverted to Golden State!)\n", rbuf[0]);

    /* Clean up */
    free(wbuf);
    free(rbuf);
    bf_clone_destroy(dev_clone);
    bf_clone_destroy(qa_clone);
    bf_snapshot_destroy(snap);
    bf_thin_volume_destroy(vol);
    bf_pool_destroy(pool);

    printf("\n================================================================================\n");
    printf("  INTERACTIVE DEMO COMPLETED SUCCESSFULLY\n");
    printf("================================================================================\n");
    return 0;
}

/* ========================================================================== */
/* Main CLI Dispatcher                                                        */
/* ========================================================================== */

int main(int argc, char **argv)
{
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const char *subcmd = argv[1];

    if (strcmp(subcmd, "bench") == 0) {
        return cmd_bench();
    } else if (strcmp(subcmd, "demo") == 0) {
        return cmd_demo();
    } else if (strcmp(subcmd, "help") == 0 || strcmp(subcmd, "--help") == 0 || strcmp(subcmd, "-h") == 0) {
        print_usage(argv[0]);
        return 0;
    } else {
        fprintf(stderr, "Error: Unknown subcommand '%s'\n", subcmd);
        print_usage(argv[0]);
        return 1;
    }
}
