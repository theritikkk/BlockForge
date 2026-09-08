/**
 * @file histogram.c
 * @brief Implementation of lock-free O(1) latency histogram.
 */

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/histogram.h"

static inline uint32_t histogram_bucket_index(uint64_t val_ns)
{
    if (val_ns == 0ULL) {
        return 0U;
    }
    uint32_t clz = (uint32_t)__builtin_clzll(val_ns);
    uint32_t idx = 64U - clz;
    return (idx < BF_HISTOGRAM_NUM_BUCKETS) ? idx : (BF_HISTOGRAM_NUM_BUCKETS - 1U);
}

static inline void get_bucket_bounds(uint32_t idx, uint64_t *out_lower, uint64_t *out_upper)
{
    if (idx == 0U) {
        *out_lower = 0ULL;
        *out_upper = 0ULL;
        return;
    }
    if (idx >= 64U) {
        *out_lower = (1ULL << 63);
        *out_upper = UINT64_MAX;
        return;
    }
    *out_lower = (1ULL << (idx - 1U));
    *out_upper = (1ULL << idx) - 1ULL;
}

bf_status_t bf_histogram_create(bf_histogram_t **out_hist)
{
    if (out_hist == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_histogram_t *hist = (bf_histogram_t *)calloc(1U, sizeof(bf_histogram_t));
    if (hist == NULL) {
        return BF_ERR_NO_MEM;
    }

    for (uint32_t i = 0U; i < BF_HISTOGRAM_NUM_BUCKETS; i++) {
        atomic_init(&hist->buckets[i], 0ULL);
    }
    atomic_init(&hist->count, 0ULL);
    atomic_init(&hist->sum_ns, 0ULL);
    atomic_init(&hist->min_ns, UINT64_MAX);
    atomic_init(&hist->max_ns, 0ULL);

    *out_hist = hist;
    return BF_STATUS_OK;
}

void bf_histogram_record(bf_histogram_t *hist, uint64_t latency_ns)
{
    if (hist == NULL) {
        return;
    }

    uint32_t idx = histogram_bucket_index(latency_ns);
    (void)atomic_fetch_add_explicit(&hist->buckets[idx], 1ULL, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&hist->count, 1ULL, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&hist->sum_ns, latency_ns, memory_order_relaxed);

    /* Atomic update of min_ns */
    uint64_t cur_min = atomic_load_explicit(&hist->min_ns, memory_order_relaxed);
    while (latency_ns < cur_min &&
           !atomic_compare_exchange_weak_explicit(&hist->min_ns, &cur_min, latency_ns,
                                                 memory_order_relaxed, memory_order_relaxed)) {
    }

    /* Atomic update of max_ns */
    uint64_t cur_max = atomic_load_explicit(&hist->max_ns, memory_order_relaxed);
    while (latency_ns > cur_max &&
           !atomic_compare_exchange_weak_explicit(&hist->max_ns, &cur_max, latency_ns,
                                                 memory_order_relaxed, memory_order_relaxed)) {
    }
}

uint64_t bf_histogram_percentile(const bf_histogram_t *hist, double percentile)
{
    if (hist == NULL) {
        return 0ULL;
    }

    uint64_t total_count = atomic_load_explicit(&hist->count, memory_order_relaxed);
    if (total_count == 0ULL) {
        return 0ULL;
    }

    uint64_t min_ns = atomic_load_explicit(&hist->min_ns, memory_order_relaxed);
    uint64_t max_ns = atomic_load_explicit(&hist->max_ns, memory_order_relaxed);

    if (percentile <= 0.0) {
        return min_ns;
    }
    if (percentile >= 100.0) {
        return max_ns;
    }

    double target_rank = (percentile / 100.0) * (double)total_count;
    double cumsum = 0.0;

    for (uint32_t i = 0U; i < BF_HISTOGRAM_NUM_BUCKETS; i++) {
        uint64_t b_count = atomic_load_explicit(&hist->buckets[i], memory_order_relaxed);
        if (b_count == 0ULL) {
            continue;
        }

        double next_cumsum = cumsum + (double)b_count;
        if (target_rank <= next_cumsum) {
            uint64_t lower = 0ULL;
            uint64_t upper = 0ULL;
            get_bucket_bounds(i, &lower, &upper);

            if (lower == upper || b_count == 1ULL) {
                return (lower < min_ns) ? min_ns : ((lower > max_ns) ? max_ns : lower);
            }

            double fraction = (target_rank - cumsum) / (double)b_count;
            if (fraction < 0.0) {
                fraction = 0.0;
            } else if (fraction > 1.0) {
                fraction = 1.0;
            }

            double val = (double)lower + fraction * (double)(upper - lower);
            uint64_t res = (uint64_t)val;
            if (res < min_ns) {
                res = min_ns;
            }
            if (res > max_ns) {
                res = max_ns;
            }
            return res;
        }
        cumsum = next_cumsum;
    }

    return max_ns;
}

uint64_t bf_histogram_count_le(const bf_histogram_t *hist, uint64_t threshold_ns)
{
    if (hist == NULL) {
        return 0ULL;
    }

    uint64_t total_count = atomic_load_explicit(&hist->count, memory_order_relaxed);
    if (total_count == 0ULL) {
        return 0ULL;
    }

    uint64_t max_val = atomic_load_explicit(&hist->max_ns, memory_order_relaxed);
    if (threshold_ns >= max_val) {
        return total_count;
    }

    uint64_t min_val = atomic_load_explicit(&hist->min_ns, memory_order_relaxed);
    if (threshold_ns < min_val) {
        return 0ULL;
    }

    uint32_t target_idx = histogram_bucket_index(threshold_ns);
    uint64_t total = 0ULL;

    for (uint32_t i = 0U; i < target_idx; i++) {
        total += atomic_load_explicit(&hist->buckets[i], memory_order_relaxed);
    }

    uint64_t target_bucket_count = atomic_load_explicit(&hist->buckets[target_idx], memory_order_relaxed);
    if (target_bucket_count > 0ULL) {
        uint64_t lower = 0ULL;
        uint64_t upper = 0ULL;
        get_bucket_bounds(target_idx, &lower, &upper);

        if (threshold_ns >= upper) {
            total += target_bucket_count;
        } else if (threshold_ns > lower) {
            double span = (double)(upper - lower + 1ULL);
            double progress = (double)(threshold_ns - lower + 1ULL);
            double fraction = progress / span;
            total += (uint64_t)(fraction * (double)target_bucket_count);
        } else {
            /* threshold_ns == lower */
            total += 1ULL;
        }
    }

    if (total > total_count) {
        total = total_count;
    }

    return total;
}

void bf_histogram_snapshot(const bf_histogram_t *hist,
                           uint64_t elapsed_ns,
                           uint64_t total_bytes,
                           bf_latency_stats_t *out_stats)
{
    if (hist == NULL || out_stats == NULL) {
        return;
    }

    memset(out_stats, 0, sizeof(*out_stats));

    uint64_t cnt = atomic_load_explicit(&hist->count, memory_order_relaxed);
    out_stats->count = cnt;
    out_stats->total_bytes = total_bytes;
    out_stats->elapsed_ns = elapsed_ns;

    if (cnt == 0ULL) {
        out_stats->min_ns = 0ULL;
        out_stats->max_ns = 0ULL;
        out_stats->mean_ns = 0.0;
        return;
    }

    out_stats->min_ns = atomic_load_explicit(&hist->min_ns, memory_order_relaxed);
    out_stats->max_ns = atomic_load_explicit(&hist->max_ns, memory_order_relaxed);

    uint64_t sum = atomic_load_explicit(&hist->sum_ns, memory_order_relaxed);
    out_stats->mean_ns = (double)sum / (double)cnt;

    out_stats->p50_ns = bf_histogram_percentile(hist, 50.0);
    out_stats->p90_ns = bf_histogram_percentile(hist, 90.0);
    out_stats->p95_ns = bf_histogram_percentile(hist, 95.0);
    out_stats->p99_ns = bf_histogram_percentile(hist, 99.0);
    out_stats->p999_ns = bf_histogram_percentile(hist, 99.9);

    if (elapsed_ns > 0ULL) {
        double secs = (double)elapsed_ns / 1000000000.0;
        out_stats->iops = (double)cnt / secs;
        out_stats->throughput_mb_s = ((double)total_bytes / secs) / (1024.0 * 1024.0);
    }
}

void bf_histogram_reset(bf_histogram_t *hist)
{
    if (hist == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < BF_HISTOGRAM_NUM_BUCKETS; i++) {
        atomic_store_explicit(&hist->buckets[i], 0ULL, memory_order_relaxed);
    }
    atomic_store_explicit(&hist->count, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&hist->sum_ns, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&hist->min_ns, UINT64_MAX, memory_order_relaxed);
    atomic_store_explicit(&hist->max_ns, 0ULL, memory_order_relaxed);
}

void bf_histogram_destroy(bf_histogram_t *hist)
{
    free(hist);
}
