/**
 * @file stats.h
 * @brief Performance telemetry, latency percentiles, and throughput accounting.
 */

#ifndef BLOCKFORGE_STATS_H
#define BLOCKFORGE_STATS_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_latency_stats {
    uint64_t count;           /**< Total number of I/O operations recorded */
    uint64_t total_bytes;     /**< Total bytes transferred */
    uint64_t elapsed_ns;      /**< Total duration of measurement window */
    uint64_t min_ns;          /**< Minimum observed latency */
    uint64_t max_ns;          /**< Maximum observed latency */
    double   mean_ns;         /**< Arithmetic mean latency */
    uint64_t p50_ns;          /**< 50th percentile (median) */
    uint64_t p90_ns;          /**< 90th percentile */
    uint64_t p95_ns;          /**< 95th percentile */
    uint64_t p99_ns;          /**< 99th percentile */
    uint64_t p999_ns;         /**< 99.9th percentile */
    double   iops;            /**< Input/Output Operations Per Second */
    double   throughput_mb_s; /**< Throughput in Megabytes per second (base 10^6 or 2^20) */
} bf_latency_stats_t;

typedef struct bf_stats_collector bf_stats_collector_t;

/**
 * @brief Creates a stats collector with preallocated sample storage.
 * @param max_samples Maximum number of latency samples to store for percentile computation.
 * @param out_collector Output pointer receiving newly allocated collector.
 */
BF_WARN_UNUSED
bf_status_t bf_stats_collector_create(uint32_t max_samples, bf_stats_collector_t **out_collector);

/**
 * @brief Records a completed I/O request latency sample.
 */
void bf_stats_collector_record(bf_stats_collector_t *collector, uint64_t latency_ns, uint64_t bytes);

/**
 * @brief Calculates latency percentiles and throughput statistics.
 * @param collector Pointer to stats collector.
 * @param elapsed_ns Total elapsed real time in nanoseconds for IOPS calculation.
 * @param out_stats Output structure receiving computed metrics.
 */
void bf_stats_collector_compute(const bf_stats_collector_t *collector,
                                uint64_t elapsed_ns,
                                bf_latency_stats_t *out_stats);

/**
 * @brief Clears all samples in the collector.
 */
void bf_stats_collector_reset(bf_stats_collector_t *collector);

/**
 * @brief Destroys the collector and frees allocated sample memory.
 */
void bf_stats_collector_destroy(bf_stats_collector_t *collector);

/**
 * @brief Prints a formatted performance report to stdout.
 */
void bf_stats_print(const char *name, const bf_latency_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_STATS_H */
