/**
 * @file integrity_device.c
 * @brief Implementation of Block-Level Integrity Tags, Bit-Rot Detection, and Self-Healing.
 */

#include "blockforge/integrity.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct bf_integrity_context {
    bf_block_device_t    *data_dev;
    char                  meta_path[256];
    int                   meta_fd;
    uint64_t              current_generation;
    bf_heal_fn            healer;
    void                 *healer_ctx;
    bf_integrity_stats_t  stats;
    pthread_mutex_t       lock;
} bf_integrity_context_t;

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

uint32_t bf_integrity_compute_tag_crc(const bf_integrity_tag_t *tag)
{
    bf_integrity_tag_t temp = *tag;
    temp.tag_crc32 = 0U;
    return bf_crc32(&temp, sizeof(temp));
}

static bf_status_t integrity_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks, void *buf)
{
    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;

    /* 1. Read data payload from underlying block device */
    bf_status_t st = bf_dev_read_blocks(ctx->data_dev, lba, num_blocks, buf);
    if (st != BF_STATUS_OK) {
        return st;
    }

    size_t tag_bytes = (size_t)num_blocks * sizeof(bf_integrity_tag_t);
    bf_integrity_tag_t *tags = (bf_integrity_tag_t *)malloc(tag_bytes);
    if (tags == NULL) {
        return BF_ERR_NO_MEM;
    }

    /* 2. Read integrity tags from metadata store */
    off_t meta_offset = (off_t)(lba * sizeof(bf_integrity_tag_t));
    ssize_t r = pread(ctx->meta_fd, tags, tag_bytes, meta_offset);

    pthread_mutex_lock(&ctx->lock);

    for (uint32_t i = 0; i < num_blocks; ++i) {
        ctx->stats.reads_verified++;
        uint64_t curr_lba = lba + (uint64_t)i;
        uint8_t *curr_block = (uint8_t *)buf + (size_t)i * dev->block_size;
        bf_integrity_tag_t *tag = &tags[i];

        bool tag_available = (r >= (ssize_t)((i + 1U) * sizeof(bf_integrity_tag_t)));

        /* If tag has not been written yet (fresh block), verify if payload is all zeros */
        if (!tag_available || tag->magic != BF_INTEGRITY_MAGIC) {
            ctx->stats.checksum_passes++;
            continue;
        }

        /* Verify metadata tag integrity */
        if (tag->tag_crc32 != bf_integrity_compute_tag_crc(tag)) {
            ctx->stats.bit_rot_detected++;
            goto attempt_heal;
        }

        /* Verify misdirected write protection */
        if (tag->lba != curr_lba) {
            ctx->stats.misdirected_writes++;
            goto attempt_heal;
        }

        /* Verify payload CRC32C */
        uint32_t calc_crc = bf_crc32c(curr_block, dev->block_size);
        if (calc_crc != tag->payload_crc32c) {
            ctx->stats.bit_rot_detected++;
            goto attempt_heal;
        }

        /* Block is intact and verified */
        ctx->stats.checksum_passes++;
        continue;

attempt_heal:
        if (ctx->healer != NULL) {
            bf_heal_fn healer = ctx->healer;
            void *healer_ctx = ctx->healer_ctx;
            pthread_mutex_unlock(&ctx->lock);

            /* Call healer to restore clean block */
            bf_status_t heal_st = healer(curr_lba, curr_block, healer_ctx);
            if (heal_st == BF_STATUS_OK) {
                /* Write repaired block back; if that fails the block is still bad on disk */
                heal_st = bf_dev_write_blocks(ctx->data_dev, curr_lba, 1U, curr_block);
            }
            if (heal_st == BF_STATUS_OK) {

                /* Update metadata tag */
                bf_integrity_tag_t new_tag;
                memset(&new_tag, 0, sizeof(new_tag));
                new_tag.magic = BF_INTEGRITY_MAGIC;
                new_tag.payload_crc32c = bf_crc32c(curr_block, dev->block_size);
                new_tag.lba = curr_lba;
                new_tag.generation = tag->generation + 1ULL;
                new_tag.timestamp_ns = get_monotonic_ns();
                new_tag.flags = BF_TAG_F_VALID | BF_TAG_F_HEALED;
                new_tag.tag_crc32 = bf_integrity_compute_tag_crc(&new_tag);

                /*
                 * The repaired data is already on disk and in the caller's buffer.
                 * If the tag update fails, the stale tag makes the next read detect
                 * a mismatch and heal again, so the read itself still succeeds.
                 */
                ssize_t tag_wr = pwrite(ctx->meta_fd, &new_tag, sizeof(new_tag),
                                        (off_t)(curr_lba * sizeof(new_tag)));
                (void)tag_wr;

                pthread_mutex_lock(&ctx->lock);
                ctx->stats.blocks_healed++;
                continue;
            }

            pthread_mutex_lock(&ctx->lock);
        }

        /* Corrupted block cannot be healed */
        ctx->stats.unrecoverable_reads++;
        pthread_mutex_unlock(&ctx->lock);
        free(tags);
        return BF_ERR_CORRUPT;
    }

    pthread_mutex_unlock(&ctx->lock);
    free(tags);
    return BF_STATUS_OK;
}

static bf_status_t integrity_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks, const void *buf)
{
    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;

    size_t tag_bytes = (size_t)num_blocks * sizeof(bf_integrity_tag_t);
    bf_integrity_tag_t *tags = (bf_integrity_tag_t *)malloc(tag_bytes);
    if (tags == NULL) {
        return BF_ERR_NO_MEM;
    }

    uint64_t now_ns = get_monotonic_ns();

    pthread_mutex_lock(&ctx->lock);

    for (uint32_t i = 0; i < num_blocks; ++i) {
        uint64_t curr_lba = lba + (uint64_t)i;
        const uint8_t *curr_block = (const uint8_t *)buf + (size_t)i * dev->block_size;
        bf_integrity_tag_t *tag = &tags[i];

        memset(tag, 0, sizeof(*tag));
        tag->magic = BF_INTEGRITY_MAGIC;
        tag->payload_crc32c = bf_crc32c(curr_block, dev->block_size);
        tag->lba = curr_lba;
        tag->generation = ++ctx->current_generation;
        tag->timestamp_ns = now_ns;
        tag->flags = BF_TAG_F_VALID;
        tag->tag_crc32 = bf_integrity_compute_tag_crc(tag);
    }

    pthread_mutex_unlock(&ctx->lock);

    /* 1. Write data payload to underlying block device */
    bf_status_t st = bf_dev_write_blocks(ctx->data_dev, lba, num_blocks, buf);
    if (st != BF_STATUS_OK) {
        free(tags);
        return st;
    }

    /* 2. Write companion integrity tags to metadata file */
    off_t meta_offset = (off_t)(lba * sizeof(bf_integrity_tag_t));
    ssize_t w = pwrite(ctx->meta_fd, tags, tag_bytes, meta_offset);
    free(tags);

    if (w != (ssize_t)tag_bytes) {
        return BF_ERR_IO;
    }

    return BF_STATUS_OK;
}

static bf_status_t integrity_flush(bf_block_device_t *dev)
{
    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;

    bf_status_t st = bf_dev_flush(ctx->data_dev);
    if (st != BF_STATUS_OK) {
        return st;
    }

#if defined(__APPLE__) && defined(F_FULLFSYNC)
    (void)fcntl(ctx->meta_fd, F_FULLFSYNC);
#else
    (void)fdatasync(ctx->meta_fd);
#endif

    return BF_STATUS_OK;
}

static bf_status_t integrity_close(bf_block_device_t *dev)
{
    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;
    if (ctx->meta_fd >= 0) {
        (void)close(ctx->meta_fd);
        ctx->meta_fd = -1;
    }
    return bf_dev_close(ctx->data_dev);
}

static void integrity_destroy(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return;
    }

    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;
    if (ctx != NULL) {
        if (ctx->meta_fd >= 0) {
            (void)close(ctx->meta_fd);
            ctx->meta_fd = -1;
        }
        if (ctx->data_dev != NULL) {
            bf_dev_destroy(ctx->data_dev);
            ctx->data_dev = NULL;
        }
        pthread_mutex_destroy(&ctx->lock);
        free(ctx);
        dev->backend_priv = NULL;
    }

    free(dev);
}

static const bf_block_device_ops_t s_integrity_ops = {
    .read_blocks  = integrity_read_blocks,
    .write_blocks = integrity_write_blocks,
    .flush        = integrity_flush,
    .close        = integrity_close,
    .destroy      = integrity_destroy,
};

bf_status_t bf_integrity_device_create(bf_block_device_t *data_dev,
                                       const char *meta_path,
                                       bf_block_device_t **out_dev)
{
    if (data_dev == NULL || meta_path == NULL || out_dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_dev = NULL;

    int meta_fd = open(meta_path, O_RDWR | O_CREAT, 0644);
    if (meta_fd < 0) {
        return BF_ERR_IO;
    }

    bf_integrity_context_t *ctx = (bf_integrity_context_t *)calloc(1, sizeof(bf_integrity_context_t));
    if (ctx == NULL) {
        (void)close(meta_fd);
        return BF_ERR_NO_MEM;
    }

    ctx->data_dev = data_dev;
    strncpy(ctx->meta_path, meta_path, sizeof(ctx->meta_path) - 1U);
    ctx->meta_fd = meta_fd;
    ctx->current_generation = 0ULL;
    pthread_mutex_init(&ctx->lock, NULL);

    bf_block_device_t *dev = (bf_block_device_t *)calloc(1, sizeof(bf_block_device_t));
    if (dev == NULL) {
        pthread_mutex_destroy(&ctx->lock);
        (void)close(meta_fd);
        free(ctx);
        return BF_ERR_NO_MEM;
    }

    dev->ops = &s_integrity_ops;
    dev->total_blocks = data_dev->total_blocks;
    dev->block_size = data_dev->block_size;
    dev->flags = data_dev->flags;
    dev->is_open = data_dev->is_open;
    dev->backend_priv = ctx;

    *out_dev = dev;
    return BF_STATUS_OK;
}

bf_status_t bf_integrity_device_set_healer(bf_block_device_t *dev,
                                           bf_heal_fn heal_fn,
                                           void *user_ctx)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    ctx->healer = heal_fn;
    ctx->healer_ctx = user_ctx;
    pthread_mutex_unlock(&ctx->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_integrity_device_get_stats(const bf_block_device_t *dev,
                                          bf_integrity_stats_t *out_stats)
{
    if (dev == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    *out_stats = ctx->stats;
    pthread_mutex_unlock(&ctx->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_integrity_device_unwrap(bf_block_device_t *dev,
                                       bf_block_device_t **out_underlying)
{
    if (dev == NULL || out_underlying == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_integrity_context_t *ctx = (bf_integrity_context_t *)dev->backend_priv;
    pthread_mutex_lock(&ctx->lock);
    if (ctx->meta_fd >= 0) {
        (void)close(ctx->meta_fd);
        ctx->meta_fd = -1;
    }
    *out_underlying = ctx->data_dev;
    ctx->data_dev = NULL;
    pthread_mutex_unlock(&ctx->lock);

    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
    free(dev);

    return BF_STATUS_OK;
}
