/**
 * @file bench_perf_lab.c
 * @brief Performance Lab: Multi-dimensional storage benchmark & regression suite.
 *
 * Sweeps:
 *   - Block Sizes: 4 KB, 16 KB, 64 KB, 256 KB, 1 MB
 *   - Queue Depths: 1, 4, 16, 64, 128
 *   - Access Patterns: Seq Read, Seq Write, Rand Read, Rand Write, Mixed 70/30 OLTP
 *   - Storage Engines: Direct Sync, Userspace Page Cache, Asynchronous ThreadPool
 *
 * Features:
 *   - Hardware PMU / OS resource profiling integration (bf_perf_profiler_t)
 *   - High-resolution O(1) latency histogram percentile tracking (p50, p90, p95, p99, p99.9)
 *   - Machine-readable JSON output (--json <filepath>) for regression testing
 *   - Rapid execution mode (--quick) for CI pipelines
 */

#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/async_io.h"
#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/histogram.h"
#include "blockforge/page_cache.h"
#include "blockforge/perf_profiler.h"
#include "bench_common.h"

#define PERF_LAB_FILE_PATH     "perf_lab_backing.img"
#define PERF_LAB_FILE_SIZE     (64ULL * 1024ULL * 1024ULL) /* 64 MiB backing store */
#define MAX_BLOCK_SIZE         (1024U * 1024U)             /* 1 MiB max block size */
#define DEFAULT_OPS_PER_RUN    1000U
#define QUICK_OPS_PER_RUN      200U
#define MAX_RESULTS            256U

typedef enum {
    PATTERN_SEQ_READ,
    PATTERN_SEQ_WRITE,
    PATTERN_RAND_READ,
    PATTERN_RAND_WRITE,
    PATTERN_MIXED_70_30
} access_pattern_t;

typedef struct {
    char             name[96];
    char             engine[32];
    char             pattern[32];
    uint32_t         block_size;
    uint32_t         queue_depth;
    uint32_t         total_ops;
    double           elapsed_ms;
    double           iops;
    double           throughput_mb_s;
    double           lat_min_us;
    double           lat_mean_us;
    double           lat_p50_us;
    double           lat_p90_us;
    double           lat_p95_us;
    double           lat_p99_us;
    double           lat_p999_us;
    double           lat_max_us;
    double           cpu_pct;
    uint64_t         vol_cs;
    uint64_t         invol_cs;
    uint64_t         minor_faults;
    uint64_t         rss_kb;
    bool             has_hw_counters;
    double           ipc;
    double           cache_miss_pct;
    double           branch_miss_pct;
} perf_lab_result_t;

static perf_lab_result_t g_results[MAX_RESULTS];
static uint32_t g_result_count = 0U;

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static const char *pattern_name(access_pattern_t pat)
{
    switch (pat) {
        case PATTERN_SEQ_READ:   return "SeqRead";
        case PATTERN_SEQ_WRITE:  return "SeqWrite";
        case PATTERN_RAND_READ:  return "RandRead";
        case PATTERN_RAND_WRITE: return "RandWrite";
        case PATTERN_MIXED_70_30:return "Mixed70/30";
        default:                 return "Unknown";
    }
}

/* The I/O mode actually in effect for the backing file, shown in the report */
static const char *g_io_mode = "unknown";

static int create_backing_file(void)
{
    if (bench_prepare_file(PERF_LAB_FILE_PATH, PERF_LAB_FILE_SIZE, 0xAB) != 0) {
        return -1;
    }
    return bench_open_uncached(PERF_LAB_FILE_PATH, &g_io_mode);
}

static void record_result(const char *name,
                          const char *engine,
                          access_pattern_t pat,
                          uint32_t block_size,
                          uint32_t queue_depth,
                          uint32_t ops,
                          uint64_t elapsed_ns,
                          const bf_histogram_t *hist,
                          const bf_perf_report_t *prof_rep)
{
    if (g_result_count >= MAX_RESULTS) {
        return;
    }

    perf_lab_result_t *res = &g_results[g_result_count++];
    memset(res, 0, sizeof(perf_lab_result_t));

    (void)snprintf(res->name, sizeof(res->name), "%s", name);
    (void)snprintf(res->engine, sizeof(res->engine), "%s", engine);
    (void)snprintf(res->pattern, sizeof(res->pattern), "%s", pattern_name(pat));
    res->block_size = block_size;
    res->queue_depth = queue_depth;
    res->total_ops = ops;

    double elapsed_s = (double)elapsed_ns / 1e9;
    res->elapsed_ms = (double)elapsed_ns / 1e6;
    res->iops = (elapsed_s > 0.0) ? ((double)ops / elapsed_s) : 0.0;

    double total_bytes = (double)ops * (double)block_size;
    res->throughput_mb_s = (elapsed_s > 0.0) ? (total_bytes / (1024.0 * 1024.0 * elapsed_s)) : 0.0;

    res->lat_p50_us  = (double)bf_histogram_percentile(hist, 50.0) / 1000.0;
    res->lat_p90_us  = (double)bf_histogram_percentile(hist, 90.0) / 1000.0;
    res->lat_p95_us  = (double)bf_histogram_percentile(hist, 95.0) / 1000.0;
    res->lat_p99_us  = (double)bf_histogram_percentile(hist, 99.0) / 1000.0;
    res->lat_p999_us = (double)bf_histogram_percentile(hist, 99.9) / 1000.0;

    bf_latency_stats_t hstats;
    bf_histogram_snapshot(hist, elapsed_ns, (uint64_t)total_bytes, &hstats);
    res->lat_min_us  = (double)hstats.min_ns / 1000.0;
    res->lat_mean_us = (double)hstats.mean_ns / 1000.0;
    res->lat_max_us  = (double)hstats.max_ns / 1000.0;

    if (prof_rep != NULL) {
        res->cpu_pct      = prof_rep->cpu_utilization_pct;
        res->vol_cs       = prof_rep->voluntary_context_switches;
        res->invol_cs     = prof_rep->involuntary_context_switches;
        res->minor_faults = prof_rep->minor_page_faults;
        res->rss_kb       = prof_rep->max_rss_kb;
        res->has_hw_counters = prof_rep->has_hardware_counters;
        if (prof_rep->has_hardware_counters) {
            res->ipc             = prof_rep->ipc;
            res->cache_miss_pct  = prof_rep->cache_miss_pct;
            res->branch_miss_pct = prof_rep->branch_miss_pct;
        }
    }
}

/* ========================================================================== */
/* Benchmark: Synchronous Direct I/O Engine                                   */
/* ========================================================================== */

static void run_sync_direct_benchmark(int fd,
                                      uint32_t block_size,
                                      access_pattern_t pat,
                                      uint32_t num_ops,
                                      void *io_buf)
{
    bf_histogram_t *hist = NULL;
    BF_IGNORE_STATUS(bf_histogram_create(&hist));

    bf_perf_profiler_t *prof = NULL;
    BF_IGNORE_STATUS(bf_perf_profiler_create(&prof));

    uint64_t max_blocks = PERF_LAB_FILE_SIZE / (uint64_t)block_size;
    srand(101U);

    uint32_t io_errors = 0U;

    bf_perf_profiler_start(prof);
    uint64_t bench_start = get_monotonic_ns();

    for (uint32_t i = 0U; i < num_ops; i++) {
        uint64_t blk_idx = 0ULL;
        if (pat == PATTERN_SEQ_READ || pat == PATTERN_SEQ_WRITE) {
            blk_idx = (uint64_t)i % max_blocks;
        } else {
            blk_idx = (uint64_t)(rand() % (int)max_blocks);
        }
        off_t offset = (off_t)(blk_idx * (uint64_t)block_size);

        bool is_write = false;
        if (pat == PATTERN_SEQ_WRITE || pat == PATTERN_RAND_WRITE) {
            is_write = true;
        } else if (pat == PATTERN_MIXED_70_30) {
            is_write = ((rand() % 100) >= 70); /* 70% read, 30% write */
        }

        uint64_t op_start = get_monotonic_ns();
        ssize_t done = is_write ? pwrite(fd, io_buf, block_size, offset)
                                : pread(fd, io_buf, block_size, offset);
        if (done != (ssize_t)block_size) {
            io_errors++;
        }
        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_histogram_record(hist, op_lat);
    }

    uint64_t total_elapsed_ns = get_monotonic_ns() - bench_start;
    bf_perf_profiler_stop(prof);

    bf_perf_report_t prof_rep;
    bf_perf_profiler_get_report(prof, &prof_rep);

    char name[96];
    (void)snprintf(name, sizeof(name), "SyncDirect_%uB_%s_QD1", block_size, pattern_name(pat));
    if (io_errors > 0U) {
        fprintf(stderr, "WARNING: %s: %u of %u I/Os failed; result is not valid\n", name, io_errors, num_ops);
    }
    record_result(name, "SyncDirect", pat, block_size, 1U, num_ops,
                  total_elapsed_ns, hist, &prof_rep);

    bf_perf_profiler_destroy(prof);
    bf_histogram_destroy(hist);
}

/* ========================================================================== */
/* Benchmark: Userspace Page Cache Engine                                     */
/* ========================================================================== */

static void run_page_cache_benchmark(const char *backing_path,
                                     access_pattern_t pat,
                                     uint32_t num_ops,
                                     void *io_buf)
{
    bf_block_device_t *dev = NULL;
    /* Cache misses must reach the device, so the backing file is opened uncached too */
    bf_status_t st = bf_file_device_open(backing_path, PERF_LAB_FILE_SIZE, 4096U, BF_DEV_F_DIRECT, &dev);
    if (st != BF_STATUS_OK) {
        st = bf_file_device_open(backing_path, PERF_LAB_FILE_SIZE, 4096U, 0, &dev);
    }
    if (st != BF_STATUS_OK) {
        return;
    }

    bf_page_cache_t *cache = NULL;
    uint32_t capacity_pages = 2048U; /* 8 MiB cached memory */
    if (bf_page_cache_create(dev, capacity_pages, BF_CACHE_POLICY_LRU, &cache) != BF_STATUS_OK) {
        (void)bf_dev_close(dev);
        bf_dev_destroy(dev);
        return;
    }

    bf_histogram_t *hist = NULL;
    BF_IGNORE_STATUS(bf_histogram_create(&hist));

    bf_perf_profiler_t *prof = NULL;
    BF_IGNORE_STATUS(bf_perf_profiler_create(&prof));

    uint64_t max_blocks = bf_dev_get_total_blocks(dev);
    srand(202U);

    bf_perf_profiler_start(prof);
    uint64_t bench_start = get_monotonic_ns();

    for (uint32_t i = 0U; i < num_ops; i++) {
        uint64_t lba = 0ULL;
        if (pat == PATTERN_SEQ_READ || pat == PATTERN_SEQ_WRITE) {
            lba = (uint64_t)i % max_blocks;
        } else {
            /* Hotspot 80/20 distribution */
            if ((rand() % 100) < 80) {
                lba = (uint64_t)(rand() % 1024);
            } else {
                lba = (uint64_t)(rand() % (int)max_blocks);
            }
        }

        bool is_write = false;
        if (pat == PATTERN_SEQ_WRITE || pat == PATTERN_RAND_WRITE) {
            is_write = true;
        } else if (pat == PATTERN_MIXED_70_30) {
            is_write = ((rand() % 100) >= 70);
        }

        uint64_t op_start = get_monotonic_ns();
        if (is_write) {
            BF_IGNORE_STATUS(bf_page_cache_write(cache, lba, 1U, io_buf));
        } else {
            BF_IGNORE_STATUS(bf_page_cache_read(cache, lba, 1U, io_buf));
        }
        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_histogram_record(hist, op_lat);
    }

    uint64_t total_elapsed_ns = get_monotonic_ns() - bench_start;
    bf_perf_profiler_stop(prof);

    bf_perf_report_t prof_rep;
    bf_perf_profiler_get_report(prof, &prof_rep);

    char name[96];
    (void)snprintf(name, sizeof(name), "PageCache_4096B_%s_QD1", pattern_name(pat));
    record_result(name, "PageCache", pat, 4096U, 1U, num_ops,
                  total_elapsed_ns, hist, &prof_rep);

    bf_perf_profiler_destroy(prof);
    bf_histogram_destroy(hist);
    bf_page_cache_destroy(cache);
    (void)bf_dev_close(dev);
    bf_dev_destroy(dev);
}

/* ========================================================================== */
/* Benchmark: Asynchronous Pipeline Engine                                    */
/* ========================================================================== */

static void run_async_pipeline_benchmark(int fd,
                                         uint32_t block_size,
                                         uint32_t queue_depth,
                                         access_pattern_t pat,
                                         uint32_t num_ops,
                                         void *io_buf)
{
    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = (queue_depth < 8U) ? 8U : queue_depth;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 4U;

    bf_async_t *async = NULL;
    if (bf_async_create(&cfg, &async) != BF_STATUS_OK) {
        return;
    }

    bf_histogram_t *hist = NULL;
    BF_IGNORE_STATUS(bf_histogram_create(&hist));

    bf_perf_profiler_t *prof = NULL;
    BF_IGNORE_STATUS(bf_perf_profiler_create(&prof));

    uint64_t *submit_times = (uint64_t *)calloc(cfg.entries, sizeof(uint64_t));
    if (submit_times == NULL) {
        bf_perf_profiler_destroy(prof);
        bf_histogram_destroy(hist);
        bf_async_destroy(async);
        return;
    }

    uint64_t max_blocks = PERF_LAB_FILE_SIZE / (uint64_t)block_size;
    srand(303U);

    bf_perf_profiler_start(prof);
    uint64_t bench_start = get_monotonic_ns();

    uint32_t submitted = 0U;
    uint32_t completed = 0U;

    /* Prime initial flight up to queue_depth */
    while (submitted < queue_depth && submitted < num_ops) {
        bf_async_sqe_t *sqe = bf_async_get_sqe(async);
        if (sqe == NULL) {
            break;
        }

        uint64_t blk_idx = (pat == PATTERN_SEQ_READ || pat == PATTERN_SEQ_WRITE) ?
            ((uint64_t)submitted % max_blocks) : (uint64_t)(rand() % (int)max_blocks);
        uint64_t offset = blk_idx * (uint64_t)block_size;

        bool is_write = false;
        if (pat == PATTERN_SEQ_WRITE || pat == PATTERN_RAND_WRITE) {
            is_write = true;
        } else if (pat == PATTERN_MIXED_70_30) {
            is_write = ((rand() % 100) >= 70);
        }

        uint64_t slot = submitted % cfg.entries;
        submit_times[slot] = get_monotonic_ns();

        if (is_write) {
            bf_async_prep_write(sqe, fd, io_buf, block_size, offset, slot);
        } else {
            bf_async_prep_read(sqe, fd, io_buf, block_size, offset, slot);
        }
        submitted++;
    }
    BF_IGNORE_STATUS(bf_async_submit(async, NULL));

    /* Event loop */
    while (completed < num_ops) {
        bf_async_cqe_t cqe;
        if (bf_async_wait_cqe(async, &cqe) != BF_STATUS_OK) {
            break;
        }

        uint64_t now_ns = get_monotonic_ns();
        uint64_t slot = cqe.user_data;
        if (slot < cfg.entries && submit_times[slot] > 0ULL) {
            uint64_t lat_ns = (now_ns >= submit_times[slot]) ? (now_ns - submit_times[slot]) : 0ULL;
            bf_histogram_record(hist, lat_ns);
        }
        bf_async_cqe_seen(async);
        completed++;

        if (submitted < num_ops) {
            bf_async_sqe_t *sqe = bf_async_get_sqe(async);
            if (sqe != NULL) {
                uint64_t blk_idx = (pat == PATTERN_SEQ_READ || pat == PATTERN_SEQ_WRITE) ?
                    ((uint64_t)submitted % max_blocks) : (uint64_t)(rand() % (int)max_blocks);
                uint64_t offset = blk_idx * (uint64_t)block_size;

                bool is_write = false;
                if (pat == PATTERN_SEQ_WRITE || pat == PATTERN_RAND_WRITE) {
                    is_write = true;
                } else if (pat == PATTERN_MIXED_70_30) {
                    is_write = ((rand() % 100) >= 70);
                }

                uint64_t next_slot = submitted % cfg.entries;
                submit_times[next_slot] = get_monotonic_ns();

                if (is_write) {
                    bf_async_prep_write(sqe, fd, io_buf, block_size, offset, next_slot);
                } else {
                    bf_async_prep_read(sqe, fd, io_buf, block_size, offset, next_slot);
                }
                submitted++;
                BF_IGNORE_STATUS(bf_async_submit(async, NULL));
            }
        }
    }

    uint64_t total_elapsed_ns = get_monotonic_ns() - bench_start;
    bf_perf_profiler_stop(prof);

    bf_perf_report_t prof_rep;
    bf_perf_profiler_get_report(prof, &prof_rep);

    char name[96];
    (void)snprintf(name, sizeof(name), "AsyncThreadPool_%uB_%s_QD%u",
                   block_size, pattern_name(pat), queue_depth);
    record_result(name, "AsyncThreadPool", pat, block_size, queue_depth,
                  num_ops, total_elapsed_ns, hist, &prof_rep);

    free(submit_times);
    bf_perf_profiler_destroy(prof);
    bf_histogram_destroy(hist);
    bf_async_destroy(async);
}

/* ========================================================================== */
/* Output: ASCII Table and Machine-Readable JSON Export                       */
/* ========================================================================== */

static void print_ascii_table(void)
{
    printf("\n=================================================================================================================================\n");
    printf("                                       BLOCKFORGE PERFORMANCE LAB BENCHMARK SUITE                                                \n");
    printf("=================================================================================================================================\n");
    printf("| %-28s | %-6s | %3s | %10s | %10s | %9s | %9s | %9s | %6s |\n",
           "Benchmark Case", "Block", "QD", "IOPS", "MB/sec", "p50 (us)", "p95 (us)", "p99 (us)", "CPU %");
    printf("|------------------------------|--------|-----|------------|------------|-----------|-----------|-----------|--------|\n");

    for (uint32_t i = 0U; i < g_result_count; i++) {
        const perf_lab_result_t *r = &g_results[i];
        char bs_buf[16];
        if (r->block_size >= 1024U * 1024U) {
            (void)snprintf(bs_buf, sizeof(bs_buf), "%uM", r->block_size / (1024U * 1024U));
        } else if (r->block_size >= 1024U) {
            (void)snprintf(bs_buf, sizeof(bs_buf), "%uK", r->block_size / 1024U);
        } else {
            (void)snprintf(bs_buf, sizeof(bs_buf), "%uB", r->block_size);
        }

        printf("| %-28s | %6s | %3u | %10.1f | %10.2f | %9.1f | %9.1f | %9.1f | %5.1f%% |\n",
               r->name,
               bs_buf,
               r->queue_depth,
               r->iops,
               r->throughput_mb_s,
               r->lat_p50_us,
               r->lat_p95_us,
               r->lat_p99_us,
               r->cpu_pct);
    }
    printf("=================================================================================================================================\n\n");
}

static void export_json_report(const char *json_path)
{
    if (json_path == NULL || json_path[0] == '\0') {
        return;
    }

    FILE *fp = fopen(json_path, "w");
    if (fp == NULL) {
        perror("open json report file");
        return;
    }

    fprintf(fp, "{\n");
    fprintf(fp, "  \"timestamp\": %ld,\n", (long)time(NULL));
    fprintf(fp, "  \"count\": %u,\n", g_result_count);
    fprintf(fp, "  \"benchmarks\": [\n");

    for (uint32_t i = 0U; i < g_result_count; i++) {
        const perf_lab_result_t *r = &g_results[i];
        fprintf(fp, "    {\n");
        fprintf(fp, "      \"name\": \"%s\",\n", r->name);
        fprintf(fp, "      \"engine\": \"%s\",\n", r->engine);
        fprintf(fp, "      \"pattern\": \"%s\",\n", r->pattern);
        fprintf(fp, "      \"block_size\": %u,\n", r->block_size);
        fprintf(fp, "      \"queue_depth\": %u,\n", r->queue_depth);
        fprintf(fp, "      \"total_ops\": %u,\n", r->total_ops);
        fprintf(fp, "      \"elapsed_ms\": %.3f,\n", r->elapsed_ms);
        fprintf(fp, "      \"iops\": %.2f,\n", r->iops);
        fprintf(fp, "      \"throughput_mb_s\": %.2f,\n", r->throughput_mb_s);
        fprintf(fp, "      \"lat_min_us\": %.2f,\n", r->lat_min_us);
        fprintf(fp, "      \"lat_mean_us\": %.2f,\n", r->lat_mean_us);
        fprintf(fp, "      \"lat_p50_us\": %.2f,\n", r->lat_p50_us);
        fprintf(fp, "      \"lat_p90_us\": %.2f,\n", r->lat_p90_us);
        fprintf(fp, "      \"lat_p95_us\": %.2f,\n", r->lat_p95_us);
        fprintf(fp, "      \"lat_p99_us\": %.2f,\n", r->lat_p99_us);
        fprintf(fp, "      \"lat_p999_us\": %.2f,\n", r->lat_p999_us);
        fprintf(fp, "      \"lat_max_us\": %.2f,\n", r->lat_max_us);
        fprintf(fp, "      \"cpu_pct\": %.2f,\n", r->cpu_pct);
        fprintf(fp, "      \"voluntary_cs\": %" PRIu64 ",\n", r->vol_cs);
        fprintf(fp, "      \"involuntary_cs\": %" PRIu64 ",\n", r->invol_cs);
        fprintf(fp, "      \"minor_faults\": %" PRIu64 ",\n", r->minor_faults);
        fprintf(fp, "      \"rss_kb\": %" PRIu64 ",\n", r->rss_kb);
        fprintf(fp, "      \"has_hw_counters\": %s,\n", r->has_hw_counters ? "true" : "false");
        fprintf(fp, "      \"ipc\": %.2f,\n", r->ipc);
        fprintf(fp, "      \"cache_miss_pct\": %.2f,\n", r->cache_miss_pct);
        fprintf(fp, "      \"branch_miss_pct\": %.2f\n", r->branch_miss_pct);
        fprintf(fp, "    }%s\n", (i + 1U < g_result_count) ? "," : "");
    }

    fprintf(fp, "  ]\n");
    fprintf(fp, "}\n");
    fclose(fp);

    printf(">>> Exported JSON benchmark report to: %s\n", json_path);
}

static void print_usage(const char *prog_name)
{
    printf("Usage: %s [options]\n", prog_name);
    printf("Options:\n");
    printf("  --quick            Run rapid benchmark matrix with reduced iterations (for CI)\n");
    printf("  --json <path>      Save detailed benchmark results to JSON file\n");
    printf("  --help             Display this help message and exit\n");
}

int main(int argc, char **argv)
{
    bool quick_mode = false;
    const char *json_out_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--quick") == 0) {
            quick_mode = true;
        } else if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) {
            json_out_path = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    printf(">>> Initializing BlockForge Performance Lab (mode: %s) <<<\n",
           quick_mode ? "QUICK / CI" : "FULL MATRIX");

    BF_IGNORE_STATUS(bf_init());

    int backing_fd = create_backing_file();
    if (backing_fd < 0) {
        fprintf(stderr, "Failed to create benchmark backing file\n");
        bf_shutdown();
        return 1;
    }
    printf(">>> Backing file: %s, %llu MiB, I/O mode: %s <<<\n", PERF_LAB_FILE_PATH,
           (unsigned long long)(PERF_LAB_FILE_SIZE / (1024U * 1024U)), g_io_mode);

    void *io_buffer = NULL;
    if (posix_memalign(&io_buffer, 4096U, MAX_BLOCK_SIZE) != 0 || io_buffer == NULL) {
        fprintf(stderr, "Failed to allocate aligned I/O buffer\n");
        (void)close(backing_fd);
        (void)unlink(PERF_LAB_FILE_PATH);
        bf_shutdown();
        return 1;
    }
    memset(io_buffer, 0x55, MAX_BLOCK_SIZE);

    uint32_t ops = quick_mode ? QUICK_OPS_PER_RUN : DEFAULT_OPS_PER_RUN;

    /* 1. Direct Sync I/O across block sizes */
    uint32_t sync_block_sizes[] = {4096U, 16384U, 65536U, 262144U, 1048576U};
    uint32_t num_sync_sizes = quick_mode ? 3U : 5U; /* 4K, 16K, 64K in quick mode */

    for (uint32_t b = 0U; b < num_sync_sizes; b++) {
        uint32_t bs = sync_block_sizes[b];
        run_sync_direct_benchmark(backing_fd, bs, PATTERN_SEQ_READ, ops, io_buffer);
        run_sync_direct_benchmark(backing_fd, bs, PATTERN_RAND_READ, ops, io_buffer);
        run_sync_direct_benchmark(backing_fd, bs, PATTERN_RAND_WRITE, ops, io_buffer);
    }

    /* 2. Userspace Page Cache Engine (4KB cached reads and writes) */
    run_page_cache_benchmark(PERF_LAB_FILE_PATH, PATTERN_SEQ_READ, ops * 2U, io_buffer);
    run_page_cache_benchmark(PERF_LAB_FILE_PATH, PATTERN_RAND_READ, ops * 2U, io_buffer);
    run_page_cache_benchmark(PERF_LAB_FILE_PATH, PATTERN_MIXED_70_30, ops * 2U, io_buffer);

    /* 3. Asynchronous Pipeline Engine across Queue Depths */
    uint32_t async_qds[] = {1U, 4U, 16U, 64U, 128U};
    uint32_t num_qds = quick_mode ? 3U : 5U; /* QD 1, 4, 16 in quick mode */

    for (uint32_t q = 0U; q < num_qds; q++) {
        uint32_t qd = async_qds[q];
        run_async_pipeline_benchmark(backing_fd, 4096U, qd, PATTERN_RAND_READ, ops, io_buffer);
        run_async_pipeline_benchmark(backing_fd, 4096U, qd, PATTERN_MIXED_70_30, ops, io_buffer);
    }

    /* Print results */
    print_ascii_table();

    if (json_out_path != NULL) {
        export_json_report(json_out_path);
    }

    /* Cleanup */
    free(io_buffer);
    (void)close(backing_fd);
    (void)unlink(PERF_LAB_FILE_PATH);
    bf_shutdown();

    printf(">>> BlockForge Performance Lab run completed successfully (%u benchmark cases). <<<\n",
           g_result_count);
    return 0;
}
