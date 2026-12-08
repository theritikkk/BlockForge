/**
 * @file raid.c
 * @brief Software-Defined RAID (0, 1, 5, 6) Virtual Block Device Implementation.
 */

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/raid.h"

/* ========================================================================== */
/* In-Memory RAM Block Device Implementation                                  */
/* ========================================================================== */

typedef struct bf_ram_device_priv {
    pthread_mutex_t lock;
    uint8_t *memory;
    uint64_t capacity_bytes;
} bf_ram_device_priv_t;

static bf_status_t ram_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                   void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    bf_ram_device_priv_t *priv = (bf_ram_device_priv_t *)dev->backend_priv;
    uint64_t offset = lba * dev->block_size;
    uint64_t bytes = (uint64_t)num_blocks * dev->block_size;

    if (offset + bytes > priv->capacity_bytes) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&priv->lock);
    memcpy(buf, priv->memory + offset, bytes);
    pthread_mutex_unlock(&priv->lock);
    return BF_STATUS_OK;
}

static bf_status_t ram_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                    const void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    bf_ram_device_priv_t *priv = (bf_ram_device_priv_t *)dev->backend_priv;
    uint64_t offset = lba * dev->block_size;
    uint64_t bytes = (uint64_t)num_blocks * dev->block_size;

    if (offset + bytes > priv->capacity_bytes) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&priv->lock);
    memcpy(priv->memory + offset, buf, bytes);
    pthread_mutex_unlock(&priv->lock);
    return BF_STATUS_OK;
}

static bf_status_t ram_flush(bf_block_device_t *dev)
{
    (void)dev;
    return BF_STATUS_OK;
}

static bf_status_t ram_close(bf_block_device_t *dev)
{
    if (dev != NULL) {
        dev->is_open = false;
    }
    return BF_STATUS_OK;
}

static void ram_destroy(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return;
    }
    bf_ram_device_priv_t *priv = (bf_ram_device_priv_t *)dev->backend_priv;
    if (priv != NULL) {
        pthread_mutex_destroy(&priv->lock);
        free(priv->memory);
        free(priv);
    }
    free(dev);
}

static const bf_block_device_ops_t s_ram_device_ops = {
    .read_blocks = ram_read_blocks,
    .write_blocks = ram_write_blocks,
    .flush = ram_flush,
    .close = ram_close,
    .destroy = ram_destroy,
};

bf_status_t bf_ram_device_create(uint64_t size_bytes, uint32_t block_size,
                                 bf_block_device_t **out_dev)
{
    if (out_dev == NULL || size_bytes == 0 || block_size == 0 || (size_bytes % block_size != 0)) {
        return BF_ERR_INVALID_ARG;
    }

    bf_block_device_t *dev = (bf_block_device_t *)calloc(1, sizeof(bf_block_device_t));
    if (dev == NULL) {
        return BF_ERR_NO_MEM;
    }

    bf_ram_device_priv_t *priv = (bf_ram_device_priv_t *)calloc(1, sizeof(bf_ram_device_priv_t));
    if (priv == NULL) {
        free(dev);
        return BF_ERR_NO_MEM;
    }

    priv->memory = (uint8_t *)calloc(1, size_bytes);
    if (priv->memory == NULL) {
        free(priv);
        free(dev);
        return BF_ERR_NO_MEM;
    }

    priv->capacity_bytes = size_bytes;
    pthread_mutex_init(&priv->lock, NULL);

    dev->ops = &s_ram_device_ops;
    dev->total_blocks = size_bytes / block_size;
    dev->block_size = block_size;
    dev->flags = 0;
    dev->is_open = true;
    dev->backend_priv = priv;

    *out_dev = dev;
    return BF_STATUS_OK;
}

/* ========================================================================== */
/* RAID Data Structures & Internal Helpers                                    */
/* ========================================================================== */

typedef struct bf_raid_disk {
    bf_block_device_t *dev;
    bool is_failed;
    bool is_rebuilding;
} bf_raid_disk_t;

struct bf_raid {
    pthread_mutex_t lock;
    pthread_cond_t rebuild_cond;
    bf_raid_level_t level;
    uint32_t chunk_size;
    uint32_t chunk_blocks;
    uint32_t num_disks;
    uint32_t num_data_disks;
    uint64_t total_stripes;
    uint64_t logical_blocks;
    uint32_t block_size;
    bf_raid_disk_t disks[BF_RAID_MAX_DISKS];
    bool take_ownership;
    bf_block_device_t bdev;
    bf_raid_stats_t stats;

    /* Read load balancing */
    uint32_t r1_rr_counter;

    /* Rebuild worker */
    pthread_t rebuild_thread;
    bool rebuild_active;
    bool rebuild_thread_started;
    uint32_t rebuild_target_disk;
};

/* Forward declarations */
static bf_status_t raid_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                    void *buf);
static bf_status_t raid_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     const void *buf);
static bf_status_t raid_flush(bf_block_device_t *dev);
static bf_status_t raid_close(bf_block_device_t *dev);
static void raid_bdev_destroy(bf_block_device_t *dev);

static const bf_block_device_ops_t s_raid_device_ops = {
    .read_blocks = raid_read_blocks,
    .write_blocks = raid_write_blocks,
    .flush = raid_flush,
    .close = raid_close,
    .destroy = raid_bdev_destroy,
};

static uint32_t count_failed_disks(const bf_raid_t *raid)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < raid->num_disks; i++) {
        if (raid->disks[i].is_failed || raid->disks[i].dev == NULL) {
            count++;
        }
    }
    return count;
}

static bf_raid_state_t compute_raid_state(const bf_raid_t *raid)
{
    uint32_t failed = count_failed_disks(raid);

    if (raid->rebuild_active) {
        return BF_RAID_STATE_REBUILDING;
    }

    switch (raid->level) {
    case BF_RAID_0:
        return (failed == 0) ? BF_RAID_STATE_OPTIMAL : BF_RAID_STATE_FAILED;
    case BF_RAID_1:
        if (failed == 0)
            return BF_RAID_STATE_OPTIMAL;
        if (failed < raid->num_disks)
            return BF_RAID_STATE_DEGRADED;
        return BF_RAID_STATE_FAILED;
    case BF_RAID_5:
        if (failed == 0)
            return BF_RAID_STATE_OPTIMAL;
        if (failed == 1)
            return BF_RAID_STATE_DEGRADED;
        return BF_RAID_STATE_FAILED;
    case BF_RAID_6:
        if (failed == 0)
            return BF_RAID_STATE_OPTIMAL;
        if (failed <= 2)
            return BF_RAID_STATE_DEGRADED;
        return BF_RAID_STATE_FAILED;
    default:
        return BF_RAID_STATE_FAILED;
    }
}

/* ========================================================================== */
/* Address Mapping Functions                                                  */
/* ========================================================================== */

typedef struct bf_raid_loc {
    uint64_t stripe_idx;
    uint32_t disk_idx;
    uint64_t disk_lba;
    uint32_t p_disk;
    uint32_t q_disk;
    uint32_t data_col;
} bf_raid_loc_t;

static inline void get_stripe_parity_disks(const bf_raid_t *raid, uint64_t stripe, uint32_t *out_p,
                                           uint32_t *out_q)
{
    if (raid->level == BF_RAID_5) {
        *out_p = (uint32_t)((raid->num_disks - 1U - (stripe % raid->num_disks)) % raid->num_disks);
        *out_q = 0;
    } else if (raid->level == BF_RAID_6) {
        *out_p = (uint32_t)((raid->num_disks - 2U - (stripe % raid->num_disks) + raid->num_disks) %
                            raid->num_disks);
        *out_q = (*out_p + 1U) % raid->num_disks;
    } else {
        *out_p = 0;
        *out_q = 0;
    }
}

static inline uint32_t get_stripe_data_disk(const bf_raid_t *raid, uint64_t stripe, uint32_t col)
{
    if (raid->level == BF_RAID_5) {
        uint32_t p =
            (uint32_t)((raid->num_disks - 1U - (stripe % raid->num_disks)) % raid->num_disks);
        return (p + 1U + col) % raid->num_disks;
    } else if (raid->level == BF_RAID_6) {
        uint32_t p =
            (uint32_t)((raid->num_disks - 2U - (stripe % raid->num_disks) + raid->num_disks) %
                       raid->num_disks);
        uint32_t q = (p + 1U) % raid->num_disks;
        return (q + 1U + col) % raid->num_disks;
    }
    return col;
}

static inline int32_t get_data_col_for_disk(const bf_raid_t *raid, uint64_t stripe, uint32_t d)
{
    uint32_t p, q;
    get_stripe_parity_disks(raid, stripe, &p, &q);
    if (raid->level == BF_RAID_5) {
        if (d == p)
            return -1;
        return (int32_t)((d - p - 1U + raid->num_disks) % raid->num_disks);
    } else if (raid->level == BF_RAID_6) {
        if (d == p || d == q)
            return -1;
        return (int32_t)((d - q - 1U + raid->num_disks) % raid->num_disks);
    }
    return (int32_t)d;
}

static void map_lba(const bf_raid_t *raid, uint64_t lba, bf_raid_loc_t *loc)
{
    uint32_t cb = raid->chunk_blocks;

    if (raid->level == BF_RAID_0) {
        uint64_t chunk_idx = lba / cb;
        uint64_t in_chunk = lba % cb;
        loc->stripe_idx = chunk_idx / raid->num_disks;
        loc->disk_idx = (uint32_t)(chunk_idx % raid->num_disks);
        loc->disk_lba = loc->stripe_idx * cb + in_chunk;
        loc->p_disk = 0;
        loc->q_disk = 0;
        loc->data_col = loc->disk_idx;
    } else if (raid->level == BF_RAID_1) {
        loc->stripe_idx = 0;
        loc->disk_idx = 0;
        loc->disk_lba = lba;
        loc->p_disk = 0;
        loc->q_disk = 0;
        loc->data_col = 0;
    } else if (raid->level == BF_RAID_5) {
        uint64_t chunk_idx = lba / cb;
        uint64_t in_chunk = lba % cb;
        loc->stripe_idx = chunk_idx / raid->num_data_disks;
        uint32_t data_col = (uint32_t)(chunk_idx % raid->num_data_disks);

        /* Left-symmetric parity rotation */
        get_stripe_parity_disks(raid, loc->stripe_idx, &loc->p_disk, &loc->q_disk);
        loc->disk_idx = get_stripe_data_disk(raid, loc->stripe_idx, data_col);
        loc->disk_lba = loc->stripe_idx * cb + in_chunk;
        loc->data_col = data_col;
    } else if (raid->level == BF_RAID_6) {
        uint64_t chunk_idx = lba / cb;
        uint64_t in_chunk = lba % cb;
        loc->stripe_idx = chunk_idx / raid->num_data_disks;
        uint32_t data_col = (uint32_t)(chunk_idx % raid->num_data_disks);

        /* Left-symmetric P+Q rotation */
        get_stripe_parity_disks(raid, loc->stripe_idx, &loc->p_disk, &loc->q_disk);
        loc->disk_idx = get_stripe_data_disk(raid, loc->stripe_idx, data_col);
        loc->disk_lba = loc->stripe_idx * cb + in_chunk;
        loc->data_col = data_col;
    }
}

static void *aligned_block_alloc(size_t size, size_t alignment)
{
    void *ptr = NULL;
    size_t align = (alignment >= sizeof(void *)) ? alignment : sizeof(void *);
    if (posix_memalign(&ptr, align, size) != 0) {
        return NULL;
    }
    return ptr;
}

/* ========================================================================== */
/* Single Block Degraded Read Reconstruction Helpers                          */
/* ========================================================================== */

static bf_status_t reconstruct_block_raid5(bf_raid_t *raid, const bf_raid_loc_t *loc,
                                           uint8_t *out_block)
{
    uint32_t bs = raid->block_size;
    memset(out_block, 0, bs);

    uint8_t *tmp_buf = (uint8_t *)aligned_block_alloc(bs, bs);
    if (tmp_buf == NULL) {
        return BF_ERR_NO_MEM;
    }

    for (uint32_t d = 0; d < raid->num_disks; d++) {
        if (d == loc->disk_idx) {
            continue;
        }
        if (raid->disks[d].is_failed || raid->disks[d].dev == NULL) {
            free(tmp_buf);
            return BF_ERR_IO; /* Multiple failed disks in RAID-5 */
        }

        uint64_t disk_lba =
            loc->stripe_idx * raid->chunk_blocks + (loc->disk_lba % raid->chunk_blocks);
        bf_status_t st = bf_dev_read_blocks(raid->disks[d].dev, disk_lba, 1, tmp_buf);
        if (st != BF_STATUS_OK) {
            free(tmp_buf);
            return st;
        }

        for (uint32_t b = 0; b < bs; b++) {
            out_block[b] ^= tmp_buf[b];
        }
    }

    free(tmp_buf);
    raid->stats.degraded_reads++;
    raid->stats.reconstructed_bytes += bs;
    return BF_STATUS_OK;
}

static bf_status_t reconstruct_block_raid6(bf_raid_t *raid, const bf_raid_loc_t *loc,
                                           uint8_t *out_block)
{
    uint32_t bs = raid->block_size;
    uint32_t failed_count = count_failed_disks(raid);

    if (failed_count > 2) {
        return BF_ERR_IO; /* Unrecoverable (>2 failures in RAID-6) */
    }

    uint32_t target_disk = loc->disk_idx;
    uint64_t stripe = loc->stripe_idx;
    uint32_t p_disk = loc->p_disk;
    uint32_t q_disk = loc->q_disk;
    uint64_t disk_lba = stripe * raid->chunk_blocks + (loc->disk_lba % raid->chunk_blocks);

    bool p_healthy = (!raid->disks[p_disk].is_failed && raid->disks[p_disk].dev != NULL);
    bool q_healthy = (!raid->disks[q_disk].is_failed && raid->disks[q_disk].dev != NULL);

    int32_t target_col = get_data_col_for_disk(raid, stripe, target_disk);

    /* Allocate scratch buffers */
    uint8_t *tmp_buf = (uint8_t *)aligned_block_alloc(bs, bs);
    uint8_t *p_prime = (uint8_t *)aligned_block_alloc(bs, bs);
    uint8_t *q_prime = (uint8_t *)aligned_block_alloc(bs, bs);

    if (tmp_buf == NULL || p_prime == NULL || q_prime == NULL) {
        free(tmp_buf);
        free(p_prime);
        free(q_prime);
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = BF_STATUS_OK;

    if (target_col >= 0) {
        /* Target is a data disk */
        uint32_t x = (uint32_t)target_col;

        /* Check other data disks */
        uint32_t failed_other_col = UINT32_MAX;
        uint32_t failed_other_count = 0;

        for (uint32_t k = 0; k < raid->num_data_disks; k++) {
            if (k == x)
                continue;
            uint32_t dk = get_stripe_data_disk(raid, stripe, k);
            if (raid->disks[dk].is_failed || raid->disks[dk].dev == NULL) {
                failed_other_count++;
                failed_other_col = k;
            }
        }

        if (p_healthy && failed_other_count == 0) {
            /* Case 1: P survives and all other data disks survive -> XOR */
            st = bf_dev_read_blocks(raid->disks[p_disk].dev, disk_lba, 1, out_block);
            if (st == BF_STATUS_OK) {
                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    if (k == x)
                        continue;
                    uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                    st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                    if (st != BF_STATUS_OK)
                        break;
                    for (uint32_t b = 0; b < bs; b++)
                        out_block[b] ^= tmp_buf[b];
                }
            }
        } else if (!p_healthy && q_healthy && failed_other_count == 0) {
            /* Case 2: P failed, Q survives, and all other data disks survive */
            st = bf_dev_read_blocks(raid->disks[q_disk].dev, disk_lba, 1, q_prime);
            if (st == BF_STATUS_OK) {
                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    if (k == x)
                        continue;
                    uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                    st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                    if (st != BF_STATUS_OK)
                        break;
                    bf_gf8_vec_mul_add(q_prime, tmp_buf, bf_gf8_pow2(k), bs);
                }
                if (st == BF_STATUS_OK) {
                    uint8_t gx_inv = bf_gf8_inv(bf_gf8_pow2(x));
                    bf_gf8_vec_mul(out_block, q_prime, gx_inv, bs);
                }
            }
        } else if (p_healthy && q_healthy && failed_other_count == 1) {
            /* Case 3: Both P and Q survive, two data disks (x and y) failed */
            uint32_t y = failed_other_col;
            st = bf_dev_read_blocks(raid->disks[p_disk].dev, disk_lba, 1, p_prime);
            if (st == BF_STATUS_OK) {
                st = bf_dev_read_blocks(raid->disks[q_disk].dev, disk_lba, 1, q_prime);
            }
            if (st == BF_STATUS_OK) {
                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    if (k == x || k == y)
                        continue;
                    uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                    st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                    if (st != BF_STATUS_OK)
                        break;
                    for (uint32_t b = 0; b < bs; b++)
                        p_prime[b] ^= tmp_buf[b];
                    bf_gf8_vec_mul_add(q_prime, tmp_buf, bf_gf8_pow2(k), bs);
                }
                if (st == BF_STATUS_OK) {
                    uint8_t gx = bf_gf8_pow2(x);
                    uint8_t gy = bf_gf8_pow2(y);
                    uint8_t denom = bf_gf8_add(gx, gy);
                    uint8_t denom_inv = bf_gf8_inv(denom);
                    for (size_t b = 0; b < bs; b++) {
                        uint8_t num = bf_gf8_add(bf_gf8_mul(gy, p_prime[b]), q_prime[b]);
                        out_block[b] = bf_gf8_mul(num, denom_inv);
                    }
                }
            }
        } else {
            st = BF_ERR_IO;
        }
    } else if (target_disk == p_disk) {
        /* Target is P parity disk */
        uint32_t failed_data_col = UINT32_MAX;
        uint32_t failed_data_count = 0;
        for (uint32_t k = 0; k < raid->num_data_disks; k++) {
            uint32_t dk = get_stripe_data_disk(raid, stripe, k);
            if (raid->disks[dk].is_failed || raid->disks[dk].dev == NULL) {
                failed_data_count++;
                failed_data_col = k;
            }
        }
        if (failed_data_count == 0) {
            memset(out_block, 0, bs);
            for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                if (st != BF_STATUS_OK)
                    break;
                for (uint32_t b = 0; b < bs; b++)
                    out_block[b] ^= tmp_buf[b];
            }
        } else if (failed_data_count == 1 && q_healthy) {
            /* Recover missing data disk via Q first */
            uint32_t y = failed_data_col;
            st = bf_dev_read_blocks(raid->disks[q_disk].dev, disk_lba, 1, q_prime);
            if (st == BF_STATUS_OK) {
                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    if (k == y)
                        continue;
                    uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                    st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                    if (st != BF_STATUS_OK)
                        break;
                    bf_gf8_vec_mul_add(q_prime, tmp_buf, bf_gf8_pow2(k), bs);
                }
                if (st == BF_STATUS_OK) {
                    uint8_t gy_inv = bf_gf8_inv(bf_gf8_pow2(y));
                    bf_gf8_vec_mul(p_prime, q_prime, gy_inv, bs);
                    memset(out_block, 0, bs);
                    for (uint32_t b = 0; b < bs; b++)
                        out_block[b] ^= p_prime[b];
                    for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                        if (k == y)
                            continue;
                        uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                        st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                        if (st != BF_STATUS_OK)
                            break;
                        for (uint32_t b = 0; b < bs; b++)
                            out_block[b] ^= tmp_buf[b];
                    }
                }
            }
        } else {
            st = BF_ERR_IO;
        }
    } else if (target_disk == q_disk) {
        /* Target is Q parity disk */
        uint32_t failed_data_col = UINT32_MAX;
        uint32_t failed_data_count = 0;
        for (uint32_t k = 0; k < raid->num_data_disks; k++) {
            uint32_t dk = get_stripe_data_disk(raid, stripe, k);
            if (raid->disks[dk].is_failed || raid->disks[dk].dev == NULL) {
                failed_data_count++;
                failed_data_col = k;
            }
        }
        if (failed_data_count == 0) {
            memset(out_block, 0, bs);
            for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                if (st != BF_STATUS_OK)
                    break;
                bf_gf8_vec_mul_add(out_block, tmp_buf, bf_gf8_pow2(k), bs);
            }
        } else if (failed_data_count == 1 && p_healthy) {
            /* Recover missing data disk via P first */
            uint32_t y = failed_data_col;
            st = bf_dev_read_blocks(raid->disks[p_disk].dev, disk_lba, 1, p_prime);
            if (st == BF_STATUS_OK) {
                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    if (k == y)
                        continue;
                    uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                    st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                    if (st != BF_STATUS_OK)
                        break;
                    for (uint32_t b = 0; b < bs; b++)
                        p_prime[b] ^= tmp_buf[b];
                }
                if (st == BF_STATUS_OK) {
                    memset(out_block, 0, bs);
                    bf_gf8_vec_mul_add(out_block, p_prime, bf_gf8_pow2(y), bs);
                    for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                        if (k == y)
                            continue;
                        uint32_t dk = get_stripe_data_disk(raid, stripe, k);
                        st = bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, tmp_buf);
                        if (st != BF_STATUS_OK)
                            break;
                        bf_gf8_vec_mul_add(out_block, tmp_buf, bf_gf8_pow2(k), bs);
                    }
                }
            }
        } else {
            st = BF_ERR_IO;
        }
    } else {
        st = BF_ERR_IO;
    }

    if (st == BF_STATUS_OK) {
        raid->stats.degraded_reads++;
        raid->stats.reconstructed_bytes += bs;
    }

    free(tmp_buf);
    free(p_prime);
    free(q_prime);
    return st;
}

/* ========================================================================== */
/* Block Device Operations Dispatch Table                                     */
/* ========================================================================== */

static bf_status_t raid_read_single_block(bf_raid_t *raid, uint64_t lba, void *buf)
{
    bf_raid_loc_t loc;
    map_lba(raid, lba, &loc);

    if (raid->level == BF_RAID_0) {
        if (raid->disks[loc.disk_idx].is_failed || raid->disks[loc.disk_idx].dev == NULL) {
            return BF_ERR_IO;
        }
        return bf_dev_read_blocks(raid->disks[loc.disk_idx].dev, loc.disk_lba, 1, buf);
    }

    if (raid->level == BF_RAID_1) {
        /* Round-robin across healthy mirrors */
        uint32_t attempts = 0;
        while (attempts < raid->num_disks) {
            uint32_t d = (raid->r1_rr_counter++) % raid->num_disks;
            attempts++;
            if (!raid->disks[d].is_failed && raid->disks[d].dev != NULL) {
                return bf_dev_read_blocks(raid->disks[d].dev, loc.disk_lba, 1, buf);
            }
        }
        return BF_ERR_IO;
    }

    if (raid->level == BF_RAID_5) {
        if (!raid->disks[loc.disk_idx].is_failed && raid->disks[loc.disk_idx].dev != NULL) {
            return bf_dev_read_blocks(raid->disks[loc.disk_idx].dev, loc.disk_lba, 1, buf);
        }
        return reconstruct_block_raid5(raid, &loc, (uint8_t *)buf);
    }

    if (raid->level == BF_RAID_6) {
        if (!raid->disks[loc.disk_idx].is_failed && raid->disks[loc.disk_idx].dev != NULL) {
            return bf_dev_read_blocks(raid->disks[loc.disk_idx].dev, loc.disk_lba, 1, buf);
        }
        return reconstruct_block_raid6(raid, &loc, (uint8_t *)buf);
    }

    return BF_ERR_UNSUPPORTED;
}

/**
 * Writes one block to a member disk of a redundant array. A member that is
 * already failed counts as a degraded write; a member whose write fails is
 * ejected (marked failed), as Linux md does, so later reads reconstruct from
 * the surviving disks instead of returning stale data.
 *
 * @return true if the block reached the member disk.
 */
static bool raid_write_member(bf_raid_t *raid, uint32_t disk, uint64_t disk_lba, const void *buf)
{
    if (raid->disks[disk].is_failed || raid->disks[disk].dev == NULL) {
        return false;
    }
    if (bf_dev_write_blocks(raid->disks[disk].dev, disk_lba, 1, buf) != BF_STATUS_OK) {
        raid->disks[disk].is_failed = true;
        raid->stats.degraded_writes++;
        return false;
    }
    return true;
}

static bf_status_t raid_write_single_block(bf_raid_t *raid, uint64_t lba, const void *buf)
{
    bf_raid_loc_t loc;
    map_lba(raid, lba, &loc);
    uint32_t bs = raid->block_size;

    if (raid->level == BF_RAID_0) {
        if (raid->disks[loc.disk_idx].is_failed || raid->disks[loc.disk_idx].dev == NULL) {
            return BF_ERR_IO;
        }
        return bf_dev_write_blocks(raid->disks[loc.disk_idx].dev, loc.disk_lba, 1, buf);
    }

    if (raid->level == BF_RAID_1) {
        /* Write to all healthy mirrors */
        uint32_t successes = 0;
        for (uint32_t d = 0; d < raid->num_disks; d++) {
            if (!raid->disks[d].is_failed && raid->disks[d].dev != NULL) {
                bf_status_t st = bf_dev_write_blocks(raid->disks[d].dev, loc.disk_lba, 1, buf);
                if (st == BF_STATUS_OK) {
                    successes++;
                }
            }
        }
        return (successes > 0) ? BF_STATUS_OK : BF_ERR_IO;
    }

    if (raid->level == BF_RAID_5) {
        /* Read-Modify-Write (RMW) Parity Update */
        uint8_t *old_data = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *old_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *new_p = (uint8_t *)aligned_block_alloc(bs, bs);
        if (old_data == NULL || old_p == NULL || new_p == NULL) {
            free(old_data);
            free(old_p);
            free(new_p);
            return BF_ERR_NO_MEM;
        }

        /* Read old data if disk is healthy; if degraded, reconstruct old data */
        bf_status_t st = raid_read_single_block(raid, lba, old_data);
        if (st != BF_STATUS_OK) {
            memset(old_data, 0, bs);
        }

        /* Read old parity */
        uint64_t p_lba = loc.stripe_idx * raid->chunk_blocks + (loc.disk_lba % raid->chunk_blocks);
        if (!raid->disks[loc.p_disk].is_failed && raid->disks[loc.p_disk].dev != NULL) {
            st = bf_dev_read_blocks(raid->disks[loc.p_disk].dev, p_lba, 1, old_p);
            if (st != BF_STATUS_OK) {
                memset(old_p, 0, bs);
            }
        } else {
            memset(old_p, 0, bs);
        }

        /* P_new = P_old ^ D_old ^ D_new */
        const uint8_t *new_data = (const uint8_t *)buf;
        for (uint32_t b = 0; b < bs; b++) {
            new_p[b] = old_p[b] ^ old_data[b] ^ new_data[b];
        }

        /* Write new data to target disk (if healthy) */
        if (raid->disks[loc.disk_idx].is_failed || raid->disks[loc.disk_idx].dev == NULL) {
            raid->stats.degraded_writes++;
        } else {
            (void)raid_write_member(raid, loc.disk_idx, loc.disk_lba, new_data);
        }

        /* Write new parity to parity disk (if healthy) */
        (void)raid_write_member(raid, loc.p_disk, p_lba, new_p);

        free(old_data);
        free(old_p);
        free(new_p);
        /* Data survives as long as the array is still within its redundancy */
        return (compute_raid_state(raid) == BF_RAID_STATE_FAILED) ? BF_ERR_IO : BF_STATUS_OK;
    }

    if (raid->level == BF_RAID_6) {
        /* Dual-Parity RMW: update P and Q */
        uint8_t *old_data = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *old_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *old_q = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *new_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *new_q = (uint8_t *)aligned_block_alloc(bs, bs);

        if (old_data == NULL || old_p == NULL || old_q == NULL || new_p == NULL || new_q == NULL) {
            free(old_data);
            free(old_p);
            free(old_q);
            free(new_p);
            free(new_q);
            return BF_ERR_NO_MEM;
        }

        bf_status_t st = raid_read_single_block(raid, lba, old_data);
        if (st != BF_STATUS_OK) {
            memset(old_data, 0, bs);
        }

        uint64_t parity_lba =
            loc.stripe_idx * raid->chunk_blocks + (loc.disk_lba % raid->chunk_blocks);
        if (!raid->disks[loc.p_disk].is_failed && raid->disks[loc.p_disk].dev != NULL) {
            if (bf_dev_read_blocks(raid->disks[loc.p_disk].dev, parity_lba, 1, old_p) !=
                BF_STATUS_OK) {
                memset(old_p, 0, bs);
            }
        } else {
            memset(old_p, 0, bs);
        }

        if (!raid->disks[loc.q_disk].is_failed && raid->disks[loc.q_disk].dev != NULL) {
            if (bf_dev_read_blocks(raid->disks[loc.q_disk].dev, parity_lba, 1, old_q) !=
                BF_STATUS_OK) {
                memset(old_q, 0, bs);
            }
        } else {
            memset(old_q, 0, bs);
        }

        /* Calculate delta data */
        const uint8_t *new_data = (const uint8_t *)buf;
        uint8_t coeff = bf_gf8_pow2(loc.data_col);

        for (uint32_t b = 0; b < bs; b++) {
            uint8_t delta = old_data[b] ^ new_data[b];
            new_p[b] = old_p[b] ^ delta;
            new_q[b] = old_q[b] ^ bf_gf8_mul(delta, coeff);
        }

        if (raid->disks[loc.disk_idx].is_failed || raid->disks[loc.disk_idx].dev == NULL) {
            raid->stats.degraded_writes++;
        } else {
            (void)raid_write_member(raid, loc.disk_idx, loc.disk_lba, new_data);
        }

        (void)raid_write_member(raid, loc.p_disk, parity_lba, new_p);
        (void)raid_write_member(raid, loc.q_disk, parity_lba, new_q);

        free(old_data);
        free(old_p);
        free(old_q);
        free(new_p);
        free(new_q);
        return (compute_raid_state(raid) == BF_RAID_STATE_FAILED) ? BF_ERR_IO : BF_STATUS_OK;
    }

    return BF_ERR_UNSUPPORTED;
}

static bf_status_t raid_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                    void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    bf_raid_t *raid = (bf_raid_t *)dev->backend_priv;
    if (lba + num_blocks > raid->logical_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&raid->lock);
    bf_raid_state_t state = compute_raid_state(raid);
    if (state == BF_RAID_STATE_FAILED) {
        pthread_mutex_unlock(&raid->lock);
        return BF_ERR_IO;
    }

    uint8_t *dst = (uint8_t *)buf;
    for (uint32_t i = 0; i < num_blocks; i++) {
        bf_status_t st = raid_read_single_block(raid, lba + i, dst + (size_t)i * raid->block_size);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&raid->lock);
            return st;
        }
    }

    raid->stats.read_ops += num_blocks;
    pthread_mutex_unlock(&raid->lock);
    return BF_STATUS_OK;
}

static bf_status_t raid_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     const void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    bf_raid_t *raid = (bf_raid_t *)dev->backend_priv;
    if (lba + num_blocks > raid->logical_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&raid->lock);
    bf_raid_state_t state = compute_raid_state(raid);
    if (state == BF_RAID_STATE_FAILED) {
        pthread_mutex_unlock(&raid->lock);
        return BF_ERR_IO;
    }

    const uint8_t *src = (const uint8_t *)buf;
    for (uint32_t i = 0; i < num_blocks; i++) {
        bf_status_t st = raid_write_single_block(raid, lba + i, src + (size_t)i * raid->block_size);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&raid->lock);
            return st;
        }
    }

    raid->stats.write_ops += num_blocks;
    pthread_mutex_unlock(&raid->lock);
    return BF_STATUS_OK;
}

static bf_status_t raid_flush(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    bf_raid_t *raid = (bf_raid_t *)dev->backend_priv;

    pthread_mutex_lock(&raid->lock);
    for (uint32_t i = 0; i < raid->num_disks; i++) {
        if (!raid->disks[i].is_failed && raid->disks[i].dev != NULL) {
            if (bf_dev_flush(raid->disks[i].dev) != BF_STATUS_OK) {
                /* Cannot guarantee durability on this member: eject it */
                raid->disks[i].is_failed = true;
            }
        }
    }
    bf_status_t st = (compute_raid_state(raid) == BF_RAID_STATE_FAILED) ? BF_ERR_IO : BF_STATUS_OK;
    pthread_mutex_unlock(&raid->lock);
    return st;
}

static bf_status_t raid_close(bf_block_device_t *dev)
{
    if (dev != NULL) {
        dev->is_open = false;
    }
    return BF_STATUS_OK;
}

static void raid_bdev_destroy(bf_block_device_t *dev)
{
    if (dev != NULL) {
        bf_raid_t *raid = (bf_raid_t *)dev->backend_priv;
        bf_raid_destroy(raid);
    }
}

/* ========================================================================== */
/* Rebuild Worker Thread                                                      */
/* ========================================================================== */

static void *raid_rebuild_worker(void *arg)
{
    bf_raid_t *raid = (bf_raid_t *)arg;
    uint32_t bs = raid->block_size;
    uint8_t *rec_buf = (uint8_t *)aligned_block_alloc(bs, bs);
    bool write_failed = false;

    if (rec_buf == NULL) {
        pthread_mutex_lock(&raid->lock);
        raid->rebuild_active = false;
        pthread_cond_broadcast(&raid->rebuild_cond);
        pthread_mutex_unlock(&raid->lock);
        return NULL;
    }

    for (uint64_t s = 0; s < raid->total_stripes; s++) {
        pthread_mutex_lock(&raid->lock);
        if (!raid->rebuild_active) {
            pthread_mutex_unlock(&raid->lock);
            break;
        }

        uint32_t target_disk = raid->rebuild_target_disk;
        for (uint32_t c = 0; c < raid->chunk_blocks; c++) {
            uint64_t disk_lba = s * raid->chunk_blocks + c;

            bf_raid_loc_t loc;
            loc.stripe_idx = s;
            loc.disk_idx = target_disk;
            loc.disk_lba = disk_lba;
            get_stripe_parity_disks(raid, s, &loc.p_disk, &loc.q_disk);
            int32_t c_col = get_data_col_for_disk(raid, s, target_disk);
            loc.data_col = (c_col >= 0) ? (uint32_t)c_col : 0;

            bf_status_t st = BF_STATUS_OK;
            if (raid->level == BF_RAID_1) {
                /* Copy directly from any surviving mirror */
                for (uint32_t m = 0; m < raid->num_disks; m++) {
                    if (m != target_disk && !raid->disks[m].is_failed &&
                        raid->disks[m].dev != NULL) {
                        st = bf_dev_read_blocks(raid->disks[m].dev, disk_lba, 1, rec_buf);
                        break;
                    }
                }
            } else if (raid->level == BF_RAID_5) {
                st = reconstruct_block_raid5(raid, &loc, rec_buf);
            } else if (raid->level == BF_RAID_6) {
                st = reconstruct_block_raid6(raid, &loc, rec_buf);
            }

            if (st == BF_STATUS_OK && raid->disks[target_disk].dev != NULL) {
                if (bf_dev_write_blocks(raid->disks[target_disk].dev, disk_lba, 1, rec_buf) !=
                    BF_STATUS_OK) {
                    write_failed = true;
                }
            }
        }

        raid->stats.rebuild_progress_pct = ((s + 1ULL) * 100ULL) / raid->total_stripes;
        pthread_mutex_unlock(&raid->lock);
    }

    free(rec_buf);

    pthread_mutex_lock(&raid->lock);
    /* A replacement disk that rejected rebuild writes stays failed (not trusted) */
    raid->disks[raid->rebuild_target_disk].is_failed = write_failed;
    raid->disks[raid->rebuild_target_disk].is_rebuilding = false;
    raid->rebuild_active = false;
    raid->stats.rebuild_progress_pct = 100ULL;
    pthread_cond_broadcast(&raid->rebuild_cond);
    pthread_mutex_unlock(&raid->lock);

    return NULL;
}

/* ========================================================================== */
/* Public RAID Management API                                                 */
/* ========================================================================== */

bf_status_t bf_raid_create(const bf_raid_config_t *cfg, bf_raid_t **out_raid,
                           bf_block_device_t **out_dev)
{
    if (cfg == NULL || out_raid == NULL || cfg->num_disks < 2 ||
        cfg->num_disks > BF_RAID_MAX_DISKS) {
        return BF_ERR_INVALID_ARG;
    }

    if (cfg->level == BF_RAID_5 && cfg->num_disks < 3) {
        return BF_ERR_INVALID_ARG;
    }
    if (cfg->level == BF_RAID_6 && cfg->num_disks < 4) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t chunk_sz =
        (cfg->chunk_size_bytes != 0) ? cfg->chunk_size_bytes : BF_RAID_DEFAULT_CHUNK_SIZE;
    uint32_t block_sz = bf_dev_get_block_size(cfg->disks[0]);
    if (chunk_sz < block_sz || (chunk_sz % block_sz != 0)) {
        return BF_ERR_ALIGNMENT;
    }

    uint64_t min_blocks = bf_dev_get_total_blocks(cfg->disks[0]);
    for (uint32_t i = 1; i < cfg->num_disks; i++) {
        if (cfg->disks[i] == NULL) {
            return BF_ERR_INVALID_ARG;
        }
        if (bf_dev_get_block_size(cfg->disks[i]) != block_sz) {
            return BF_ERR_ALIGNMENT;
        }
        uint64_t b = bf_dev_get_total_blocks(cfg->disks[i]);
        if (b < min_blocks) {
            min_blocks = b;
        }
    }

    bf_raid_t *raid = (bf_raid_t *)calloc(1, sizeof(bf_raid_t));
    if (raid == NULL) {
        return BF_ERR_NO_MEM;
    }

    pthread_mutex_init(&raid->lock, NULL);
    pthread_cond_init(&raid->rebuild_cond, NULL);

    raid->level = cfg->level;
    raid->chunk_size = chunk_sz;
    raid->chunk_blocks = chunk_sz / block_sz;
    raid->num_disks = cfg->num_disks;
    raid->block_size = block_sz;
    raid->take_ownership = cfg->take_ownership;

    for (uint32_t i = 0; i < cfg->num_disks; i++) {
        raid->disks[i].dev = cfg->disks[i];
        raid->disks[i].is_failed = false;
        raid->disks[i].is_rebuilding = false;
    }

    raid->total_stripes = min_blocks / raid->chunk_blocks;

    if (cfg->level == BF_RAID_0) {
        raid->num_data_disks = cfg->num_disks;
        raid->logical_blocks = raid->total_stripes * raid->chunk_blocks * raid->num_data_disks;
    } else if (cfg->level == BF_RAID_1) {
        raid->num_data_disks = 1;
        raid->logical_blocks = raid->total_stripes * raid->chunk_blocks;
    } else if (cfg->level == BF_RAID_5) {
        raid->num_data_disks = cfg->num_disks - 1U;
        raid->logical_blocks = raid->total_stripes * raid->chunk_blocks * raid->num_data_disks;
    } else if (cfg->level == BF_RAID_6) {
        raid->num_data_disks = cfg->num_disks - 2U;
        raid->logical_blocks = raid->total_stripes * raid->chunk_blocks * raid->num_data_disks;
    }

    /* Initialize virtual block device handle */
    raid->bdev.ops = &s_raid_device_ops;
    raid->bdev.total_blocks = raid->logical_blocks;
    raid->bdev.block_size = block_sz;
    raid->bdev.flags = 0;
    raid->bdev.is_open = true;
    raid->bdev.backend_priv = raid;

    *out_raid = raid;
    if (out_dev != NULL) {
        *out_dev = &raid->bdev;
    }

    return BF_STATUS_OK;
}

bf_block_device_t *bf_raid_get_block_device(bf_raid_t *raid)
{
    return (raid != NULL) ? &raid->bdev : NULL;
}

bf_status_t bf_raid_get_state(const bf_raid_t *raid, bf_raid_state_t *out_state)
{
    if (raid == NULL || out_state == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    bf_raid_t *non_const = (bf_raid_t *)raid;
    pthread_mutex_lock(&non_const->lock);
    *out_state = compute_raid_state(raid);
    pthread_mutex_unlock(&non_const->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_raid_fail_disk(bf_raid_t *raid, uint32_t disk_idx)
{
    if (raid == NULL || disk_idx >= raid->num_disks) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&raid->lock);
    raid->disks[disk_idx].is_failed = true;
    pthread_mutex_unlock(&raid->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_raid_replace_disk(bf_raid_t *raid, uint32_t disk_idx, bf_block_device_t *new_dev)
{
    if (raid == NULL || disk_idx >= raid->num_disks || new_dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&raid->lock);
    if (raid->take_ownership && raid->disks[disk_idx].dev != NULL) {
        bf_dev_destroy(raid->disks[disk_idx].dev);
    }
    raid->disks[disk_idx].dev = new_dev;
    raid->disks[disk_idx].is_failed = true; /* Marked degraded until rebuilt */
    raid->disks[disk_idx].is_rebuilding = false;
    pthread_mutex_unlock(&raid->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_raid_rebuild_start(bf_raid_t *raid, uint32_t target_disk_idx)
{
    if (raid == NULL || target_disk_idx >= raid->num_disks) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&raid->lock);
    if (raid->rebuild_active) {
        pthread_mutex_unlock(&raid->lock);
        return BF_ERR_BUSY;
    }
    if (raid->disks[target_disk_idx].dev == NULL) {
        pthread_mutex_unlock(&raid->lock);
        return BF_ERR_INVALID_ARG;
    }

    raid->rebuild_active = true;
    raid->rebuild_target_disk = target_disk_idx;
    raid->disks[target_disk_idx].is_rebuilding = true;
    raid->stats.rebuild_progress_pct = 0;

    pthread_create(&raid->rebuild_thread, NULL, raid_rebuild_worker, raid);
    raid->rebuild_thread_started = true;
    pthread_mutex_unlock(&raid->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_raid_rebuild_wait(bf_raid_t *raid)
{
    if (raid == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&raid->lock);
    while (raid->rebuild_active) {
        pthread_cond_wait(&raid->rebuild_cond, &raid->lock);
    }
    bool thread_started = raid->rebuild_thread_started;
    pthread_t thread = raid->rebuild_thread;
    raid->rebuild_thread_started = false;
    pthread_mutex_unlock(&raid->lock);

    if (thread_started) {
        pthread_join(thread, NULL);
    }

    return BF_STATUS_OK;
}

bf_status_t bf_raid_scrub(bf_raid_t *raid, uint64_t *out_corrected_blocks)
{
    if (raid == NULL || out_corrected_blocks == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&raid->lock);
    uint64_t corrected = 0;
    uint32_t bs = raid->block_size;

    if (raid->level == BF_RAID_5) {
        uint8_t *data_buf = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *comp_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *read_p = (uint8_t *)aligned_block_alloc(bs, bs);

        if (data_buf == NULL || comp_p == NULL || read_p == NULL) {
            free(data_buf);
            free(comp_p);
            free(read_p);
            pthread_mutex_unlock(&raid->lock);
            return BF_ERR_NO_MEM;
        }

        for (uint64_t s = 0; s < raid->total_stripes; s++) {
            uint32_t p_disk =
                (uint32_t)((raid->num_disks - 1U - (s % raid->num_disks)) % raid->num_disks);
            for (uint32_t c = 0; c < raid->chunk_blocks; c++) {
                uint64_t disk_lba = s * raid->chunk_blocks + c;
                memset(comp_p, 0, bs);

                for (uint32_t d = 0; d < raid->num_disks; d++) {
                    if (d == p_disk)
                        continue;
                    if (!raid->disks[d].is_failed && raid->disks[d].dev != NULL) {
                        if (bf_dev_read_blocks(raid->disks[d].dev, disk_lba, 1, data_buf) ==
                            BF_STATUS_OK) {
                            for (uint32_t b = 0; b < bs; b++)
                                comp_p[b] ^= data_buf[b];
                        }
                    }
                }

                if (!raid->disks[p_disk].is_failed && raid->disks[p_disk].dev != NULL) {
                    if (bf_dev_read_blocks(raid->disks[p_disk].dev, disk_lba, 1, read_p) ==
                        BF_STATUS_OK) {
                        if (memcmp(comp_p, read_p, bs) != 0) {
                            /* Auto-repair parity */
                            if (raid_write_member(raid, p_disk, disk_lba, comp_p)) {
                                corrected++;
                            }
                        }
                    }
                }
            }
        }
        free(data_buf);
        free(comp_p);
        free(read_p);
    }

    if (raid->level == BF_RAID_6) {
        uint8_t *data_buf = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *comp_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *comp_q = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *read_p = (uint8_t *)aligned_block_alloc(bs, bs);
        uint8_t *read_q = (uint8_t *)aligned_block_alloc(bs, bs);

        if (data_buf == NULL || comp_p == NULL || comp_q == NULL || read_p == NULL ||
            read_q == NULL) {
            free(data_buf);
            free(comp_p);
            free(comp_q);
            free(read_p);
            free(read_q);
            pthread_mutex_unlock(&raid->lock);
            return BF_ERR_NO_MEM;
        }

        for (uint64_t s = 0; s < raid->total_stripes; s++) {
            uint32_t p_disk, q_disk;
            get_stripe_parity_disks(raid, s, &p_disk, &q_disk);
            for (uint32_t c = 0; c < raid->chunk_blocks; c++) {
                uint64_t disk_lba = s * raid->chunk_blocks + c;
                memset(comp_p, 0, bs);
                memset(comp_q, 0, bs);

                for (uint32_t k = 0; k < raid->num_data_disks; k++) {
                    uint32_t dk = get_stripe_data_disk(raid, s, k);
                    if (!raid->disks[dk].is_failed && raid->disks[dk].dev != NULL) {
                        if (bf_dev_read_blocks(raid->disks[dk].dev, disk_lba, 1, data_buf) ==
                            BF_STATUS_OK) {
                            for (uint32_t b = 0; b < bs; b++)
                                comp_p[b] ^= data_buf[b];
                            bf_gf8_vec_mul_add(comp_q, data_buf, bf_gf8_pow2(k), bs);
                        }
                    }
                }

                if (!raid->disks[p_disk].is_failed && raid->disks[p_disk].dev != NULL) {
                    if (bf_dev_read_blocks(raid->disks[p_disk].dev, disk_lba, 1, read_p) ==
                        BF_STATUS_OK) {
                        if (memcmp(comp_p, read_p, bs) != 0) {
                            if (raid_write_member(raid, p_disk, disk_lba, comp_p)) {
                                corrected++;
                            }
                        }
                    }
                }

                if (!raid->disks[q_disk].is_failed && raid->disks[q_disk].dev != NULL) {
                    if (bf_dev_read_blocks(raid->disks[q_disk].dev, disk_lba, 1, read_q) ==
                        BF_STATUS_OK) {
                        if (memcmp(comp_q, read_q, bs) != 0) {
                            if (raid_write_member(raid, q_disk, disk_lba, comp_q)) {
                                corrected++;
                            }
                        }
                    }
                }
            }
        }
        free(data_buf);
        free(comp_p);
        free(comp_q);
        free(read_p);
        free(read_q);
    }

    raid->stats.scrub_parity_mismatches += corrected;
    *out_corrected_blocks = corrected;
    pthread_mutex_unlock(&raid->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_raid_get_stats(const bf_raid_t *raid, bf_raid_stats_t *out_stats)
{
    if (raid == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    bf_raid_t *non_const = (bf_raid_t *)raid;
    pthread_mutex_lock(&non_const->lock);
    *out_stats = raid->stats;
    pthread_mutex_unlock(&non_const->lock);
    return BF_STATUS_OK;
}

void bf_raid_destroy(bf_raid_t *raid)
{
    if (raid == NULL) {
        return;
    }

    /* Wait for rebuild if active; nothing to report from a destructor */
    BF_IGNORE_STATUS(bf_raid_rebuild_wait(raid));

    if (raid->take_ownership) {
        for (uint32_t i = 0; i < raid->num_disks; i++) {
            if (raid->disks[i].dev != NULL) {
                bf_dev_destroy(raid->disks[i].dev);
                raid->disks[i].dev = NULL;
            }
        }
    }

    pthread_mutex_destroy(&raid->lock);
    pthread_cond_destroy(&raid->rebuild_cond);
    free(raid);
}
