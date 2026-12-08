/**
 * @file bench_memory.c
 * @brief Performance benchmark evaluating buffer pools and slab allocators vs malloc/posix_memalign.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/buffer_pool.h"
#include "blockforge/request_pool.h"
#include "blockforge/stats.h"

#define BENCH_MEM_OPS       100000U
#define BENCH_BUF_SIZE      4096U
#define BENCH_POOL_SIZE     1024U

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

/* ========================================================================== */
/* Buffer Allocation Benchmarks                                               */
/* ========================================================================== */

static void bench_baseline_posix_memalign(void)
{
    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_MEM_OPS, &collector));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_MEM_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();

        void *buf = NULL;
        int ret = posix_memalign(&buf, 4096, BENCH_BUF_SIZE);
        if (ret == 0 && buf != NULL) {
            /* Touch buffer to ensure page is committed */
            ((uint8_t *)buf)[0] = 0xAA;
            free(buf);
        }

        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_stats_collector_record(collector, op_lat, BENCH_BUF_SIZE);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_stats_print("BASELINE: posix_memalign(4096) + free()", &stats);
    bf_stats_collector_destroy(collector);
}

static void bench_blockforge_buffer_pool(void)
{
    bf_buffer_pool_t *pool = NULL;
    BF_IGNORE_STATUS(bf_buffer_pool_create(BENCH_POOL_SIZE, BENCH_BUF_SIZE, 4096, &pool));

    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_MEM_OPS, &collector));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_MEM_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();

        void *buf = bf_buffer_pool_alloc(pool);
        if (buf != NULL) {
            /* Touch buffer */
            ((uint8_t *)buf)[0] = 0x5A;
            (void)bf_buffer_pool_free(pool, buf);
        }

        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_stats_collector_record(collector, op_lat, BENCH_BUF_SIZE);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_stats_print("BLOCKFORGE: bf_buffer_pool_alloc() + free()", &stats);
    bf_stats_collector_destroy(collector);
    bf_buffer_pool_destroy(pool);
}

/* ========================================================================== */
/* Request Object Allocation Benchmarks                                       */
/* ========================================================================== */

static void bench_baseline_malloc_request(void)
{
    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_MEM_OPS, &collector));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_MEM_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();

        bf_request_t *req = (bf_request_t *)malloc(sizeof(bf_request_t));
        if (req != NULL) {
            memset(req, 0, sizeof(bf_request_t));
            req->id = (uint64_t)i;
            free(req);
        }

        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_stats_collector_record(collector, op_lat, sizeof(bf_request_t));
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_stats_print("BASELINE: malloc(sizeof(bf_request_t)) + free()", &stats);
    bf_stats_collector_destroy(collector);
}

static void bench_blockforge_request_pool(void)
{
    bf_request_pool_t *pool = NULL;
    BF_IGNORE_STATUS(bf_request_pool_create(256, &pool));

    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_MEM_OPS, &collector));

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_MEM_OPS; ++i) {
        uint64_t op_start = get_monotonic_ns();

        bf_request_t *req = bf_request_pool_alloc(pool);
        if (req != NULL) {
            req->id = (uint64_t)i;
            (void)bf_request_pool_free(pool, req);
        }

        uint64_t op_lat = get_monotonic_ns() - op_start;
        bf_stats_collector_record(collector, op_lat, sizeof(bf_request_t));
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_stats_print("BLOCKFORGE: bf_request_pool_alloc() + free()", &stats);
    bf_stats_collector_destroy(collector);
    bf_request_pool_destroy(pool);
}

/* ========================================================================== */
/* Main Benchmark Runner                                                      */
/* ========================================================================== */

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("           BLOCKFORGE MEMORY MANAGEMENT PERFORMANCE LAB\n");
    printf("  Operations: %u iterations | Buffer Size: %u bytes | Alignment: 4096\n",
           BENCH_MEM_OPS, BENCH_BUF_SIZE);
    printf("================================================================================\n");

    bench_baseline_posix_memalign();
    bench_blockforge_buffer_pool();

    bench_baseline_malloc_request();
    bench_blockforge_request_pool();

    printf("\n");
    return 0;
}
