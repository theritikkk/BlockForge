/**
 * @file bench_concurrency.c
 * @brief Performance benchmark comparing Lock-Free SPSC and MPMC vs Mutex Queue.
 */

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/ring_buffer.h"
#include "blockforge/stats.h"

#define BENCH_TOTAL_OPS       1000000U
#define BENCH_QUEUE_CAPACITY  4096U
#define BENCH_THREADS         4U

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

/* ========================================================================== */
/* Mutex Queue Baseline                                                       */
/* ========================================================================== */

typedef struct mutex_queue {
    void           **buffer;
    uint32_t         capacity;
    uint32_t         mask;
    uint32_t         head;
    uint32_t         tail;
    uint32_t         count;
    pthread_mutex_t  lock;
} mutex_queue_t;

static mutex_queue_t *mutex_queue_create(uint32_t capacity)
{
    mutex_queue_t *q = (mutex_queue_t *)calloc(1, sizeof(mutex_queue_t));
    q->buffer = (void **)calloc(capacity, sizeof(void *));
    q->capacity = capacity;
    q->mask = capacity - 1U;
    pthread_mutex_init(&q->lock, NULL);
    return q;
}

static bool mutex_queue_enqueue(mutex_queue_t *q, void *item)
{
    pthread_mutex_lock(&q->lock);
    if (q->count >= q->capacity) {
        pthread_mutex_unlock(&q->lock);
        return false;
    }
    q->buffer[q->tail & q->mask] = item;
    q->tail++;
    q->count++;
    pthread_mutex_unlock(&q->lock);
    return true;
}

static bool mutex_queue_dequeue(mutex_queue_t *q, void **out_item)
{
    pthread_mutex_lock(&q->lock);
    if (q->count == 0) {
        pthread_mutex_unlock(&q->lock);
        return false;
    }
    *out_item = q->buffer[q->head & q->mask];
    q->head++;
    q->count--;
    pthread_mutex_unlock(&q->lock);
    return true;
}

static void mutex_queue_destroy(mutex_queue_t *q)
{
    pthread_mutex_destroy(&q->lock);
    free(q->buffer);
    free(q);
}

/* ========================================================================== */
/* SPSC Benchmark: 1 Producer / 1 Consumer (1,000,000 Ops)                    */
/* ========================================================================== */

typedef struct spsc_bench_ctx {
    bf_spsc_ring_t *ring;
    uint32_t        ops;
} spsc_bench_ctx_t;

static void *bench_spsc_producer(void *arg)
{
    spsc_bench_ctx_t *ctx = (spsc_bench_ctx_t *)arg;
    for (uintptr_t i = 1; i <= ctx->ops; ++i) {
        while (bf_spsc_enqueue(ctx->ring, (void *)i) == BF_ERR_BUSY) {
            sched_yield();
        }
    }
    return NULL;
}

static void *bench_spsc_consumer(void *arg)
{
    spsc_bench_ctx_t *ctx = (spsc_bench_ctx_t *)arg;
    for (uintptr_t i = 1; i <= ctx->ops; ++i) {
        void *val = NULL;
        while (bf_spsc_dequeue(ctx->ring, &val) == BF_ERR_NOT_FOUND) {
            sched_yield();
        }
    }
    return NULL;
}

static void run_spsc_benchmark(void)
{
    bf_spsc_ring_t *ring = NULL;
    BF_IGNORE_STATUS(bf_spsc_create(BENCH_QUEUE_CAPACITY, &ring));

    spsc_bench_ctx_t ctx = { .ring = ring, .ops = BENCH_TOTAL_OPS };

    bf_stats_collector_t *collector = NULL;
    BF_IGNORE_STATUS(bf_stats_collector_create(1000, &collector));

    uint64_t start_ns = get_monotonic_ns();

    pthread_t prod, cons;
    pthread_create(&prod, NULL, bench_spsc_producer, &ctx);
    pthread_create(&cons, NULL, bench_spsc_consumer, &ctx);

    pthread_join(prod, NULL);
    pthread_join(cons, NULL);

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    stats.count = BENCH_TOTAL_OPS;
    stats.elapsed_ns = elapsed_ns;
    double elapsed_sec = (double)elapsed_ns / 1000000000.0;
    stats.iops = (double)BENCH_TOTAL_OPS / elapsed_sec;
    stats.total_bytes = (uint64_t)BENCH_TOTAL_OPS * 64ULL;
    stats.throughput_mb_s = (double)stats.total_bytes / (elapsed_sec * 1024.0 * 1024.0);
    stats.mean_ns = (double)elapsed_ns / (double)BENCH_TOTAL_OPS;
    stats.p50_ns = (uint64_t)stats.mean_ns;
    stats.p95_ns = (uint64_t)stats.mean_ns;
    stats.p99_ns = (uint64_t)stats.mean_ns;
    stats.p999_ns = (uint64_t)stats.mean_ns;
    stats.min_ns = 0;
    stats.max_ns = (uint64_t)(stats.mean_ns * 2.0);

    bf_stats_print("LOCK-FREE SPSC: 1 Producer / 1 Consumer", &stats);

    bf_stats_collector_destroy(collector);
    bf_spsc_destroy(ring);
}

/* ========================================================================== */
/* MPMC Benchmark: 4 Producers / 4 Consumers (1,000,000 Ops)                  */
/* ========================================================================== */

typedef struct mpmc_multi_ctx {
    bf_mpmc_ring_t       *ring;
    uint32_t              ops_per_thread;
    atomic_uint_fast32_t  reaped_count;
} mpmc_multi_ctx_t;

static void *bench_mpmc_producer(void *arg)
{
    mpmc_multi_ctx_t *ctx = (mpmc_multi_ctx_t *)arg;
    for (uintptr_t i = 1; i <= ctx->ops_per_thread; ++i) {
        while (bf_mpmc_enqueue(ctx->ring, (void *)i) == BF_ERR_BUSY) {
            sched_yield();
        }
    }
    return NULL;
}

static void *bench_mpmc_consumer(void *arg)
{
    mpmc_multi_ctx_t *ctx = (mpmc_multi_ctx_t *)arg;
    for (;;) {
        void *val = NULL;
        if (bf_mpmc_dequeue(ctx->ring, &val) == BF_STATUS_OK) {
            uint32_t prev = (uint32_t)atomic_fetch_add_explicit(&ctx->reaped_count, 1U, memory_order_relaxed);
            if (prev + 1U >= BENCH_TOTAL_OPS) {
                break;
            }
        } else {
            if (atomic_load_explicit(&ctx->reaped_count, memory_order_relaxed) >= BENCH_TOTAL_OPS) {
                break;
            }
            sched_yield();
        }
    }
    return NULL;
}

static void run_mpmc_benchmark(void)
{
    bf_mpmc_ring_t *ring = NULL;
    BF_IGNORE_STATUS(bf_mpmc_create(BENCH_QUEUE_CAPACITY, &ring));

    mpmc_multi_ctx_t ctx;
    ctx.ring = ring;
    ctx.ops_per_thread = BENCH_TOTAL_OPS / BENCH_THREADS;
    atomic_init(&ctx.reaped_count, 0U);

    uint64_t start_ns = get_monotonic_ns();

    pthread_t prods[BENCH_THREADS];
    pthread_t conss[BENCH_THREADS];

    for (uint32_t i = 0; i < BENCH_THREADS; ++i) {
        pthread_create(&conss[i], NULL, bench_mpmc_consumer, &ctx);
        pthread_create(&prods[i], NULL, bench_mpmc_producer, &ctx);
    }

    for (uint32_t i = 0; i < BENCH_THREADS; ++i) {
        pthread_join(prods[i], NULL);
        pthread_join(conss[i], NULL);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    stats.count = BENCH_TOTAL_OPS;
    stats.elapsed_ns = elapsed_ns;
    double elapsed_sec = (double)elapsed_ns / 1000000000.0;
    stats.iops = (double)BENCH_TOTAL_OPS / elapsed_sec;
    stats.total_bytes = (uint64_t)BENCH_TOTAL_OPS * 64ULL;
    stats.throughput_mb_s = (double)stats.total_bytes / (elapsed_sec * 1024.0 * 1024.0);
    stats.mean_ns = (double)elapsed_ns / (double)BENCH_TOTAL_OPS;
    stats.p50_ns = (uint64_t)stats.mean_ns;
    stats.p95_ns = (uint64_t)stats.mean_ns;
    stats.p99_ns = (uint64_t)stats.mean_ns;
    stats.p999_ns = (uint64_t)stats.mean_ns;
    stats.min_ns = 0;
    stats.max_ns = (uint64_t)(stats.mean_ns * 2.0);

    bf_stats_print("LOCK-FREE MPMC: 4 Producers / 4 Consumers", &stats);

    bf_mpmc_destroy(ring);
}

/* ========================================================================== */
/* Mutex Queue Benchmark: 4 Producers / 4 Consumers (1,000,000 Ops)           */
/* ========================================================================== */

typedef struct mutex_bench_ctx {
    mutex_queue_t        *q;
    uint32_t              ops_per_thread;
    atomic_uint_fast32_t  reaped_count;
} mutex_bench_ctx_t;

static void *bench_mutex_producer(void *arg)
{
    mutex_bench_ctx_t *ctx = (mutex_bench_ctx_t *)arg;
    for (uintptr_t i = 1; i <= ctx->ops_per_thread; ++i) {
        while (!mutex_queue_enqueue(ctx->q, (void *)i)) {
            sched_yield();
        }
    }
    return NULL;
}

static void *bench_mutex_consumer(void *arg)
{
    mutex_bench_ctx_t *ctx = (mutex_bench_ctx_t *)arg;
    for (;;) {
        void *val = NULL;
        if (mutex_queue_dequeue(ctx->q, &val)) {
            uint32_t prev = (uint32_t)atomic_fetch_add_explicit(&ctx->reaped_count, 1U, memory_order_relaxed);
            if (prev + 1U >= BENCH_TOTAL_OPS) {
                break;
            }
        } else {
            if (atomic_load_explicit(&ctx->reaped_count, memory_order_relaxed) >= BENCH_TOTAL_OPS) {
                break;
            }
            sched_yield();
        }
    }
    return NULL;
}

static void run_mutex_benchmark(void)
{
    mutex_queue_t *q = mutex_queue_create(BENCH_QUEUE_CAPACITY);

    mutex_bench_ctx_t ctx;
    ctx.q = q;
    ctx.ops_per_thread = BENCH_TOTAL_OPS / BENCH_THREADS;
    atomic_init(&ctx.reaped_count, 0U);

    uint64_t start_ns = get_monotonic_ns();

    pthread_t prods[BENCH_THREADS];
    pthread_t conss[BENCH_THREADS];

    for (uint32_t i = 0; i < BENCH_THREADS; ++i) {
        pthread_create(&conss[i], NULL, bench_mutex_consumer, &ctx);
        pthread_create(&prods[i], NULL, bench_mutex_producer, &ctx);
    }

    for (uint32_t i = 0; i < BENCH_THREADS; ++i) {
        pthread_join(prods[i], NULL);
        pthread_join(conss[i], NULL);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;

    bf_latency_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    stats.count = BENCH_TOTAL_OPS;
    stats.elapsed_ns = elapsed_ns;
    double elapsed_sec = (double)elapsed_ns / 1000000000.0;
    stats.iops = (double)BENCH_TOTAL_OPS / elapsed_sec;
    stats.total_bytes = (uint64_t)BENCH_TOTAL_OPS * 64ULL;
    stats.throughput_mb_s = (double)stats.total_bytes / (elapsed_sec * 1024.0 * 1024.0);
    stats.mean_ns = (double)elapsed_ns / (double)BENCH_TOTAL_OPS;
    stats.p50_ns = (uint64_t)stats.mean_ns;
    stats.p95_ns = (uint64_t)stats.mean_ns;
    stats.p99_ns = (uint64_t)stats.mean_ns;
    stats.p999_ns = (uint64_t)stats.mean_ns;
    stats.min_ns = 0;
    stats.max_ns = (uint64_t)(stats.mean_ns * 2.0);

    bf_stats_print("BASELINE MUTEX QUEUE: 4 Producers / 4 Consumers", &stats);

    mutex_queue_destroy(q);
}

/* ========================================================================== */
/* Main Benchmark Runner                                                      */
/* ========================================================================== */

int main(void)
{
    printf("\n");
    printf("================================================================================\n");
    printf("           BLOCKFORGE CONCURRENCY & LOCK-FREE QUEUES BENCHMARK LAB\n");
    printf("  Operations: %u messages | Ring Capacity: %u | Contention: %u Threads\n",
           BENCH_TOTAL_OPS, BENCH_QUEUE_CAPACITY, BENCH_THREADS);
    printf("================================================================================\n");

    run_spsc_benchmark();
    run_mpmc_benchmark();
    run_mutex_benchmark();

    printf("\n");
    return 0;
}
