/**
 * @file bench_scheduler.c
 * @brief Benchmark comparing FIFO, Deadline, and SCAN I/O schedulers.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/engine.h"
#include "blockforge/request.h"
#include "blockforge/scheduler.h"
#include "blockforge/stats.h"

#define BENCH_IMG_PATH    "bench_storage.img"
#define BENCH_BLOCK_SIZE  4096U
#define BENCH_TOTAL_BLOCKS 4096ULL    /* 16 MiB disk image */
#define BENCH_OP_COUNT    2000U
#define BENCH_QUEUE_DEPTH 64U

typedef enum bench_workload {
    WORKLOAD_SEQUENTIAL_WRITE = 0,
    WORKLOAD_RANDOM_READ      = 1,
    WORKLOAD_MIXED_70_30      = 2
} bench_workload_t;

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void run_scheduler_benchmark(const char *policy_name,
                                    bf_scheduler_t *sched,
                                    bench_workload_t workload_type,
                                    const char *workload_name)
{
    bf_block_device_t *dev = NULL;
    uint64_t size_bytes = BENCH_TOTAL_BLOCKS * BENCH_BLOCK_SIZE;

    bf_status_t st = bf_file_device_open(BENCH_IMG_PATH,
                                         size_bytes,
                                         BENCH_BLOCK_SIZE,
                                         BF_DEV_F_CREATE,
                                         &dev);
    if (st != BF_STATUS_OK) {
        fprintf(stderr, "Failed to open benchmark device: %s\n", bf_status_str(st));
        return;
    }

    bf_engine_t *engine = NULL;
    st = bf_engine_create(dev, BENCH_QUEUE_DEPTH, &engine);
    if (st != BF_STATUS_OK) {
        bf_dev_destroy(dev);
        return;
    }

    if (sched != NULL) {
        bf_engine_set_scheduler(engine, sched);
    }

    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(BENCH_OP_COUNT, &collector));

    void *io_buffer = NULL;
    if (posix_memalign(&io_buffer, BENCH_BLOCK_SIZE, BENCH_BLOCK_SIZE) != 0) {
        bf_engine_destroy(engine);
        bf_dev_destroy(dev);
        return;
    }
    memset(io_buffer, 0xAA, BENCH_BLOCK_SIZE);

    /* Pre-allocate requests for entire benchmark run to avoid slot collision during reordering */
    bf_request_t *req_pool = (bf_request_t *)calloc(BENCH_OP_COUNT, sizeof(bf_request_t));
    if (req_pool == NULL) {
        free(io_buffer);
        bf_engine_destroy(engine);
        bf_dev_destroy(dev);
        return;
    }

    /* Seed pseudo-random generator deterministically for repeatability */
    srand(42U);

    uint64_t start_bench_ns = get_monotonic_ns();
    uint32_t ops_submitted = 0U;
    uint32_t ops_completed = 0U;

    while (ops_completed < BENCH_OP_COUNT) {
        /* Fill engine up to queue depth */
        while (ops_submitted < BENCH_OP_COUNT &&
               bf_engine_get_pending_count(engine) < BENCH_QUEUE_DEPTH) {
            bf_request_t *req = &req_pool[ops_submitted];

            bf_op_type_t op = BF_OP_READ;
            uint64_t lba = 0ULL;

            switch (workload_type) {
            case WORKLOAD_SEQUENTIAL_WRITE:
                op = BF_OP_WRITE;
                lba = (uint64_t)(ops_submitted % (uint32_t)BENCH_TOTAL_BLOCKS);
                break;
            case WORKLOAD_RANDOM_READ:
                op = BF_OP_READ;
                lba = (uint64_t)((uint32_t)rand() % (uint32_t)BENCH_TOTAL_BLOCKS);
                break;
            case WORKLOAD_MIXED_70_30:
                op = ((rand() % 100) < 70) ? BF_OP_READ : BF_OP_WRITE;
                lba = (uint64_t)((uint32_t)rand() % (uint32_t)BENCH_TOTAL_BLOCKS);
                break;
            }

            bf_request_reset(req);
            BF_IGNORE_STATUS(bf_request_init(req, op, lba, 1U, io_buffer, NULL, NULL));

            if (bf_engine_submit(engine, req) != BF_STATUS_OK) {
                break;
            }
            ops_submitted++;
        }

        /* Process in batches of 16 */
        uint32_t processed = 0U;
        BF_IGNORE_STATUS(bf_engine_process(engine, 16U, &processed));

        /* Reap completions and record statistics */
        bf_request_t *reaped = NULL;
        while (bf_engine_reap(engine, &reaped) == BF_STATUS_OK) {
            uint64_t lat_ns = bf_request_get_latency_ns(reaped);
            bf_stats_collector_record(collector, lat_ns, BENCH_BLOCK_SIZE);
            ops_completed++;
        }
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_bench_ns;

    bf_latency_stats_t stats;
    bf_stats_collector_compute(collector, elapsed_ns, &stats);

    char title[128];
    (void)snprintf(title, sizeof(title), "%s - %s", policy_name, workload_name);
    bf_stats_print(title, &stats);

    bf_stats_collector_destroy(collector);
    free(req_pool);
    free(io_buffer);
    bf_engine_destroy(engine);
    bf_dev_destroy(dev);
}

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("           BLOCKFORGE I/O SCHEDULER PERFORMANCE LAB BENCHMARK\n");
    printf("  Workload: 2,000 requests | Queue Depth: %u | Device Size: 16 MiB (4096 blocks)\n", BENCH_QUEUE_DEPTH);
    printf("================================================================================\n\n");

    /* Create Schedulers */
    bf_scheduler_t *fifo_sched = NULL;
    bf_scheduler_t *deadline_sched = NULL;
    bf_scheduler_t *scan_sched = NULL;

    /* 1. Sequential Write Workload */
    BF_IGNORE_STATUS(bf_sched_fifo_create(BENCH_QUEUE_DEPTH, &fifo_sched));
    run_scheduler_benchmark("FIFO", fifo_sched, WORKLOAD_SEQUENTIAL_WRITE, "Sequential Writes");
    bf_sched_destroy(fifo_sched);

    BF_IGNORE_STATUS(bf_sched_deadline_create(BENCH_QUEUE_DEPTH, 50000000ULL, 500000000ULL, 4U, &deadline_sched));
    run_scheduler_benchmark("Deadline", deadline_sched, WORKLOAD_SEQUENTIAL_WRITE, "Sequential Writes");
    bf_sched_destroy(deadline_sched);

    BF_IGNORE_STATUS(bf_sched_scan_create(BENCH_QUEUE_DEPTH, &scan_sched));
    run_scheduler_benchmark("SCAN", scan_sched, WORKLOAD_SEQUENTIAL_WRITE, "Sequential Writes");
    bf_sched_destroy(scan_sched);

    /* 2. Random Read Workload */
    BF_IGNORE_STATUS(bf_sched_fifo_create(BENCH_QUEUE_DEPTH, &fifo_sched));
    run_scheduler_benchmark("FIFO", fifo_sched, WORKLOAD_RANDOM_READ, "Uniform Random Reads");
    bf_sched_destroy(fifo_sched);

    BF_IGNORE_STATUS(bf_sched_deadline_create(BENCH_QUEUE_DEPTH, 50000000ULL, 500000000ULL, 4U, &deadline_sched));
    run_scheduler_benchmark("Deadline", deadline_sched, WORKLOAD_RANDOM_READ, "Uniform Random Reads");
    bf_sched_destroy(deadline_sched);

    BF_IGNORE_STATUS(bf_sched_scan_create(BENCH_QUEUE_DEPTH, &scan_sched));
    run_scheduler_benchmark("SCAN", scan_sched, WORKLOAD_RANDOM_READ, "Uniform Random Reads");
    bf_sched_destroy(scan_sched);

    /* 3. Mixed 70/30 Workload */
    BF_IGNORE_STATUS(bf_sched_fifo_create(BENCH_QUEUE_DEPTH, &fifo_sched));
    run_scheduler_benchmark("FIFO", fifo_sched, WORKLOAD_MIXED_70_30, "Mixed 70% Read / 30% Write");
    bf_sched_destroy(fifo_sched);

    BF_IGNORE_STATUS(bf_sched_deadline_create(BENCH_QUEUE_DEPTH, 50000000ULL, 500000000ULL, 4U, &deadline_sched));
    run_scheduler_benchmark("Deadline", deadline_sched, WORKLOAD_MIXED_70_30, "Mixed 70% Read / 30% Write");
    bf_sched_destroy(deadline_sched);

    BF_IGNORE_STATUS(bf_sched_scan_create(BENCH_QUEUE_DEPTH, &scan_sched));
    run_scheduler_benchmark("SCAN", scan_sched, WORKLOAD_MIXED_70_30, "Mixed 70% Read / 30% Write");
    bf_sched_destroy(scan_sched);

    /* Clean up disk image file */
    (void)unlink(BENCH_IMG_PATH);

    return 0;
}
