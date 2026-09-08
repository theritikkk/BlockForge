/**
 * @file stats.c
 * @brief Performance statistics collector and percentile calculation.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/stats.h"

struct bf_stats_collector {
    uint64_t *samples;
    uint32_t  max_samples;
    uint32_t  sample_count;
    uint64_t  total_bytes;
    uint64_t  total_latency_ns;
    uint64_t  min_latency_ns;
    uint64_t  max_latency_ns;
};

static int compare_u64(const void *a, const void *b)
{
    uint64_t val_a = *(const uint64_t *)a;
    uint64_t val_b = *(const uint64_t *)b;
    if (val_a < val_b) {
        return -1;
    }
    if (val_a > val_b) {
        return 1;
    }
    return 0;
}

bf_status_t bf_stats_collector_create(uint32_t max_samples, bf_stats_collector_t **out_collector)
{
    if (out_collector == NULL || max_samples == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    *out_collector = NULL;

    bf_stats_collector_t *coll = (bf_stats_collector_t *)calloc(1U, sizeof(bf_stats_collector_t));
    if (coll == NULL) {
        return BF_ERR_NO_MEM;
    }

    coll->samples = (uint64_t *)calloc(max_samples, sizeof(uint64_t));
    if (coll->samples == NULL) {
        free(coll);
        return BF_ERR_NO_MEM;
    }

    coll->max_samples      = max_samples;
    coll->sample_count     = 0U;
    coll->total_bytes      = 0ULL;
    coll->total_latency_ns = 0ULL;
    coll->min_latency_ns   = UINT64_MAX;
    coll->max_latency_ns   = 0ULL;

    *out_collector = coll;
    return BF_STATUS_OK;
}

void bf_stats_collector_record(bf_stats_collector_t *collector, uint64_t latency_ns, uint64_t bytes)
{
    if (collector == NULL) {
        return;
    }

    if (collector->sample_count < collector->max_samples) {
        collector->samples[collector->sample_count++] = latency_ns;
    }

    collector->total_bytes += bytes;
    collector->total_latency_ns += latency_ns;

    if (latency_ns < collector->min_latency_ns) {
        collector->min_latency_ns = latency_ns;
    }
    if (latency_ns > collector->max_latency_ns) {
        collector->max_latency_ns = latency_ns;
    }
}

void bf_stats_collector_compute(const bf_stats_collector_t *collector,
                                uint64_t elapsed_ns,
                                bf_latency_stats_t *out_stats)
{
    if (collector == NULL || out_stats == NULL) {
        return;
    }

    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->count       = collector->sample_count;
    out_stats->total_bytes = collector->total_bytes;
    out_stats->elapsed_ns  = elapsed_ns;

    if (collector->sample_count == 0U) {
        return;
    }

    out_stats->min_ns  = collector->min_latency_ns;
    out_stats->max_ns  = collector->max_latency_ns;
    out_stats->mean_ns = (double)collector->total_latency_ns / (double)collector->sample_count;

    if (elapsed_ns > 0ULL) {
        double elapsed_sec = (double)elapsed_ns / 1000000000.0;
        out_stats->iops = (double)collector->sample_count / elapsed_sec;
        out_stats->throughput_mb_s = ((double)collector->total_bytes / (1024.0 * 1024.0)) / elapsed_sec;
    }

    /* Sort copy of samples to determine percentiles without mutating source */
    uint64_t *sorted = (uint64_t *)malloc(collector->sample_count * sizeof(uint64_t));
    if (sorted == NULL) {
        return;
    }

    memcpy(sorted, collector->samples, collector->sample_count * sizeof(uint64_t));
    qsort(sorted, collector->sample_count, sizeof(uint64_t), compare_u64);

    uint32_t n = collector->sample_count;
    out_stats->p50_ns  = sorted[(uint64_t)n * 50ULL / 100ULL];
    out_stats->p90_ns  = sorted[(uint64_t)n * 90ULL / 100ULL];
    out_stats->p95_ns  = sorted[(uint64_t)n * 95ULL / 100ULL];
    out_stats->p99_ns  = sorted[(uint64_t)n * 99ULL / 100ULL];
    out_stats->p999_ns = sorted[(uint64_t)n * 999ULL / 1000ULL];

    free(sorted);
}

void bf_stats_collector_reset(bf_stats_collector_t *collector)
{
    if (collector == NULL) {
        return;
    }

    collector->sample_count     = 0U;
    collector->total_bytes      = 0ULL;
    collector->total_latency_ns = 0ULL;
    collector->min_latency_ns   = UINT64_MAX;
    collector->max_latency_ns   = 0ULL;
}

void bf_stats_collector_destroy(bf_stats_collector_t *collector)
{
    if (collector == NULL) {
        return;
    }

    if (collector->samples != NULL) {
        free(collector->samples);
        collector->samples = NULL;
    }

    free(collector);
}

void bf_stats_print(const char *name, const bf_latency_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }

    printf("================================================================================\n");
    printf(" Workload / Policy: %s\n", (name != NULL) ? name : "Unknown");
    printf("--------------------------------------------------------------------------------\n");
    printf(" Operations:     %-12lu   Throughput:     %8.2f MB/s\n", (unsigned long)stats->count, stats->throughput_mb_s);
    printf(" Duration:       %-12.3f s IOPS:           %8.2f\n", (double)stats->elapsed_ns / 1e9, stats->iops);
    printf("--------------------------------------------------------------------------------\n");
    printf(" Latency (us):   Min:      %8.2f us  Mean:     %8.2f us\n", (double)stats->min_ns / 1e3, stats->mean_ns / 1e3);
    printf("                 p50:      %8.2f us  p90:      %8.2f us\n", (double)stats->p50_ns / 1e3, (double)stats->p90_ns / 1e3);
    printf("                 p95:      %8.2f us  p99:      %8.2f us\n", (double)stats->p95_ns / 1e3, (double)stats->p99_ns / 1e3);
    printf("                 p99.9:    %8.2f us  Max:      %8.2f us\n", (double)stats->p999_ns / 1e3, (double)stats->max_ns / 1e3);
    printf("================================================================================\n\n");
}
