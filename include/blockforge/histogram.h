/**
 * @file histogram.h
 * @brief Constant-time O(1) lock-free latency histogram for high-throughput storage telemetry.
 */

#ifndef BLOCKFORGE_HISTOGRAM_H
#define BLOCKFORGE_HISTOGRAM_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "blockforge/core.h"
#include "blockforge/stats.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BF_HISTOGRAM_NUM_BUCKETS 65U

/**
 * @brief Lock-free high-dynamic-range latency histogram.
 *
 * Implements 65 logarithmic buckets covering the span from 0 nanoseconds to
 * over 8.5 seconds with single-cycle O(1) bucket resolution via __builtin_clzll.
 * All bucket counts and aggregates use C11 atomics for contention-free concurrent updates.
 */
typedef struct bf_histogram {
    _Atomic uint64_t buckets[BF_HISTOGRAM_NUM_BUCKETS];
    _Atomic uint64_t count;
    _Atomic uint64_t sum_ns;
    _Atomic uint64_t min_ns;
    _Atomic uint64_t max_ns;
} bf_histogram_t;

/**
 * @brief Creates and initializes a lock-free latency histogram.
 * @param out_hist Output pointer receiving newly allocated histogram.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_histogram_create(bf_histogram_t **out_hist);

/**
 * @brief Records a latency observation into the histogram in constant O(1) time.
 *
 * Safe to invoke concurrently from multiple worker threads without locks.
 *
 * @param hist Pointer to histogram.
 * @param latency_ns Latency observation in nanoseconds.
 */
void bf_histogram_record(bf_histogram_t *hist, uint64_t latency_ns);

/**
 * @brief Estimates the value at a specified percentile (0.0 to 100.0).
 *
 * Uses linear interpolation across logarithmic bucket boundaries.
 *
 * @param hist Pointer to histogram.
 * @param percentile Percentile to query (e.g. 50.0 for p50, 99.0 for p99, 99.9 for p99.9).
 * @return Estimated latency in nanoseconds.
 */
uint64_t bf_histogram_percentile(const bf_histogram_t *hist, double percentile);

/**
 * @brief Computes a complete statistical snapshot (count, min, max, mean, p50, p90, p95, p99, p99.9).
 *
 * @param hist Pointer to histogram.
 * @param elapsed_ns Total elapsed observation time window for throughput calculation.
 * @param total_bytes Cumulative bytes transferred during the window.
 * @param out_stats Output structure receiving computed metrics.
 */
void bf_histogram_snapshot(const bf_histogram_t *hist,
                           uint64_t elapsed_ns,
                           uint64_t total_bytes,
                           bf_latency_stats_t *out_stats);

/**
 * @brief Computes cumulative counts for Prometheus histogram buckets.
 * @param hist Pointer to histogram.
 * @param threshold_ns Upper threshold in nanoseconds.
 * @return Count of observations <= threshold_ns.
 */
uint64_t bf_histogram_count_le(const bf_histogram_t *hist, uint64_t threshold_ns);

/**
 * @brief Clears all buckets and reset counters.
 */
void bf_histogram_reset(bf_histogram_t *hist);

/**
 * @brief Frees the histogram.
 * @param hist Pointer to histogram. Safe to pass NULL.
 */
void bf_histogram_destroy(bf_histogram_t *hist);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_HISTOGRAM_H */
