/**
 * @file thread_pool.c
 * @brief Multithreaded worker thread pool backed by lock-free MPMC queue and slab caches.
 */

#include "blockforge/thread_pool.h"
#include "blockforge/ring_buffer.h"
#include "blockforge/slab.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct bf_thread_task {
    bf_task_fn fn;
    void      *arg;
} bf_thread_task_t;

struct bf_thread_pool {
    pthread_t           *threads;
    uint32_t             num_threads;

    bf_mpmc_ring_t      *task_queue;
    bf_slab_cache_t     *task_cache;

    pthread_mutex_t      sleep_lock;
    pthread_cond_t       sleep_cond;

    pthread_mutex_t      idle_lock;
    pthread_cond_t       idle_cond;

    atomic_bool          stop_requested;
    atomic_uint_fast32_t active_workers;
    atomic_uint_fast64_t completed_tasks;
};

static void *worker_thread_main(void *arg)
{
    bf_thread_pool_t *pool = (bf_thread_pool_t *)arg;

    while (!atomic_load_explicit(&pool->stop_requested, memory_order_acquire)) {
        void *raw_task = NULL;
        bf_status_t status = bf_mpmc_dequeue(pool->task_queue, &raw_task);

        if (status == BF_STATUS_OK && raw_task != NULL) {
            bf_thread_task_t *task = (bf_thread_task_t *)raw_task;

            atomic_fetch_add_explicit(&pool->active_workers, 1U, memory_order_relaxed);

            task->fn(task->arg);

            bf_slab_free(pool->task_cache, task);

            atomic_fetch_add_explicit(&pool->completed_tasks, 1U, memory_order_relaxed);
            atomic_fetch_sub_explicit(&pool->active_workers, 1U, memory_order_release);

            /* Signal idle waiters if queue is drained and no workers are active */
            pthread_mutex_lock(&pool->idle_lock);
            if (bf_mpmc_is_empty(pool->task_queue) &&
                atomic_load_explicit(&pool->active_workers, memory_order_acquire) == 0U) {
                pthread_cond_broadcast(&pool->idle_cond);
            }
            pthread_mutex_unlock(&pool->idle_lock);

            continue;
        }

        /* Queue is empty; sleep on condition variable */
        pthread_mutex_lock(&pool->sleep_lock);
        if (!atomic_load_explicit(&pool->stop_requested, memory_order_acquire) &&
            bf_mpmc_is_empty(pool->task_queue)) {
            pthread_cond_wait(&pool->sleep_cond, &pool->sleep_lock);
        }
        pthread_mutex_unlock(&pool->sleep_lock);
    }

    /* Drain any remaining tasks before exiting */
    void *raw_task = NULL;
    while (bf_mpmc_dequeue(pool->task_queue, &raw_task) == BF_STATUS_OK && raw_task != NULL) {
        bf_thread_task_t *task = (bf_thread_task_t *)raw_task;
        task->fn(task->arg);
        bf_slab_free(pool->task_cache, task);
        atomic_fetch_add_explicit(&pool->completed_tasks, 1U, memory_order_relaxed);
    }

    return NULL;
}

bf_status_t bf_thread_pool_create(uint32_t num_threads,
                                  uint32_t queue_capacity,
                                  bf_thread_pool_t **out_pool)
{
    if (out_pool == NULL || num_threads == 0 || queue_capacity < 2U) {
        return BF_ERR_INVALID_ARG;
    }

    bf_thread_pool_t *pool = (bf_thread_pool_t *)calloc(1, sizeof(bf_thread_pool_t));
    if (pool == NULL) {
        return BF_ERR_NO_MEM;
    }

    pool->num_threads = num_threads;

    /* Create lock-free MPMC queue for task dispatch */
    bf_status_t st = bf_mpmc_create(queue_capacity, &pool->task_queue);
    if (st != BF_STATUS_OK) {
        free(pool);
        return st;
    }

    /* Create slab cache for task descriptors to eliminate heap allocations */
    st = bf_slab_cache_create("task_cache",
                              sizeof(bf_thread_task_t),
                              (size_t)BF_CACHE_LINE_SIZE,
                              64,
                              NULL,
                              NULL,
                              NULL,
                              &pool->task_cache);
    if (st != BF_STATUS_OK) {
        bf_mpmc_destroy(pool->task_queue);
        free(pool);
        return st;
    }

    pool->threads = (pthread_t *)calloc(num_threads, sizeof(pthread_t));
    if (pool->threads == NULL) {
        bf_slab_cache_destroy(pool->task_cache);
        bf_mpmc_destroy(pool->task_queue);
        free(pool);
        return BF_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&pool->sleep_lock, NULL) != 0 ||
        pthread_cond_init(&pool->sleep_cond, NULL) != 0 ||
        pthread_mutex_init(&pool->idle_lock, NULL) != 0 ||
        pthread_cond_init(&pool->idle_cond, NULL) != 0) {
        free(pool->threads);
        bf_slab_cache_destroy(pool->task_cache);
        bf_mpmc_destroy(pool->task_queue);
        free(pool);
        return BF_ERR_INTERNAL;
    }

    atomic_init(&pool->stop_requested, false);
    atomic_init(&pool->active_workers, 0U);
    atomic_init(&pool->completed_tasks, 0ULL);

    /* Spawn worker threads */
    for (uint32_t i = 0; i < num_threads; ++i) {
        if (pthread_create(&pool->threads[i], NULL, worker_thread_main, pool) != 0) {
            /* Cleanup on failure */
            atomic_store_explicit(&pool->stop_requested, true, memory_order_release);
            for (uint32_t j = 0; j < i; ++j) {
                pthread_join(pool->threads[j], NULL);
            }
            pthread_mutex_destroy(&pool->sleep_lock);
            pthread_cond_destroy(&pool->sleep_cond);
            pthread_mutex_destroy(&pool->idle_lock);
            pthread_cond_destroy(&pool->idle_cond);
            free(pool->threads);
            bf_slab_cache_destroy(pool->task_cache);
            bf_mpmc_destroy(pool->task_queue);
            free(pool);
            return BF_ERR_INTERNAL;
        }
    }

    *out_pool = pool;
    return BF_STATUS_OK;
}

bf_status_t bf_thread_pool_submit(bf_thread_pool_t *pool, bf_task_fn fn, void *arg)
{
    if (pool == NULL || fn == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (atomic_load_explicit(&pool->stop_requested, memory_order_acquire)) {
        return BF_ERR_BUSY;
    }

    bf_thread_task_t *task = (bf_thread_task_t *)bf_slab_alloc(pool->task_cache);
    if (task == NULL) {
        return BF_ERR_NO_MEM;
    }

    task->fn = fn;
    task->arg = arg;

    bf_status_t st = bf_mpmc_enqueue(pool->task_queue, task);
    if (st != BF_STATUS_OK) {
        bf_slab_free(pool->task_cache, task);
        return st;
    }

    /* Wake an idle worker */
    pthread_mutex_lock(&pool->sleep_lock);
    pthread_cond_signal(&pool->sleep_cond);
    pthread_mutex_unlock(&pool->sleep_lock);

    return BF_STATUS_OK;
}

bf_status_t bf_thread_pool_wait_idle(bf_thread_pool_t *pool)
{
    if (pool == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&pool->idle_lock);
    while (!bf_mpmc_is_empty(pool->task_queue) ||
           atomic_load_explicit(&pool->active_workers, memory_order_acquire) > 0U) {
        pthread_cond_wait(&pool->idle_cond, &pool->idle_lock);
    }
    pthread_mutex_unlock(&pool->idle_lock);

    return BF_STATUS_OK;
}

uint32_t bf_thread_pool_active_workers(const bf_thread_pool_t *pool)
{
    if (pool == NULL) {
        return 0U;
    }
    return (uint32_t)atomic_load_explicit((atomic_uint_fast32_t *)&pool->active_workers, memory_order_relaxed);
}

uint64_t bf_thread_pool_completed_tasks(const bf_thread_pool_t *pool)
{
    if (pool == NULL) {
        return 0ULL;
    }
    return (uint64_t)atomic_load_explicit((atomic_uint_fast64_t *)&pool->completed_tasks, memory_order_relaxed);
}

uint32_t bf_thread_pool_queued_tasks(const bf_thread_pool_t *pool)
{
    if (pool == NULL) {
        return 0U;
    }
    return bf_mpmc_size(pool->task_queue);
}

void bf_thread_pool_destroy(bf_thread_pool_t *pool)
{
    if (pool == NULL) {
        return;
    }

    atomic_store_explicit(&pool->stop_requested, true, memory_order_release);

    /* Wake all workers so they can exit */
    pthread_mutex_lock(&pool->sleep_lock);
    pthread_cond_broadcast(&pool->sleep_cond);
    pthread_mutex_unlock(&pool->sleep_lock);

    for (uint32_t i = 0; i < pool->num_threads; ++i) {
        pthread_join(pool->threads[i], NULL);
    }

    pthread_mutex_destroy(&pool->sleep_lock);
    pthread_cond_destroy(&pool->sleep_cond);

    pthread_mutex_destroy(&pool->idle_lock);
    pthread_cond_destroy(&pool->idle_cond);

    bf_mpmc_destroy(pool->task_queue);
    bf_slab_cache_destroy(pool->task_cache);
    free(pool->threads);
    free(pool);
}
