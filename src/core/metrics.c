/**
 * @file metrics.c
 * @brief Implementation of lock-free storage metrics registry and Prometheus exporter.
 */

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/metrics.h"

struct bf_metrics_registry {
    /* I/O Counters */
    _Atomic uint64_t io_read_ops;
    _Atomic uint64_t io_write_ops;
    _Atomic uint64_t io_fsync_ops;
    _Atomic uint64_t io_read_bytes;
    _Atomic uint64_t io_write_bytes;
    _Atomic uint64_t io_errors;

    /* I/O Gauges */
    _Atomic int64_t io_inflight;
    _Atomic int64_t io_queue_depth;

    /* Latency Histograms */
    bf_histogram_t *read_lat_hist;
    bf_histogram_t *write_lat_hist;

    /* Page Cache */
    _Atomic uint64_t cache_hits;
    _Atomic uint64_t cache_misses;
    _Atomic uint64_t cache_evictions;
    _Atomic int64_t cache_dirty_pages;

    /* WAL */
    _Atomic uint64_t wal_records;
    _Atomic uint64_t wal_bytes;
    _Atomic uint64_t wal_checkpoints;

    /* Integrity */
    _Atomic uint64_t integrity_checks;
    _Atomic uint64_t integrity_bit_rot;
    _Atomic uint64_t integrity_healed;
};

static bf_metrics_registry_t *s_global_registry = NULL;
static pthread_once_t s_global_init_once = PTHREAD_ONCE_INIT;

static void init_global_metrics(void)
{
    /* On failure the registry stays NULL, which bf_metrics_get_global() reports */
    BF_IGNORE_STATUS(bf_metrics_registry_create(&s_global_registry));
}

bf_metrics_registry_t *bf_metrics_get_global(void)
{
    (void)pthread_once(&s_global_init_once, init_global_metrics);
    return s_global_registry;
}

bf_status_t bf_metrics_registry_create(bf_metrics_registry_t **out_registry)
{
    if (out_registry == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_metrics_registry_t *reg = (bf_metrics_registry_t *)calloc(1U, sizeof(bf_metrics_registry_t));
    if (reg == NULL) {
        return BF_ERR_NO_MEM;
    }

    atomic_init(&reg->io_read_ops, 0ULL);
    atomic_init(&reg->io_write_ops, 0ULL);
    atomic_init(&reg->io_fsync_ops, 0ULL);
    atomic_init(&reg->io_read_bytes, 0ULL);
    atomic_init(&reg->io_write_bytes, 0ULL);
    atomic_init(&reg->io_errors, 0ULL);

    atomic_init(&reg->io_inflight, 0);
    atomic_init(&reg->io_queue_depth, 0);

    atomic_init(&reg->cache_hits, 0ULL);
    atomic_init(&reg->cache_misses, 0ULL);
    atomic_init(&reg->cache_evictions, 0ULL);
    atomic_init(&reg->cache_dirty_pages, 0);

    atomic_init(&reg->wal_records, 0ULL);
    atomic_init(&reg->wal_bytes, 0ULL);
    atomic_init(&reg->wal_checkpoints, 0ULL);

    atomic_init(&reg->integrity_checks, 0ULL);
    atomic_init(&reg->integrity_bit_rot, 0ULL);
    atomic_init(&reg->integrity_healed, 0ULL);

    bf_status_t status = bf_histogram_create(&reg->read_lat_hist);
    if (status != BF_STATUS_OK) {
        free(reg);
        return status;
    }

    status = bf_histogram_create(&reg->write_lat_hist);
    if (status != BF_STATUS_OK) {
        bf_histogram_destroy(reg->read_lat_hist);
        free(reg);
        return status;
    }

    *out_registry = reg;
    return BF_STATUS_OK;
}

void bf_metrics_inc_io_read(bf_metrics_registry_t *reg, uint64_t bytes, uint64_t lat_ns)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->io_read_ops, 1ULL, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&reg->io_read_bytes, bytes, memory_order_relaxed);
    bf_histogram_record(reg->read_lat_hist, lat_ns);
}

void bf_metrics_inc_io_write(bf_metrics_registry_t *reg, uint64_t bytes, uint64_t lat_ns)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->io_write_ops, 1ULL, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&reg->io_write_bytes, bytes, memory_order_relaxed);
    bf_histogram_record(reg->write_lat_hist, lat_ns);
}

void bf_metrics_inc_io_fsync(bf_metrics_registry_t *reg, uint64_t lat_ns)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->io_fsync_ops, 1ULL, memory_order_relaxed);
    bf_histogram_record(reg->write_lat_hist, lat_ns);
}

void bf_metrics_inc_io_error(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->io_errors, 1ULL, memory_order_relaxed);
}

void bf_metrics_set_inflight(bf_metrics_registry_t *reg, int64_t val)
{
    if (reg == NULL) {
        return;
    }
    atomic_store_explicit(&reg->io_inflight, val, memory_order_relaxed);
}

void bf_metrics_set_queue_depth(bf_metrics_registry_t *reg, int64_t val)
{
    if (reg == NULL) {
        return;
    }
    atomic_store_explicit(&reg->io_queue_depth, val, memory_order_relaxed);
}

void bf_metrics_inc_cache_hit(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->cache_hits, 1ULL, memory_order_relaxed);
}

void bf_metrics_inc_cache_miss(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->cache_misses, 1ULL, memory_order_relaxed);
}

void bf_metrics_inc_cache_eviction(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->cache_evictions, 1ULL, memory_order_relaxed);
}

void bf_metrics_set_cache_dirty_pages(bf_metrics_registry_t *reg, int64_t val)
{
    if (reg == NULL) {
        return;
    }
    atomic_store_explicit(&reg->cache_dirty_pages, val, memory_order_relaxed);
}

void bf_metrics_inc_wal_record(bf_metrics_registry_t *reg, uint64_t bytes)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->wal_records, 1ULL, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&reg->wal_bytes, bytes, memory_order_relaxed);
}

void bf_metrics_inc_wal_checkpoint(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->wal_checkpoints, 1ULL, memory_order_relaxed);
}

void bf_metrics_inc_integrity_check(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->integrity_checks, 1ULL, memory_order_relaxed);
}

void bf_metrics_inc_integrity_bit_rot(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->integrity_bit_rot, 1ULL, memory_order_relaxed);
}

void bf_metrics_inc_integrity_healed(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    (void)atomic_fetch_add_explicit(&reg->integrity_healed, 1ULL, memory_order_relaxed);
}

uint64_t bf_metrics_get_read_ops(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_read_ops, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_write_ops(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_write_ops, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_fsync_ops(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_fsync_ops, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_read_bytes(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_read_bytes, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_write_bytes(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_write_bytes, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_io_errors(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_errors, memory_order_relaxed) : 0ULL;
}

int64_t bf_metrics_get_inflight(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_inflight, memory_order_relaxed) : 0;
}

int64_t bf_metrics_get_queue_depth(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->io_queue_depth, memory_order_relaxed) : 0;
}

uint64_t bf_metrics_get_cache_hits(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->cache_hits, memory_order_relaxed) : 0ULL;
}

uint64_t bf_metrics_get_cache_misses(const bf_metrics_registry_t *reg)
{
    return reg ? atomic_load_explicit(&reg->cache_misses, memory_order_relaxed) : 0ULL;
}

const bf_histogram_t *bf_metrics_get_read_hist(const bf_metrics_registry_t *reg)
{
    return reg ? reg->read_lat_hist : NULL;
}

const bf_histogram_t *bf_metrics_get_write_hist(const bf_metrics_registry_t *reg)
{
    return reg ? reg->write_lat_hist : NULL;
}

static const double s_prom_buckets_sec[] = {0.000001, 0.000005, 0.000010, 0.000025, 0.000050,
                                            0.000100, 0.000250, 0.000500, 0.001000, 0.002500,
                                            0.005000, 0.010000, 0.025000, 0.050000, 0.100000,
                                            0.250000, 0.500000, 1.000000, 5.000000};

static int append_histogram_prom(char *buf, size_t buf_sz, size_t *offset, const char *name,
                                 const char *op_label, const bf_histogram_t *hist)
{
    size_t off = *offset;
    size_t num_buckets = sizeof(s_prom_buckets_sec) / sizeof(s_prom_buckets_sec[0]);

    for (size_t i = 0U; i < num_buckets; i++) {
        double b_sec = s_prom_buckets_sec[i];
        uint64_t thresh_ns = (uint64_t)(b_sec * 1000000000.0);
        uint64_t count_le = bf_histogram_count_le(hist, thresh_ns);

        int written = snprintf(buf + off, (buf_sz > off) ? (buf_sz - off) : 0U,
                               "%s_bucket{op=\"%s\",le=\"%.6f\"} %" PRIu64 "\n", name, op_label,
                               b_sec, count_le);
        if (written < 0 || (size_t)written >= (buf_sz - off)) {
            return -1;
        }
        off += (size_t)written;
    }

    uint64_t total_count = atomic_load_explicit(&hist->count, memory_order_relaxed);
    uint64_t total_sum_ns = atomic_load_explicit(&hist->sum_ns, memory_order_relaxed);
    double sum_sec = (double)total_sum_ns / 1000000000.0;

    int written =
        snprintf(buf + off, (buf_sz > off) ? (buf_sz - off) : 0U,
                 "%s_bucket{op=\"%s\",le=\"+Inf\"} %" PRIu64 "\n"
                 "%s_sum{op=\"%s\"} %.6f\n"
                 "%s_count{op=\"%s\"} %" PRIu64 "\n",
                 name, op_label, total_count, name, op_label, sum_sec, name, op_label, total_count);
    if (written < 0 || (size_t)written >= (buf_sz - off)) {
        return -1;
    }
    off += (size_t)written;

    *offset = off;
    return 0;
}

bf_status_t bf_metrics_export_prometheus(const bf_metrics_registry_t *reg, char *buf, size_t buf_sz,
                                         size_t *out_written)
{
    if (reg == NULL || buf == NULL || buf_sz == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    size_t off = 0U;

#define EMIT_LINE(...)                                                                   \
    do {                                                                                 \
        int _w = snprintf(buf + off, (buf_sz > off) ? (buf_sz - off) : 0U, __VA_ARGS__); \
        if (_w < 0 || (size_t)_w >= (buf_sz - off)) {                                    \
            return BF_ERR_NO_MEM;                                                        \
        }                                                                                \
        off += (size_t)_w;                                                               \
    } while (0)

    /* I/O Ops Total */
    EMIT_LINE("# HELP bf_io_ops_total Total number of completed block I/O operations.\n");
    EMIT_LINE("# TYPE bf_io_ops_total counter\n");
    EMIT_LINE("bf_io_ops_total{op=\"read\"} %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_read_ops, memory_order_relaxed));
    EMIT_LINE("bf_io_ops_total{op=\"write\"} %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_write_ops, memory_order_relaxed));
    EMIT_LINE("bf_io_ops_total{op=\"fsync\"} %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_fsync_ops, memory_order_relaxed));

    /* I/O Bytes Total */
    EMIT_LINE("# HELP bf_io_bytes_total Total bytes transferred by I/O operations.\n");
    EMIT_LINE("# TYPE bf_io_bytes_total counter\n");
    EMIT_LINE("bf_io_bytes_total{op=\"read\"} %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_read_bytes, memory_order_relaxed));
    EMIT_LINE("bf_io_bytes_total{op=\"write\"} %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_write_bytes, memory_order_relaxed));

    /* I/O Errors */
    EMIT_LINE("# HELP bf_io_errors_total Total number of I/O failures encountered.\n");
    EMIT_LINE("# TYPE bf_io_errors_total counter\n");
    EMIT_LINE("bf_io_errors_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->io_errors, memory_order_relaxed));

    /* I/O Inflight & Queue Depth */
    EMIT_LINE("# HELP bf_io_inflight_current Current number of in-flight I/O operations.\n");
    EMIT_LINE("# TYPE bf_io_inflight_current gauge\n");
    EMIT_LINE("bf_io_inflight_current %" PRId64 "\n",
              atomic_load_explicit(&reg->io_inflight, memory_order_relaxed));

    EMIT_LINE("# HELP bf_io_queue_depth Current submission queue depth.\n");
    EMIT_LINE("# TYPE bf_io_queue_depth gauge\n");
    EMIT_LINE("bf_io_queue_depth %" PRId64 "\n",
              atomic_load_explicit(&reg->io_queue_depth, memory_order_relaxed));

    /* Page Cache */
    EMIT_LINE("# HELP bf_cache_hits_total Total page cache hit count.\n");
    EMIT_LINE("# TYPE bf_cache_hits_total counter\n");
    EMIT_LINE("bf_cache_hits_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->cache_hits, memory_order_relaxed));

    EMIT_LINE("# HELP bf_cache_misses_total Total page cache miss count.\n");
    EMIT_LINE("# TYPE bf_cache_misses_total counter\n");
    EMIT_LINE("bf_cache_misses_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->cache_misses, memory_order_relaxed));

    EMIT_LINE("# HELP bf_cache_evictions_total Total pages evicted from page cache.\n");
    EMIT_LINE("# TYPE bf_cache_evictions_total counter\n");
    EMIT_LINE("bf_cache_evictions_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->cache_evictions, memory_order_relaxed));

    EMIT_LINE("# HELP bf_cache_dirty_pages Current number of unwritten dirty pages.\n");
    EMIT_LINE("# TYPE bf_cache_dirty_pages gauge\n");
    EMIT_LINE("bf_cache_dirty_pages %" PRId64 "\n",
              atomic_load_explicit(&reg->cache_dirty_pages, memory_order_relaxed));

    /* WAL */
    EMIT_LINE("# HELP bf_wal_records_total Total records written to Write-Ahead Log.\n");
    EMIT_LINE("# TYPE bf_wal_records_total counter\n");
    EMIT_LINE("bf_wal_records_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->wal_records, memory_order_relaxed));

    EMIT_LINE("# HELP bf_wal_bytes_total Total bytes logged in WAL.\n");
    EMIT_LINE("# TYPE bf_wal_bytes_total counter\n");
    EMIT_LINE("bf_wal_bytes_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->wal_bytes, memory_order_relaxed));

    EMIT_LINE("# HELP bf_wal_checkpoints_total Total WAL checkpoints completed.\n");
    EMIT_LINE("# TYPE bf_wal_checkpoints_total counter\n");
    EMIT_LINE("bf_wal_checkpoints_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->wal_checkpoints, memory_order_relaxed));

    /* Integrity */
    EMIT_LINE("# HELP bf_integrity_checks_total Total data integrity checksum validations.\n");
    EMIT_LINE("# TYPE bf_integrity_checks_total counter\n");
    EMIT_LINE("bf_integrity_checks_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->integrity_checks, memory_order_relaxed));

    EMIT_LINE("# HELP bf_integrity_bit_rot_total Total bit-rot corruptions detected.\n");
    EMIT_LINE("# TYPE bf_integrity_bit_rot_total counter\n");
    EMIT_LINE("bf_integrity_bit_rot_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->integrity_bit_rot, memory_order_relaxed));

    EMIT_LINE("# HELP bf_integrity_healed_total Total corrupted blocks repaired via WAL.\n");
    EMIT_LINE("# TYPE bf_integrity_healed_total counter\n");
    EMIT_LINE("bf_integrity_healed_total %" PRIu64 "\n",
              atomic_load_explicit(&reg->integrity_healed, memory_order_relaxed));

    /* Latency Histograms */
    EMIT_LINE("# HELP bf_io_latency_seconds Block I/O request latency in seconds.\n");
    EMIT_LINE("# TYPE bf_io_latency_seconds histogram\n");

    if (append_histogram_prom(buf, buf_sz, &off, "bf_io_latency_seconds", "read",
                              reg->read_lat_hist) != 0) {
        return BF_ERR_NO_MEM;
    }
    if (append_histogram_prom(buf, buf_sz, &off, "bf_io_latency_seconds", "write",
                              reg->write_lat_hist) != 0) {
        return BF_ERR_NO_MEM;
    }

#undef EMIT_LINE

    if (out_written != NULL) {
        *out_written = off;
    }
    return BF_STATUS_OK;
}

void bf_metrics_registry_destroy(bf_metrics_registry_t *reg)
{
    if (reg == NULL) {
        return;
    }
    bf_histogram_destroy(reg->read_lat_hist);
    bf_histogram_destroy(reg->write_lat_hist);
    free(reg);
}
