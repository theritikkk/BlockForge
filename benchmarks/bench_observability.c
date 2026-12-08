/**
 * @file bench_observability.c
 * @brief Benchmark evaluating Observability, Latency Histogram, and Prometheus Exporter performance.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "blockforge/histogram.h"
#include "blockforge/metrics.h"

#define BENCH_HIST_OPS     1000000U
#define BENCH_COUNTER_OPS  1000000U
#define BENCH_EXPORT_OPS   10000U

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void run_histogram_benchmark(void)
{
    bf_histogram_t *hist = NULL;
    BF_IGNORE_STATUS(bf_histogram_create(&hist));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0U; i < BENCH_HIST_OPS; i++) {
        uint64_t lat = (uint64_t)((i * 37U) % 100000U + 500U);
        bf_histogram_record(hist, lat);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    double ops_sec = ((double)BENCH_HIST_OPS * 1e9) / (double)elapsed_ns;
    double ns_per_op = (double)elapsed_ns / (double)BENCH_HIST_OPS;

    uint64_t p50 = bf_histogram_percentile(hist, 50.0);
    uint64_t p95 = bf_histogram_percentile(hist, 95.0);
    uint64_t p99 = bf_histogram_percentile(hist, 99.0);

    printf("| %-32s | %10u | %12.2f ns | %12.1f | %6" PRIu64 " us | %6" PRIu64 " us |\n",
           "O(1) Histogram Record",
           BENCH_HIST_OPS,
           ns_per_op,
           ops_sec,
           p50 / 1000U,
           p99 / 1000U);

    (void)p95;
    bf_histogram_destroy(hist);
}

static void run_metrics_counter_benchmark(void)
{
    bf_metrics_registry_t *reg = NULL;
    BF_IGNORE_STATUS(bf_metrics_registry_create(&reg));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0U; i < BENCH_COUNTER_OPS; i++) {
        bf_metrics_inc_io_read(reg, 4096ULL, 1500ULL);
        bf_metrics_inc_cache_hit(reg);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    uint32_t total_recorded_ops = BENCH_COUNTER_OPS * 2U;
    double ops_sec = ((double)total_recorded_ops * 1e9) / (double)elapsed_ns;
    double ns_per_op = (double)elapsed_ns / (double)total_recorded_ops;

    printf("| %-32s | %10u | %12.2f ns | %12.1f | %9s | %9s |\n",
           "Lock-Free Metric Increments",
           total_recorded_ops,
           ns_per_op,
           ops_sec,
           "—",
           "—");

    bf_metrics_registry_destroy(reg);
}

static void run_prometheus_export_benchmark(void)
{
    bf_metrics_registry_t *reg = NULL;
    BF_IGNORE_STATUS(bf_metrics_registry_create(&reg));

    /* Populate some representative metrics */
    for (uint32_t i = 0U; i < 1000U; i++) {
        bf_metrics_inc_io_read(reg, 4096ULL, 1200ULL + (uint64_t)i);
        bf_metrics_inc_io_write(reg, 4096ULL, 2400ULL + (uint64_t)i);
        bf_metrics_inc_cache_hit(reg);
        bf_metrics_inc_wal_record(reg, 512ULL);
    }

    char buf[16384];
    size_t written = 0U;

    uint64_t start_ns = get_monotonic_ns();
    uint64_t total_bytes = 0ULL;

    for (uint32_t i = 0U; i < BENCH_EXPORT_OPS; i++) {
        BF_IGNORE_STATUS(bf_metrics_export_prometheus(reg, buf, sizeof(buf), &written));
        total_bytes += written;
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    double secs = (double)elapsed_ns / 1e9;
    double mb_s = ((double)total_bytes / secs) / (1024.0 * 1024.0);
    double us_per_export = ((double)elapsed_ns / (double)BENCH_EXPORT_OPS) / 1000.0;

    printf("| %-32s | %10u | %12.2f us | %9.2f MB/s | %9s | %9s |\n",
           "Prometheus Text Export",
           BENCH_EXPORT_OPS,
           us_per_export,
           mb_s,
           "—",
           "—");

    bf_metrics_registry_destroy(reg);
}

int main(void)
{
    printf("\n===========================================================================================\n");
    printf("BlockForge Phase 11 Benchmark: Observability, Histogram & Prometheus Telemetry Lab\n");
    printf("===========================================================================================\n\n");

    printf("+----------------------------------+------------+---------------+--------------+-----------+-----------+\n");
    printf("| Workload / Benchmark             | Operations |   Latency/Op  |   Throughput |    p50    |    p99    |\n");
    printf("+----------------------------------+------------+---------------+--------------+-----------+-----------+\n");

    run_histogram_benchmark();
    run_metrics_counter_benchmark();
    run_prometheus_export_benchmark();

    printf("+----------------------------------+------------+---------------+--------------+-----------+-----------+\n\n");

    return 0;
}
