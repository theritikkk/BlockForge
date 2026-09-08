/**
 * @file thread_pool.h
 * @brief High-performance worker thread pool backed by lock-free task queues.
 */

#ifndef BLOCKFORGE_THREAD_POOL_H
#define BLOCKFORGE_THREAD_POOL_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*bf_task_fn)(void *arg);

typedef struct bf_thread_pool bf_thread_pool_t;

/**
 * @brief Creates a worker thread pool.
 *
 * Spawns `num_threads` POSIX worker threads backed by a bounded lock-free MPMC queue.
 *
 * @param num_threads Number of worker threads to spawn (must be > 0).
 * @param queue_capacity Maximum capacity of task queue (must be power of two, >= 2).
 * @param[out] out_pool Pointer to receive created thread pool handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_thread_pool_create(uint32_t num_threads,
                                  uint32_t queue_capacity,
                                  bf_thread_pool_t **out_pool);

/**
 * @brief Submits a task to the thread pool for asynchronous execution.
 *
 * @param pool Pointer to the thread pool.
 * @param fn Function to execute.
 * @param arg Argument passed to fn.
 * @return BF_STATUS_OK on success, BF_ERR_BUSY if queue is full, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_thread_pool_submit(bf_thread_pool_t *pool, bf_task_fn fn, void *arg);

/**
 * @brief Blocks until all queued tasks have been executed and all workers are idle.
 *
 * @param pool Pointer to the thread pool.
 * @return BF_STATUS_OK on success.
 */
bf_status_t bf_thread_pool_wait_idle(bf_thread_pool_t *pool);

/**
 * @brief Returns the count of workers currently executing tasks.
 */
uint32_t bf_thread_pool_active_workers(const bf_thread_pool_t *pool);

/**
 * @brief Returns the cumulative number of successfully completed tasks.
 */
uint64_t bf_thread_pool_completed_tasks(const bf_thread_pool_t *pool);

/**
 * @brief Returns the number of tasks currently pending in the queue.
 */
uint32_t bf_thread_pool_queued_tasks(const bf_thread_pool_t *pool);

/**
 * @brief Shuts down the thread pool and joins all worker threads.
 *
 * Safe to pass NULL.
 */
void bf_thread_pool_destroy(bf_thread_pool_t *pool);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_THREAD_POOL_H */
