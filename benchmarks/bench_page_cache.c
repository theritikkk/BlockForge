/**
 * @file bench_page_cache.c
 * @brief Benchmark evaluating Userspace Page Cache performance, hit rates, and I/O reduction.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/page_cache.h"
#include "bench_common.h"
#include "blockforge/stats.h"

#define BENCH_CACHE_IMG     "bench_cache.img"
#define BENCH_CACHE_BLOCKS  2048ULL  /* 8 MiB backing storage */
#define BENCH_BLOCK_SIZE    4096U
#define BENCH_CACHE_PAGES   256U     /* 1 MiB cache capacity (1/8th of storage) */
#define BENCH_HOTSPOT_OPS   5000U

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void run_uncached_hotspot_benchmark(bf_block_device_t *dev, void *buf)
{
    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_HOTSPOT_OPS, &collector));

    srand(1234U);
    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_HOTSPOT_OPS; ++i) {
        /* 80% of reads target first 10% of blocks (hotspot LBAs 0..204) */
        uint64_t lba = 0ULL;
        if ((rand() % 100) < 80) {
            lba = (uint64_t)(rand() % 200);
        } else {
            lba = (uint64_t)(rand() % (int)BENCH_CACHE_BLOCKS);
        }

        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_dev_read_blocks(dev, lba, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;

        bf_stats_collector_record(collector, op_lat, BENCH_BLOCK_SIZE);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_stats_print("UNCACHED Direct Device I/O (Hotspot Reads)", &stats);
    bf_stats_collector_destroy(collector);
}

static void run_cached_hotspot_benchmark(bf_block_device_t *dev,
                                         bf_cache_policy_t policy,
                                         const char *policy_name,
                                         void *buf)
{
    bf_page_cache_t *cache = NULL;
    BF_IGNORE_STATUS(bf_page_cache_create(dev, BENCH_CACHE_PAGES, policy, &cache));

    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_HOTSPOT_OPS, &collector));

    srand(1234U); /* Identical random sequence for exact fair comparison */
    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0; i < BENCH_HOTSPOT_OPS; ++i) {
        uint64_t lba = 0ULL;
        if ((rand() % 100) < 80) {
            lba = (uint64_t)(rand() % 200);
        } else {
            lba = (uint64_t)(rand() % (int)BENCH_CACHE_BLOCKS);
        }

        uint64_t op_start = get_monotonic_ns();
        BF_IGNORE_STATUS(bf_page_cache_read(cache, lba, 1U, buf));
        uint64_t op_lat = get_monotonic_ns() - op_start;

        bf_stats_collector_record(collector, op_lat, BENCH_BLOCK_SIZE);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    bf_cache_stats_t cstats;
    bf_page_cache_get_stats(cache, &cstats);

    char title[128];
    (void)snprintf(title, sizeof(title), "PAGE CACHE [%s] (Hit Ratio: %.2f%%)", policy_name, cstats.hit_ratio * 100.0);
    bf_stats_print(title, &stats);

    printf("Cache Details: Hits=%lu, Misses=%lu, Evictions=%lu, Dirty=%u, Clean=%u\n\n",
           (unsigned long)cstats.hits,
           (unsigned long)cstats.misses,
           (unsigned long)cstats.evictions,
           cstats.dirty_pages,
           cstats.clean_pages);

    bf_stats_collector_destroy(collector);
    bf_page_cache_destroy(cache);
}

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("           BLOCKFORGE USERSPACE PAGE CACHE BENCHMARK LAB\n");
    printf("  Storage: 8 MiB (2048 blocks) | Cache: 1 MiB (256 pages) | Ops: %u\n", BENCH_HOTSPOT_OPS);
    printf("================================================================================\n\n");

    /* Create backing block device */
    bf_block_device_t *dev = NULL;
    uint64_t size_bytes = BENCH_CACHE_BLOCKS * BENCH_BLOCK_SIZE;

    /*
     * Prepare the image and open it uncached: otherwise the "uncached" baseline
     * and every cache miss are served by the kernel page cache instead of the
     * device, and the userspace cache shows no benefit over it.
     */
    if (bench_prepare_file(BENCH_CACHE_IMG, size_bytes, 0x00) != 0) {
        return 1;
    }
    const char *io_mode = "O_DIRECT / F_NOCACHE (bypasses kernel page cache)";
    if (bf_file_device_open(BENCH_CACHE_IMG, size_bytes, BENCH_BLOCK_SIZE, BF_DEV_F_DIRECT, &dev) != BF_STATUS_OK) {
        io_mode = "buffered: filesystem rejects O_DIRECT (results include kernel page cache)";
        if (bf_file_device_open(BENCH_CACHE_IMG, size_bytes, BENCH_BLOCK_SIZE, 0, &dev) != BF_STATUS_OK) {
            fprintf(stderr, "Failed to initialize benchmark disk image\n");
            return 1;
        }
    }
    printf("  Device I/O mode: %s\n\n", io_mode);

    void *buf = NULL;
    if (posix_memalign(&buf, BENCH_BLOCK_SIZE, BENCH_BLOCK_SIZE) != 0) {
        bf_dev_destroy(dev);
        return 1;
    }
    memset(buf, 0x55, BENCH_BLOCK_SIZE);

    /* 1. Uncached baseline */
    run_uncached_hotspot_benchmark(dev, buf);

    /* 2. Cached LRU */
    run_cached_hotspot_benchmark(dev, BF_CACHE_POLICY_LRU, "LRU", buf);

    /* 3. Cached Clock */
    run_cached_hotspot_benchmark(dev, BF_CACHE_POLICY_CLOCK, "Clock", buf);

    free(buf);
    bf_dev_destroy(dev);
    (void)unlink(BENCH_CACHE_IMG);

    return 0;
}
