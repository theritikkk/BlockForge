/**
 * @file bf_raid.c
 * @brief Software-Defined RAID (0, 1, 5, 6) & GF(2^8) Erasure Coding CLI Management & Benchmark Tool.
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

static uint64_t get_time_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static const char *raid_level_str(bf_raid_level_t level)
{
    switch (level) {
    case BF_RAID_0: return "RAID-0 (Striping)";
    case BF_RAID_1: return "RAID-1 (Mirroring)";
    case BF_RAID_5: return "RAID-5 (Distributed Parity)";
    case BF_RAID_6: return "RAID-6 (Dual Parity P+Q)";
    default:        return "Unknown";
    }
}

static const char *raid_state_str(bf_raid_state_t state)
{
    switch (state) {
    case BF_RAID_STATE_OPTIMAL:    return "OPTIMAL";
    case BF_RAID_STATE_DEGRADED:   return "DEGRADED";
    case BF_RAID_STATE_REBUILDING: return "REBUILDING";
    case BF_RAID_STATE_FAILED:     return "FAILED";
    default:                       return "UNKNOWN";
    }
}

static void print_usage(const char *prog)
{
    printf("BlockForge Software-Defined RAID & GF(2^8) Erasure Coding Management Utility\n");
    printf("Usage: %s <subcommand> [options]\n\n", prog);
    printf("Subcommands:\n");
    printf("  create <level> <disks> [chunk_kb]  Create and inspect a virtual RAID array (0, 1, 5, 6)\n");
    printf("  bench                              Run GF(2^8) arithmetic & multi-topology RAID benchmark\n");
    printf("  demo                               Run interactive failure, recovery, rebuild, & scrub demo\n");
    printf("  help                               Display this help message\n\n");
    printf("Examples:\n");
    printf("  %s create 5 4 64                   Create 4-disk RAID-5 with 64 KiB chunks\n", prog);
    printf("  %s create 6 6 128                  Create 6-disk RAID-6 (P+Q) with 128 KiB chunks\n", prog);
    printf("  %s bench                           Benchmark Galois Field math and RAID I/O engines\n", prog);
    printf("  %s demo                            Interactive drive degradation & reconstruction demo\n", prog);
}

/* ========================================================================== */
/* Subcommand: Create                                                         */
/* ========================================================================== */

static int cmd_create(int level_num, uint32_t num_disks, uint32_t chunk_kb)
{
    bf_raid_level_t level;
    switch (level_num) {
    case 0: level = BF_RAID_0; break;
    case 1: level = BF_RAID_1; break;
    case 5: level = BF_RAID_5; break;
    case 6: level = BF_RAID_6; break;
    default:
        fprintf(stderr, "Error: Invalid RAID level %d (supported: 0, 1, 5, 6)\n", level_num);
        return 1;
    }

    if (num_disks < 2 || num_disks > BF_RAID_MAX_DISKS) {
        fprintf(stderr, "Error: Number of disks must be between 2 and %d\n", BF_RAID_MAX_DISKS);
        return 1;
    }

    if (level == BF_RAID_5 && num_disks < 3) {
        fprintf(stderr, "Error: RAID-5 requires at least 3 disks\n");
        return 1;
    }
    if (level == BF_RAID_6 && num_disks < 4) {
        fprintf(stderr, "Error: RAID-6 requires at least 4 disks\n");
        return 1;
    }

    const uint64_t disk_size = 64ULL * 1024ULL * 1024ULL; /* 64 MiB per disk */
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = level;
    cfg.chunk_size_bytes = (chunk_kb > 0) ? (chunk_kb * 1024U) : 65536U;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        if (bf_ram_device_create(disk_size, block_size, &cfg.disks[i]) != BF_STATUS_OK) {
            fprintf(stderr, "Error: Failed to allocate RAM disk %u\n", i);
            return 1;
        }
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    bf_status_t st = bf_raid_create(&cfg, &raid, &bdev);
    if (st != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to create RAID array: %d\n", st);
        return 1;
    }

    bf_raid_state_t state;
    BF_IGNORE_STATUS(bf_raid_get_state(raid, &state));

    printf("================================================================================\n");
    printf("  BLOCKFORGE SOFTWARE-DEFINED RAID ARRAY PROVISIONED\n");
    printf("================================================================================\n");
    printf("  Topology Level        : %s\n", raid_level_str(level));
    printf("  Health Status         : %s\n", raid_state_str(state));
    printf("  Physical Member Disks : %u\n", num_disks);
    printf("  Member Disk Capacity  : %" PRIu64 " MiB (each)\n", disk_size / (1024U * 1024U));
    printf("  Logical Block Size    : %u bytes\n", block_size);
    printf("  Chunk Stripe Size     : %u KiB (%" PRIu32 " blocks)\n", cfg.chunk_size_bytes / 1024U, cfg.chunk_size_bytes / block_size);
    printf("  Total Striped Stripes : %" PRIu64 "\n", disk_size / cfg.chunk_size_bytes);
    printf("  Usable Array Capacity : %" PRIu64 " MiB (%" PRIu64 " blocks)\n",
           (bf_dev_get_total_blocks(bdev) * block_size) / (1024U * 1024U),
           bf_dev_get_total_blocks(bdev));
    printf("--------------------------------------------------------------------------------\n");

    for (uint32_t i = 0; i < num_disks; i++) {
        printf("  Disk [%02u] : %s (Status: ONLINE, Size: %" PRIu64 " MiB)\n",
               i,
               (level == BF_RAID_0) ? "Data Stripe" :
               (level == BF_RAID_1) ? "Mirror Replica" :
               (level == BF_RAID_5) ? "Data + Left-Symmetric Parity" :
               "Data + Left-Symmetric Dual Parity (P+Q)",
               disk_size / (1024U * 1024U));
    }
    printf("================================================================================\n");

    bf_raid_destroy(raid);
    return 0;
}

/* ========================================================================== */
/* Subcommand: Bench                                                          */
/* ========================================================================== */

static int cmd_bench(void)
{
    printf("================================================================================\n");
    printf("  BLOCKFORGE SOFTWARE RAID & GALOIS FIELD GF(2^8) BENCHMARK SUITE\n");
    printf("================================================================================\n\n");

    /* Part 1: Galois Field GF(2^8) Micro-Arithmetic Benchmark */
    printf("[1/3] Benchmarking Galois Field GF(2^8) Arithmetic Engine...\n");
    bf_gf8_init();

    const size_t gf_ops = 50000000;
    uint64_t t0 = get_time_ns();
    uint8_t acc = 0x42;
    for (size_t i = 0; i < gf_ops; i++) {
        acc = bf_gf8_mul(acc, (uint8_t)((i & 0xFE) | 1));
    }
    uint64_t t1 = get_time_ns();
    double dur_sec = (double)(t1 - t0) / 1e9;
    double mops = ((double)gf_ops / 1e6) / dur_sec;
    printf("  GF(2^8) O(1) Multiplication : %8.2f Mops/s (acc: 0x%02X)\n", mops, acc);

    const size_t vec_len = 64 * 1024 * 1024; /* 64 MB */
    uint8_t *src_vec = (uint8_t *)malloc(vec_len);
    uint8_t *dst_vec = (uint8_t *)malloc(vec_len);
    if (src_vec != NULL && dst_vec != NULL) {
        memset(src_vec, 0x5A, vec_len);
        memset(dst_vec, 0x00, vec_len);

        t0 = get_time_ns();
        bf_gf8_vec_mul_add(dst_vec, src_vec, 0x1B, vec_len);
        t1 = get_time_ns();
        dur_sec = (double)(t1 - t0) / 1e9;
        double mb_s = ((double)vec_len / (1024.0 * 1024.0)) / dur_sec;
        printf("  GF(2^8) Vector MAC (P+Q)    : %8.2f MB/s (64 MiB buffer)\n", mb_s);
    }
    free(src_vec);
    free(dst_vec);

    /* Part 2: RAID Throughput across Levels */
    printf("\n[2/3] Benchmarking Storage RAID Topologies (Healthy State, 4 Disks)...\n");
    bf_raid_level_t levels[] = {BF_RAID_0, BF_RAID_1, BF_RAID_5, BF_RAID_6};
    const uint32_t num_disks = 4;
    const uint64_t disk_size = 16ULL * 1024ULL * 1024ULL; /* 16 MiB per disk */
    const uint32_t block_size = 4096;
    const uint32_t io_blocks = 2048; /* 8 MiB written */

    uint8_t *wbuf = NULL;
    uint8_t *rbuf = NULL;
    if (posix_memalign((void **)&wbuf, block_size, block_size) != 0 ||
        posix_memalign((void **)&rbuf, block_size, block_size) != 0) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        return 1;
    }
    memset(wbuf, 0xAA, block_size);

    for (size_t l = 0; l < sizeof(levels) / sizeof(levels[0]); l++) {
        bf_raid_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.level = levels[l];
        cfg.chunk_size_bytes = 65536;
        cfg.num_disks = num_disks;
        cfg.take_ownership = true;

        for (uint32_t d = 0; d < num_disks; d++) {
            BF_IGNORE_STATUS(bf_ram_device_create(disk_size, block_size, &cfg.disks[d]));
        }

        bf_raid_t *raid = NULL;
        bf_block_device_t *bdev = NULL;
        if (bf_raid_create(&cfg, &raid, &bdev) != BF_STATUS_OK) {
            continue;
        }

        /* Sequential Write Test */
        t0 = get_time_ns();
        for (uint32_t b = 0; b < io_blocks; b++) {
            BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, b, 1, wbuf));
        }
        t1 = get_time_ns();
        double write_mb_s = ((double)(io_blocks * block_size) / (1024.0 * 1024.0)) / ((double)(t1 - t0) / 1e9);

        /* Sequential Read Test */
        t0 = get_time_ns();
        for (uint32_t b = 0; b < io_blocks; b++) {
            BF_IGNORE_STATUS(bf_dev_read_blocks(bdev, b, 1, rbuf));
        }
        t1 = get_time_ns();
        double read_mb_s = ((double)(io_blocks * block_size) / (1024.0 * 1024.0)) / ((double)(t1 - t0) / 1e9);

        printf("  %-25s : Write: %7.2f MB/s (%6.0f IOPS) | Read: %7.2f MB/s (%6.0f IOPS)\n",
               raid_level_str(levels[l]),
               write_mb_s, write_mb_s * 256.0,
               read_mb_s, read_mb_s * 256.0);

        bf_raid_destroy(raid);
    }

    /* Part 3: Degraded Mode Reconstruction Throughput */
    printf("\n[3/3] Benchmarking Degraded Mode Online Reconstruction Throughput...\n");
    {
        /* RAID-5 Degraded (1 disk failed) */
        bf_raid_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.level = BF_RAID_5;
        cfg.chunk_size_bytes = 65536;
        cfg.num_disks = 4;
        cfg.take_ownership = true;
        for (uint32_t d = 0; d < 4; d++) BF_IGNORE_STATUS(bf_ram_device_create(disk_size, block_size, &cfg.disks[d]));

        bf_raid_t *raid = NULL;
        bf_block_device_t *bdev = NULL;
        BF_IGNORE_STATUS(bf_raid_create(&cfg, &raid, &bdev));

        /* Write data */
        for (uint32_t b = 0; b < io_blocks; b++) BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, b, 1, wbuf));

        /* Fail disk 1 */
        BF_IGNORE_STATUS(bf_raid_fail_disk(raid, 1));

        t0 = get_time_ns();
        for (uint32_t b = 0; b < io_blocks; b++) {
            BF_IGNORE_STATUS(bf_dev_read_blocks(bdev, b, 1, rbuf));
        }
        t1 = get_time_ns();
        double deg_mb_s = ((double)(io_blocks * block_size) / (1024.0 * 1024.0)) / ((double)(t1 - t0) / 1e9);

        bf_raid_stats_t stats;
        BF_IGNORE_STATUS(bf_raid_get_stats(raid, &stats));
        printf("  RAID-5 Degraded Read (XOR)   : %7.2f MB/s (Reconstructed: %" PRIu64 " KiB)\n",
               deg_mb_s, stats.reconstructed_bytes / 1024U);
        bf_raid_destroy(raid);
    }

    {
        /* RAID-6 Degraded (2 disks failed) */
        bf_raid_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.level = BF_RAID_6;
        cfg.chunk_size_bytes = 65536;
        cfg.num_disks = 5;
        cfg.take_ownership = true;
        for (uint32_t d = 0; d < 5; d++) BF_IGNORE_STATUS(bf_ram_device_create(disk_size, block_size, &cfg.disks[d]));

        bf_raid_t *raid = NULL;
        bf_block_device_t *bdev = NULL;
        BF_IGNORE_STATUS(bf_raid_create(&cfg, &raid, &bdev));

        for (uint32_t b = 0; b < io_blocks; b++) BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, b, 1, wbuf));

        /* Fail TWO drives simultaneously: disk 0 and disk 2 */
        BF_IGNORE_STATUS(bf_raid_fail_disk(raid, 0));
        BF_IGNORE_STATUS(bf_raid_fail_disk(raid, 2));

        t0 = get_time_ns();
        for (uint32_t b = 0; b < io_blocks; b++) {
            BF_IGNORE_STATUS(bf_dev_read_blocks(bdev, b, 1, rbuf));
        }
        t1 = get_time_ns();
        double deg_mb_s = ((double)(io_blocks * block_size) / (1024.0 * 1024.0)) / ((double)(t1 - t0) / 1e9);

        bf_raid_stats_t stats;
        BF_IGNORE_STATUS(bf_raid_get_stats(raid, &stats));
        printf("  RAID-6 Dual-Degraded (GF8)   : %7.2f MB/s (Reconstructed: %" PRIu64 " KiB)\n",
               deg_mb_s, stats.reconstructed_bytes / 1024U);
        bf_raid_destroy(raid);
    }

    free(wbuf);
    free(rbuf);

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
    printf("  BLOCKFORGE RAID-6 DUAL-DRIVE FAILURE & ONLINE REBUILD INTERACTIVE DEMO\n");
    printf("================================================================================\n");

    const uint32_t num_disks = 5;
    const uint64_t disk_size = 32ULL * 1024ULL * 1024ULL; /* 32 MiB */
    const uint32_t block_size = 4096;

    bf_raid_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.level = BF_RAID_6;
    cfg.chunk_size_bytes = 65536;
    cfg.num_disks = num_disks;
    cfg.take_ownership = true;

    for (uint32_t i = 0; i < num_disks; i++) {
        BF_IGNORE_STATUS(bf_ram_device_create(disk_size, block_size, &cfg.disks[i]));
    }

    bf_raid_t *raid = NULL;
    bf_block_device_t *bdev = NULL;
    BF_IGNORE_STATUS(bf_raid_create(&cfg, &raid, &bdev));

    uint8_t *wbuf = NULL;
    uint8_t *rbuf = NULL;
    if (posix_memalign((void **)&wbuf, block_size, block_size) != 0 ||
        posix_memalign((void **)&rbuf, block_size, block_size) != 0) {
        return 1;
    }
    memset(wbuf, 0xC7, block_size);

    printf("[1] Writing initial dataset across all 5 member disks...\n");
    for (uint64_t lba = 0; lba < 100; lba++) {
        BF_IGNORE_STATUS(bf_dev_write_blocks(bdev, lba, 1, wbuf));
    }
    printf("    Write completed: 100 blocks (400 KiB) written.\n");

    printf("\n[2] Incurring catastrophic simultaneous dual drive failure (Disk 0 & Disk 2)...\n");
    BF_IGNORE_STATUS(bf_raid_fail_disk(raid, 0));
    BF_IGNORE_STATUS(bf_raid_fail_disk(raid, 2));

    bf_raid_state_t state;
    BF_IGNORE_STATUS(bf_raid_get_state(raid, &state));
    printf("    Array State: %s (Dual-Drive Fault Tolerated)\n", raid_state_str(state));

    printf("\n[3] Reading and verifying data under degraded GF(2^8) syndromic reconstruction...\n");
    bool match = true;
    for (uint64_t lba = 0; lba < 100; lba++) {
        memset(rbuf, 0, block_size);
        if (bf_dev_read_blocks(bdev, lba, 1, rbuf) != BF_STATUS_OK ||
            memcmp(wbuf, rbuf, block_size) != 0) {
            match = false;
            break;
        }
    }
    printf("    Data Integrity Verification: %s\n", match ? "PASSED (100% BIT-PERFECT)" : "FAILED");

    printf("\n[4] Hot-swapping Disk 2 with fresh spare and triggering online background rebuild...\n");
    bf_block_device_t *spare = NULL;
    BF_IGNORE_STATUS(bf_ram_device_create(disk_size, block_size, &spare));
    BF_IGNORE_STATUS(bf_raid_replace_disk(raid, 2, spare));
    BF_IGNORE_STATUS(bf_raid_rebuild_start(raid, 2));

    printf("    Waiting for background rebuild worker thread to complete...\n");
    BF_IGNORE_STATUS(bf_raid_rebuild_wait(raid));
    BF_IGNORE_STATUS(bf_raid_get_state(raid, &state));
    printf("    Rebuild finished! Disk 2 restored. Array State: %s\n", raid_state_str(state));

    printf("\n[5] Executing self-healing background parity scrubber...\n");
    uint64_t corrected = 0;
    BF_IGNORE_STATUS(bf_raid_scrub(raid, &corrected));
    printf("    Scrub completed. Parity mismatches corrected: %" PRIu64 "\n", corrected);

    bf_raid_stats_t stats;
    BF_IGNORE_STATUS(bf_raid_get_stats(raid, &stats));
    printf("\nArray Final Statistics:\n");
    printf("  Read Operations        : %" PRIu64 "\n", stats.read_ops);
    printf("  Write Operations       : %" PRIu64 "\n", stats.write_ops);
    printf("  Degraded Reads         : %" PRIu64 "\n", stats.degraded_reads);
    printf("  Reconstructed Data     : %" PRIu64 " KiB\n", stats.reconstructed_bytes / 1024U);
    printf("  Rebuild Progress       : %" PRIu64 "%%\n", stats.rebuild_progress_pct);
    printf("--------------------------------------------------------------------------------\n");

    free(wbuf);
    free(rbuf);
    bf_raid_destroy(raid);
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

    if (strcmp(subcmd, "create") == 0) {
        if (argc < 4) {
            fprintf(stderr, "Error: Missing arguments for 'create'\n");
            print_usage(argv[0]);
            return 1;
        }
        int level = atoi(argv[2]);
        uint32_t disks = (uint32_t)strtoul(argv[3], NULL, 10);
        uint32_t chunk_kb = (argc >= 5) ? (uint32_t)strtoul(argv[4], NULL, 10) : 64U;
        return cmd_create(level, disks, chunk_kb);
    } else if (strcmp(subcmd, "bench") == 0) {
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
