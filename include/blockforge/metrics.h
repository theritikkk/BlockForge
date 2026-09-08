/**
 * @file metrics.h
 * @brief Lock-free storage metrics registry and Prometheus OpenMetrics text exporter.
 */

#ifndef BLOCKFORGE_METRICS_H
#define BLOCKFORGE_METRICS_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/core.h"
#include "blockforge/histogram.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_metrics_registry bf_metrics_registry_t;

/**
 * @brief Creates a metrics registry with lock-free storage counters and latency histograms.
 * @param out_registry Output pointer receiving newly allocated registry handle.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_metrics_registry_create(bf_metrics_registry_t **out_registry);

/**
 * @brief Returns the singleton global metrics registry.
 */
bf_metrics_registry_t *bf_metrics_get_global(void);

/* ========================================================================== */
/* Metric Instrumentation Helpers                                             */
/* ========================================================================== */

void bf_metrics_inc_io_read(bf_metrics_registry_t *reg, uint64_t bytes, uint64_t lat_ns);
void bf_metrics_inc_io_write(bf_metrics_registry_t *reg, uint64_t bytes, uint64_t lat_ns);
void bf_metrics_inc_io_fsync(bf_metrics_registry_t *reg, uint64_t lat_ns);
void bf_metrics_inc_io_error(bf_metrics_registry_t *reg);

void bf_metrics_set_inflight(bf_metrics_registry_t *reg, int64_t val);
void bf_metrics_set_queue_depth(bf_metrics_registry_t *reg, int64_t val);

void bf_metrics_inc_cache_hit(bf_metrics_registry_t *reg);
void bf_metrics_inc_cache_miss(bf_metrics_registry_t *reg);
void bf_metrics_inc_cache_eviction(bf_metrics_registry_t *reg);
void bf_metrics_set_cache_dirty_pages(bf_metrics_registry_t *reg, int64_t val);

void bf_metrics_inc_wal_record(bf_metrics_registry_t *reg, uint64_t bytes);
void bf_metrics_inc_wal_checkpoint(bf_metrics_registry_t *reg);

void bf_metrics_inc_integrity_check(bf_metrics_registry_t *reg);
void bf_metrics_inc_integrity_bit_rot(bf_metrics_registry_t *reg);
void bf_metrics_inc_integrity_healed(bf_metrics_registry_t *reg);

/* ========================================================================== */
/* Query & Snapshot APIs                                                      */
/* ========================================================================== */

uint64_t bf_metrics_get_read_ops(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_write_ops(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_fsync_ops(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_read_bytes(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_write_bytes(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_io_errors(const bf_metrics_registry_t *reg);
int64_t  bf_metrics_get_inflight(const bf_metrics_registry_t *reg);
int64_t  bf_metrics_get_queue_depth(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_cache_hits(const bf_metrics_registry_t *reg);
uint64_t bf_metrics_get_cache_misses(const bf_metrics_registry_t *reg);

const bf_histogram_t *bf_metrics_get_read_hist(const bf_metrics_registry_t *reg);
const bf_histogram_t *bf_metrics_get_write_hist(const bf_metrics_registry_t *reg);

/**
 * @brief Exports all metrics formatted according to Prometheus / OpenMetrics text specification.
 *
 * @param reg Pointer to metrics registry.
 * @param buf Target string buffer.
 * @param buf_sz Size of target buffer in bytes.
 * @param out_written Output pointer receiving number of bytes written (excluding NUL).
 * @return BF_STATUS_OK on success, or BF_ERR_NO_MEM if buffer is too small.
 */
BF_WARN_UNUSED
bf_status_t bf_metrics_export_prometheus(const bf_metrics_registry_t *reg,
                                         char *buf,
                                         size_t buf_sz,
                                         size_t *out_written);

/**
 * @brief Destroys the metrics registry and internal histograms.
 * @param reg Pointer to metrics registry. Safe to pass NULL.
 */
void bf_metrics_registry_destroy(bf_metrics_registry_t *reg);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_METRICS_H */
