/**
 * @file bench_crash.c
 * @brief Performance benchmark evaluating Fault Device overhead, fsck throughput, and Recovery Time Objective (RTO).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/consistency.h"
#include "blockforge/fault_device.h"
#include "blockforge/stats.h"
#include "blockforge/wal.h"

#define BENCH_DEV_FILE "bench_crash_dev.img"
#define BENCH_WAL_FILE "bench_crash_log.wal"
#define BENCH_OPS      10000U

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
    (void)unlink(BENCH_DEV_FILE);
    (void)unlink(BENCH_WAL_FILE);
}

static void bench_fault_proxy_overhead(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    BF_IGNORE_STATUS(bf_file_device_open(BENCH_DEV_FILE, (uint64_t)BENCH_OPS * 4096ULL, 4096U, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    void *buf = NULL;
    if (posix_memalign(&buf, 4096, 4096) != 0) {
        bf_dev_destroy(raw_dev);
        return;
    }
    memset(buf, 0x12, 4096);

    /* 1. Measure raw device baseline */
    bf_stats_collector_t *collector_raw = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_OPS, &collector_raw));

    uint64_t start_ns = get_monotonic_ns();
    for (uint32_t i = 0; i < BENCH_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_dev_write_blocks(raw_dev, (uint64_t)i, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;
        if (collector_raw != NULL) {
            bf_stats_collector_record(collector_raw, op_lat, 4096U);
        }
    }
    uint64_t elapsed_raw = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats_raw;
    bf_stats_collector_compute(collector_raw, elapsed_raw, &stats_raw);
    bf_stats_print("BASELINE RAW DEVICE: 10,000 Sequential Writes (4KB)", &stats_raw);
    bf_stats_collector_destroy(collector_raw);

    /* 2. Measure fault device proxy overhead (BF_FAULT_NONE) */
    bf_block_device_t *fault_dev = NULL;
    BF_IGNORE_STATUS(bf_fault_device_create(raw_dev, &fault_dev));

    bf_stats_collector_t *collector_fault = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_OPS, &collector_fault));

    start_ns = get_monotonic_ns();
    for (uint32_t i = 0; i < BENCH_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_dev_write_blocks(fault_dev, (uint64_t)i, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;
        if (collector_fault != NULL) {
            bf_stats_collector_record(collector_fault, op_lat, 4096U);
        }
    }
    uint64_t elapsed_fault = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats_fault;
    bf_stats_collector_compute(collector_fault, elapsed_fault, &stats_fault);
    bf_stats_print("FAULT PROXY DEVICE: 10,000 Sequential Writes (4KB, Pass-Through)", &stats_fault);
    bf_stats_collector_destroy(collector_fault);

    bf_dev_destroy(fault_dev);
    free(buf);
    cleanup_files();
}

static void bench_fsck_throughput(void)
{
    cleanup_files();

    /* Prepare a WAL with 10,000 transactions (20,000+ log records) */
    const uint32_t tx_count = 10000U;
    bf_wal_t *wal = NULL;
    BF_IGNORE_STATUS(bf_wal_open(BENCH_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    if (posix_memalign(&buf, 4096, 4096) != 0) {
        bf_wal_close(wal);
        return;
    }
    memset(buf, 0x55, 4096);

    for (uint32_t i = 0; i < tx_count; ++i) {
        uint64_t tx = 0ULL;
        BF_IGNORE_STATUS(bf_wal_begin_tx(wal, &tx, NULL));
        BF_IGNORE_STATUS(bf_wal_log_write(wal, tx, (uint64_t)(i % 1024U), 1U, buf, NULL));
        BF_IGNORE_STATUS(bf_wal_commit_tx(wal, tx, false, NULL));
    }
    bf_wal_close(wal);

    /* Measure bf_fsck_wal */
    uint64_t start_ns = get_monotonic_ns();
    bf_fsck_wal_report_t wal_rep;
    BF_IGNORE_STATUS(bf_fsck_wal(BENCH_WAL_FILE, &wal_rep));
    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    stats.count = wal_rep.records_total;
    stats.elapsed_ns = elapsed_ns;
    double elapsed_sec = (double)elapsed_ns / 1000000000.0;
    stats.iops = (double)wal_rep.records_total / elapsed_sec;
    stats.total_bytes = (uint64_t)wal_rep.records_total * 4096ULL;
    stats.throughput_mb_s = (double)stats.total_bytes / (elapsed_sec * 1024.0 * 1024.0);
    stats.mean_ns = (double)elapsed_ns / (double)wal_rep.records_total;
    stats.p50_ns = (uint64_t)stats.mean_ns;
    stats.p95_ns = (uint64_t)stats.mean_ns;
    stats.p99_ns = (uint64_t)stats.mean_ns;
    stats.p999_ns = (uint64_t)stats.mean_ns;

    bf_stats_print("FSCK JOURNAL AUDIT: 30,000 Records CRC & Monotonicity Verification", &stats);

    free(buf);
    cleanup_files();
}

static void bench_rto_scaling(void)
{
    const uint32_t sizes[] = {1000U, 5000U, 15000U};
    const uint32_t num_sizes = sizeof(sizes) / sizeof(sizes[0]);

    for (uint32_t s = 0; s < num_sizes; ++s) {
        cleanup_files();

        uint32_t count = sizes[s];
        bf_wal_t *wal = NULL;
        BF_IGNORE_STATUS(bf_wal_open(BENCH_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

        void *buf = NULL;
        if (posix_memalign(&buf, 4096, 4096) != 0) {
            bf_wal_close(wal);
            return;
        }
        memset(buf, 0x77, 4096);

        for (uint32_t i = 0; i < count; ++i) {
            uint64_t tx = 0ULL;
            BF_IGNORE_STATUS(bf_wal_begin_tx(wal, &tx, NULL));
            BF_IGNORE_STATUS(bf_wal_log_write(wal, tx, (uint64_t)(i % 512U), 1U, buf, NULL));
            BF_IGNORE_STATUS(bf_wal_commit_tx(wal, tx, false, NULL));
        }
        bf_wal_close(wal);

        bf_block_device_t *dev = NULL;
        BF_IGNORE_STATUS(bf_file_device_open(BENCH_DEV_FILE, 512ULL * 4096ULL, 4096U, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

        uint64_t start_ns = get_monotonic_ns();
        bf_wal_recovery_stats_t rstats;
        BF_IGNORE_STATUS(bf_wal_recover(BENCH_WAL_FILE, dev, &rstats));
        uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

        bf_latency_stats_t stats;
        memset(&stats, 0, sizeof(stats));
        stats.count = rstats.records_scanned;
        stats.elapsed_ns = elapsed_ns;
        double elapsed_sec = (double)elapsed_ns / 1000000000.0;
        stats.iops = (double)rstats.records_scanned / elapsed_sec;
        stats.total_bytes = rstats.blocks_redone * 4096ULL;
        stats.throughput_mb_s = (double)stats.total_bytes / (elapsed_sec * 1024.0 * 1024.0);
        stats.mean_ns = (double)elapsed_ns / (double)rstats.records_scanned;
        stats.p50_ns = (uint64_t)stats.mean_ns;
        stats.p95_ns = (uint64_t)stats.mean_ns;
        stats.p99_ns = (uint64_t)stats.mean_ns;
        stats.p999_ns = (uint64_t)stats.mean_ns;

        char title[128];
        snprintf(title, sizeof(title), "RTO RECOVERY SCALING: %u Transactions Replayed & Redone", count);
        bf_stats_print(title, &stats);

        bf_dev_destroy(dev);
        free(buf);
        cleanup_files();
    }
}

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("         BLOCKFORGE CRASH CONSISTENCY & FAULT INJECTION BENCHMARK LAB\n");
    printf("================================================================================\n");

    bench_fault_proxy_overhead();
    bench_fsck_throughput();
    bench_rto_scaling();

    printf("\n");
    return 0;
}
