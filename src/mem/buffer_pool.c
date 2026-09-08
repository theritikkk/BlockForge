/**
 * @file buffer_pool.c
 * @brief Implementation of fixed-size, page-aligned memory buffer pool.
 */

#include "blockforge/buffer_pool.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct bf_buffer_pool {
    uint8_t                *arena;            /**< Contiguous page-aligned memory region */
    size_t                  total_buffers;    /**< Total number of buffer slots */
    size_t                  buffer_size;      /**< Size of each buffer in bytes */
    size_t                  alignment;        /**< Alignment requirement in bytes */
    uint32_t               *free_stack;       /**< Stack of free buffer slot indices */
    size_t                  free_top;         /**< Number of available indices on the stack */
    uint8_t                *allocated_bitmap; /**< Bit array tracking allocation state */
    pthread_mutex_t         lock;             /**< Mutex protecting allocation operations */
    bf_buffer_pool_stats_t  stats;            /**< Real-time metrics */
};

bf_status_t bf_buffer_pool_create(size_t total_buffers,
                                  size_t buffer_size,
                                  size_t alignment,
                                  bf_buffer_pool_t **out_pool)
{
    if (out_pool == NULL || total_buffers == 0 || buffer_size == 0) {
        return BF_ERR_INVALID_ARG;
    }

    if (alignment == 0) {
        alignment = BF_DEFAULT_BLOCK_SIZE;
    }

    if (!BF_IS_POWER_OF_TWO(alignment) || alignment < sizeof(void *)) {
        return BF_ERR_INVALID_ARG;
    }

    if ((buffer_size % alignment) != 0) {
        return BF_ERR_ALIGNMENT;
    }

    /* Check for integer overflow */
    if (total_buffers > (SIZE_MAX / buffer_size)) {
        return BF_ERR_INVALID_ARG;
    }

    size_t total_arena_size = total_buffers * buffer_size;

    bf_buffer_pool_t *pool = (bf_buffer_pool_t *)calloc(1, sizeof(bf_buffer_pool_t));
    if (pool == NULL) {
        return BF_ERR_NO_MEM;
    }

    pool->total_buffers = total_buffers;
    pool->buffer_size = buffer_size;
    pool->alignment = alignment;

    /* Allocate aligned contiguous virtual memory arena */
    int ret = posix_memalign((void **)&pool->arena, alignment, total_arena_size);
    if (ret != 0 || pool->arena == NULL) {
        free(pool);
        return BF_ERR_NO_MEM;
    }

    /* Pre-fault all pages to avoid minor page faults during hot runtime I/O */
    memset(pool->arena, 0, total_arena_size);

    /* Allocate free slot index stack */
    pool->free_stack = (uint32_t *)malloc(total_buffers * sizeof(uint32_t));
    if (pool->free_stack == NULL) {
        free(pool->arena);
        free(pool);
        return BF_ERR_NO_MEM;
    }

    for (size_t i = 0; i < total_buffers; ++i) {
        pool->free_stack[i] = (uint32_t)i;
    }
    pool->free_top = total_buffers;

    /* Allocate allocation bitmap for O(1) double-free protection */
    size_t bitmap_bytes = (total_buffers + 7) / 8;
    pool->allocated_bitmap = (uint8_t *)calloc(bitmap_bytes, sizeof(uint8_t));
    if (pool->allocated_bitmap == NULL) {
        free(pool->free_stack);
        free(pool->arena);
        free(pool);
        return BF_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&pool->lock, NULL) != 0) {
        free(pool->allocated_bitmap);
        free(pool->free_stack);
        free(pool->arena);
        free(pool);
        return BF_ERR_INTERNAL;
    }

    pool->stats.total_buffers = total_buffers;
    pool->stats.buffer_size = buffer_size;
    pool->stats.allocated_count = 0;
    pool->stats.peak_allocated = 0;
    pool->stats.total_alloc_ops = 0;
    pool->stats.total_free_ops = 0;
    pool->stats.alloc_failures = 0;

    *out_pool = pool;
    return BF_STATUS_OK;
}

void *bf_buffer_pool_alloc(bf_buffer_pool_t *pool)
{
    if (pool == NULL) {
        return NULL;
    }

    pthread_mutex_lock(&pool->lock);

    if (pool->free_top == 0) {
        pool->stats.alloc_failures++;
        pthread_mutex_unlock(&pool->lock);
        return NULL;
    }

    uint32_t slot = pool->free_stack[--pool->free_top];

    /* Mark slot in bitmap */
    size_t byte_idx = (size_t)(slot / 8);
    uint8_t bit_mask = (uint8_t)(1u << (slot % 8));
    pool->allocated_bitmap[byte_idx] = (uint8_t)(pool->allocated_bitmap[byte_idx] | bit_mask);

    /* Update metrics */
    pool->stats.allocated_count++;
    if (pool->stats.allocated_count > pool->stats.peak_allocated) {
        pool->stats.peak_allocated = pool->stats.allocated_count;
    }
    pool->stats.total_alloc_ops++;

    pthread_mutex_unlock(&pool->lock);

    return (void *)(pool->arena + ((size_t)slot * pool->buffer_size));
}

bf_status_t bf_buffer_pool_free(bf_buffer_pool_t *pool, void *buf)
{
    if (pool == NULL || buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uintptr_t base = (uintptr_t)pool->arena;
    uintptr_t p = (uintptr_t)buf;
    size_t total_arena_size = pool->total_buffers * pool->buffer_size;

    /* Verify pointer is within the arena bounds */
    if (p < base || p >= base + total_arena_size) {
        return BF_ERR_INVALID_ARG;
    }

    uintptr_t offset = p - base;

    /* Verify pointer is cleanly aligned to the buffer boundary */
    if ((offset % pool->buffer_size) != 0) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t slot = (uint32_t)(offset / pool->buffer_size);

    pthread_mutex_lock(&pool->lock);

    /* Verify that the slot was indeed allocated (Double-Free detection) */
    size_t byte_idx = (size_t)(slot / 8);
    uint8_t bit_mask = (uint8_t)(1u << (slot % 8));
    if ((pool->allocated_bitmap[byte_idx] & bit_mask) == 0) {
        pthread_mutex_unlock(&pool->lock);
        return BF_ERR_INVALID_ARG; /* Double free or not currently allocated */
    }

    /* Clear allocated bit */
    pool->allocated_bitmap[byte_idx] = (uint8_t)(pool->allocated_bitmap[byte_idx] & (uint8_t)~bit_mask);

    /* Push slot index back onto free stack */
    pool->free_stack[pool->free_top++] = slot;

    /* Update metrics */
    pool->stats.allocated_count--;
    pool->stats.total_free_ops++;

    pthread_mutex_unlock(&pool->lock);

    return BF_STATUS_OK;
}

size_t bf_buffer_pool_available(const bf_buffer_pool_t *pool)
{
    if (pool == NULL) {
        return 0;
    }

    pthread_mutex_lock((pthread_mutex_t *)&pool->lock);
    size_t avail = pool->free_top;
    pthread_mutex_unlock((pthread_mutex_t *)&pool->lock);

    return avail;
}

bf_status_t bf_buffer_pool_get_stats(const bf_buffer_pool_t *pool,
                                     bf_buffer_pool_stats_t *out_stats)
{
    if (pool == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock((pthread_mutex_t *)&pool->lock);
    *out_stats = pool->stats;
    pthread_mutex_unlock((pthread_mutex_t *)&pool->lock);

    return BF_STATUS_OK;
}

void bf_buffer_pool_destroy(bf_buffer_pool_t *pool)
{
    if (pool == NULL) {
        return;
    }

    pthread_mutex_destroy(&pool->lock);
    free(pool->allocated_bitmap);
    free(pool->free_stack);
    free(pool->arena);
    free(pool);
}
