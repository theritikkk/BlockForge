/**
 * @file fault_device.c
 * @brief Implementation of fault-injecting block device simulator wrapper.
 */

#include "blockforge/fault_device.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct bf_fault_context {
    bf_block_device_t *underlying;
    bf_fault_config_t config;
    bf_fault_stats_t stats;
    pthread_mutex_t lock;
} bf_fault_context_t;

static bf_status_t fault_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     void *buf)
{
    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;

    pthread_mutex_lock(&ctx->lock);
    ctx->stats.total_reads++;
    bf_block_device_t *underlying = ctx->underlying;
    pthread_mutex_unlock(&ctx->lock);

    return bf_dev_read_blocks(underlying, lba, num_blocks, buf);
}

static bf_status_t fault_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                      const void *buf)
{
    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;

    pthread_mutex_lock(&ctx->lock);
    ctx->stats.total_writes++;

    /* Check LBA range filter */
    if (lba < ctx->config.target_lba_start || lba > ctx->config.target_lba_end) {
        ctx->stats.writes_passed++;
        bf_block_device_t *underlying = ctx->underlying;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);
    }

    bf_fault_mode_t mode = ctx->config.mode;
    uint64_t limit = ctx->config.write_limit;
    uint64_t curr_writes = ctx->stats.total_writes;
    bf_block_device_t *underlying = ctx->underlying;

    switch (mode) {
    case BF_FAULT_NONE:
        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);

    case BF_FAULT_FAIL_AFTER_N_WRITES:
        if (curr_writes > limit) {
            ctx->stats.writes_failed++;
            pthread_mutex_unlock(&ctx->lock);
            return BF_ERR_IO;
        }
        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);

    case BF_FAULT_DROP_AFTER_N_WRITES:
        if (curr_writes > limit) {
            ctx->stats.writes_dropped++;
            pthread_mutex_unlock(&ctx->lock);
            return BF_STATUS_OK; /* Silently acknowledge without writing */
        }
        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);

    case BF_FAULT_CORRUPT_PAYLOAD: {
        ctx->stats.writes_corrupted++;
        uint32_t offset = ctx->config.corrupt_byte_offset;
        uint8_t mask = ctx->config.corrupt_xor_mask ? ctx->config.corrupt_xor_mask : 0xFFU;
        pthread_mutex_unlock(&ctx->lock);

        size_t total_bytes = (size_t)num_blocks * dev->block_size;
        void *corrupt_buf = NULL;
        if (posix_memalign(&corrupt_buf, dev->block_size, total_bytes) != 0) {
            return BF_ERR_NO_MEM;
        }

        memcpy(corrupt_buf, buf, total_bytes);
        uint8_t *byte_ptr = (uint8_t *)corrupt_buf;
        byte_ptr[offset % total_bytes] ^= mask;

        bf_status_t st = bf_dev_write_blocks(underlying, lba, num_blocks, corrupt_buf);
        free(corrupt_buf);
        return st;
    }

    case BF_FAULT_TORN_WRITE: {
        if (curr_writes >= limit) {
            ctx->stats.writes_torn++;
            pthread_mutex_unlock(&ctx->lock);

            size_t total_bytes = (size_t)num_blocks * dev->block_size;
            void *torn_buf = NULL;
            if (posix_memalign(&torn_buf, dev->block_size, total_bytes) != 0) {
                return BF_ERR_NO_MEM;
            }

            /* Copy caller buffer, but corrupt second half of block to simulate torn write */
            memcpy(torn_buf, buf, total_bytes);
            uint8_t *byte_ptr = (uint8_t *)torn_buf;
            size_t half = total_bytes / 2U;
            if (half > 0) {
                memset(byte_ptr + half, 0xDE, total_bytes - half);
            }

            bf_status_t st = bf_dev_write_blocks(underlying, lba, num_blocks, torn_buf);
            free(torn_buf);
            return st;
        }

        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);
    }

    case BF_FAULT_FAIL_FLUSH:
        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);

    default:
        ctx->stats.writes_passed++;
        pthread_mutex_unlock(&ctx->lock);
        return bf_dev_write_blocks(underlying, lba, num_blocks, buf);
    }
}

static bf_status_t fault_flush(bf_block_device_t *dev)
{
    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;

    pthread_mutex_lock(&ctx->lock);
    ctx->stats.total_flushes++;

    if (ctx->config.mode == BF_FAULT_FAIL_FLUSH) {
        ctx->stats.flushes_failed++;
        pthread_mutex_unlock(&ctx->lock);
        return BF_ERR_IO;
    }

    bf_block_device_t *underlying = ctx->underlying;
    pthread_mutex_unlock(&ctx->lock);

    return bf_dev_flush(underlying);
}

static bf_status_t fault_close(bf_block_device_t *dev)
{
    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    bf_block_device_t *underlying = ctx->underlying;
    pthread_mutex_unlock(&ctx->lock);

    if (underlying != NULL) {
        return bf_dev_close(underlying);
    }
    return BF_STATUS_OK;
}

static void fault_destroy(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return;
    }

    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    if (ctx != NULL) {
        if (ctx->underlying != NULL) {
            bf_dev_destroy(ctx->underlying);
            ctx->underlying = NULL;
        }
        pthread_mutex_destroy(&ctx->lock);
        free(ctx);
        dev->backend_priv = NULL;
    }

    free(dev);
}

static const bf_block_device_ops_t s_fault_ops = {
    .read_blocks = fault_read_blocks,
    .write_blocks = fault_write_blocks,
    .flush = fault_flush,
    .close = fault_close,
    .destroy = fault_destroy,
};

bf_status_t bf_fault_device_create(bf_block_device_t *underlying, bf_block_device_t **out_dev)
{
    if (underlying == NULL || out_dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_dev = NULL;

    bf_fault_context_t *ctx = (bf_fault_context_t *)calloc(1, sizeof(bf_fault_context_t));
    if (ctx == NULL) {
        return BF_ERR_NO_MEM;
    }

    ctx->underlying = underlying;
    ctx->config.mode = BF_FAULT_NONE;
    ctx->config.target_lba_start = 0ULL;
    ctx->config.target_lba_end = UINT64_MAX;
    pthread_mutex_init(&ctx->lock, NULL);

    bf_block_device_t *dev = (bf_block_device_t *)calloc(1, sizeof(bf_block_device_t));
    if (dev == NULL) {
        pthread_mutex_destroy(&ctx->lock);
        free(ctx);
        return BF_ERR_NO_MEM;
    }

    dev->ops = &s_fault_ops;
    dev->total_blocks = underlying->total_blocks;
    dev->block_size = underlying->block_size;
    dev->flags = underlying->flags;
    dev->is_open = underlying->is_open;
    dev->backend_priv = ctx;

    *out_dev = dev;
    return BF_STATUS_OK;
}

bf_status_t bf_fault_device_configure(bf_block_device_t *dev, const bf_fault_config_t *config)
{
    if (dev == NULL || config == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    ctx->config = *config;
    pthread_mutex_unlock(&ctx->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_fault_device_reset(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    memset(&ctx->config, 0, sizeof(ctx->config));
    ctx->config.target_lba_start = 0ULL;
    ctx->config.target_lba_end = UINT64_MAX;
    memset(&ctx->stats, 0, sizeof(ctx->stats));
    pthread_mutex_unlock(&ctx->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_fault_device_get_stats(const bf_block_device_t *dev, bf_fault_stats_t *out_stats)
{
    if (dev == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    *out_stats = ctx->stats;
    pthread_mutex_unlock(&ctx->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_fault_device_unwrap(bf_block_device_t *dev, bf_block_device_t **out_underlying)
{
    if (dev == NULL || out_underlying == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_fault_context_t *ctx = (bf_fault_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    *out_underlying = ctx->underlying;
    ctx->underlying = NULL;
    pthread_mutex_unlock(&ctx->lock);

    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
    free(dev);

    return BF_STATUS_OK;
}
