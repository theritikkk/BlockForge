/**
 * @file bench_integrity.c
 * @brief Benchmark evaluating CRC32C throughput, tag verification overhead, and self-healing latency.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/crc32.h"
#include "blockforge/heal.h"
#include "blockforge/integrity.h"
#include "blockforge/stats.h"
#include "blockforge/wal.h"

#define BENCH_DATA_IMG   "bench_intg_data.img"
#define BENCH_META_IMG   "bench_intg_meta.img"
#define BENCH_WAL_IMG    "bench_intg_wal.wal"
#define BENCH_CRC_BLOCKS 100000U
#define BENCH_IO_OPS     5000U

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void cleanup_files(void)
{
    (void)unlink(BENCH_DATA_IMG);
    (void)unlink(BENCH_META_IMG);
    (void)unlink(BENCH_WAL_IMG);
}

/* 1. Measure pure CPU CRC32C hashing bandwidth */
static void bench_crc32c_bandwidth(void)
{
    void *buf = NULL;
    if (posix_memalign(&buf, 4096, 4096) != 0) {
        return;
    }
    memset(buf, 0xA5, 4096);

    uint64_t start_ns = get_monotonic_ns();
    uint32_t sink = 0U;

    for (uint32_t i = 0; i < BENCH_CRC_BLOCKS; ++i) {
        sink ^= bf_crc32c(buf, 4096);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    double elapsed_sec = (double)elapsed_ns / 1000000000.0;
    uint64_t total_bytes = (uint64_t)BENCH_CRC_BLOCKS * 4096ULL;
    double mb_s = (double)total_bytes / (elapsed_sec * 1024.0 * 1024.0);
    double gb_s = mb_s / 1024.0;
    double ns_per_block = (double)elapsed_ns / (double)BENCH_CRC_BLOCKS;

    printf("\n");
    printf("================================================================================\n");
    printf(" Workload / Policy: IN-MEMORY CRC32C (Castagnoli) HASHING BANDWIDTH\n");
    printf("--------------------------------------------------------------------------------\n");
    printf(" Operations:     %u (4KB blocks) Throughput:       %.2f MB/s (%.2f GB/s)\n",
           BENCH_CRC_BLOCKS, mb_s, gb_s);
    printf(" Duration:       %.4f s          Latency/Block:    %.2f ns\n", elapsed_sec, ns_per_block);
    printf(" Checksum Sink:  0x%08X\n", sink);
    printf("================================================================================\n");

    free(buf);
}

/* 2. Measure block device I/O with tag generation and verification */
static void bench_integrity_io_overhead(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    BF_IGNORE_STATUS(bf_file_device_open(BENCH_DATA_IMG, (uint64_t)BENCH_IO_OPS * 4096ULL, 4096U, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    BF_IGNORE_STATUS(bf_integrity_device_create(raw_dev, BENCH_META_IMG, &intg_dev));

    void *buf = NULL;
    if (posix_memalign(&buf, 4096, 4096) != 0) {
        bf_dev_destroy(intg_dev);
        return;
    }
    memset(buf, 0x3C, 4096);

    /* Write benchmark with tag generation */
    bf_stats_collector_t *w_col = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_IO_OPS, &w_col));

    uint64_t start_ns = get_monotonic_ns();
    for (uint32_t i = 0; i < BENCH_IO_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_dev_write_blocks(intg_dev, (uint64_t)i, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;
        if (w_col != NULL) {
            bf_stats_collector_record(w_col, op_lat, 4096U);
        }
    }
    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t w_stats;
    bf_stats_collector_compute(w_col, elapsed_ns, &w_stats);
    bf_stats_print("INTEGRITY DEVICE: 5,000 Writes + CRC32C Tag Generation (4KB)", &w_stats);
    bf_stats_collector_destroy(w_col);

    /* Read benchmark with tag verification */
    bf_stats_collector_t *r_col = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_IO_OPS, &r_col));

    start_ns = get_monotonic_ns();
    for (uint32_t i = 0; i < BENCH_IO_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_dev_read_blocks(intg_dev, (uint64_t)i, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;
        if (r_col != NULL) {
            bf_stats_collector_record(r_col, op_lat, 4096U);
        }
    }
    elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t r_stats;
    bf_stats_collector_compute(r_col, elapsed_ns, &r_stats);
    bf_stats_print("INTEGRITY DEVICE: 5,000 Reads + CRC32C Tag Verification (4KB)", &r_stats);
    bf_stats_collector_destroy(r_col);

    bf_dev_destroy(intg_dev);
    free(buf);
    cleanup_files();
}

/* 3. Measure Self-Healing roundtrip latency */
static void bench_self_healing_speed(void)
{
    cleanup_files();

    /* 1. Log block in WAL */
    bf_wal_t *wal = NULL;
    BF_IGNORE_STATUS(bf_wal_open(BENCH_WAL_IMG, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    if (posix_memalign(&buf, 4096, 4096) != 0) {
        bf_wal_close(wal);
        return;
    }
    memset(buf, 0xEE, 4096);

    uint64_t tx = 0ULL;
    BF_IGNORE_STATUS(bf_wal_begin_tx(wal, &tx, NULL));
    BF_IGNORE_STATUS(bf_wal_log_write(wal, tx, 0ULL, 1U, buf, NULL));
    BF_IGNORE_STATUS(bf_wal_commit_tx(wal, tx, true, NULL));
    bf_wal_close(wal);

    /* 2. Write to integrity device */
    bf_block_device_t *raw_dev = NULL;
    BF_IGNORE_STATUS(bf_file_device_open(BENCH_DATA_IMG, 64ULL * 1024ULL, 4096U, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    BF_IGNORE_STATUS(bf_integrity_device_create(raw_dev, BENCH_META_IMG, &intg_dev));
    BF_IGNORE_STATUS(bf_dev_write_blocks(intg_dev, 0ULL, 1U, buf));

    /* 3. Corrupt block on disk */
    int fd = open(BENCH_DATA_IMG, O_RDWR);
    if (fd >= 0) {
        uint8_t bad = 0xAA;
        if (pwrite(fd, &bad, 1, 100) != 1) {
            fprintf(stderr, "WARNING: could not inject corruption; heal benchmark is not meaningful\n");
        }
        (void)close(fd);
    }

    /* 4. Setup healer */
    bf_wal_healer_t *healer = NULL;
    BF_IGNORE_STATUS(bf_wal_healer_create(BENCH_WAL_IMG, &healer));
    (void)bf_integrity_device_set_healer(intg_dev, bf_wal_heal_lookup, healer);

    /* 5. Measure repair */
    uint64_t start_ns = get_monotonic_ns();
    BF_IGNORE_STATUS(bf_dev_read_blocks(intg_dev, 0ULL, 1U, buf));
    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    printf("================================================================================\n");
    printf(" Workload / Policy: WAL-DRIVEN SELF-HEALING ROUNDTRIP REPAIR\n");
    printf("--------------------------------------------------------------------------------\n");
    printf(" Action: Detect Bit Rot -> Query WAL -> Repair Disk Block -> Update Tag\n");
    printf(" Total Self-Healing Latency: %.2f us\n", (double)elapsed_ns / 1000.0);
    printf("================================================================================\n\n");

    bf_wal_healer_destroy(healer);
    bf_dev_destroy(intg_dev);
    free(buf);
    cleanup_files();
}

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("         BLOCKFORGE DATA INTEGRITY & SELF-HEALING BENCHMARK LAB\n");
    printf("================================================================================\n");

    bench_crc32c_bandwidth();
    bench_integrity_io_overhead();
    bench_self_healing_speed();

    return 0;
}
