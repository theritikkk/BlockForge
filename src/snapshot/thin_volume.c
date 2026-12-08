/**
 * @file thin_volume.c
 * @brief Thin-Provisioned Virtual Block Devices, Copy-on-Write Snapshots, and Zero-Copy Clones.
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
#include "blockforge/snapshot.h"
#include "snapshot_internal.h"

/* ========================================================================== */
/* Forward Declarations of Operations Tables                                 */
/* ========================================================================== */

static const bf_block_device_ops_t s_thin_volume_ops;
static const bf_block_device_ops_t s_snapshot_ops;
static const bf_block_device_ops_t s_clone_ops;

/* ========================================================================== */
/* Thin Volume Operations Table Implementation                                */
/* ========================================================================== */

static bf_status_t thin_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                    void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    bf_thin_volume_t *vol = (bf_thin_volume_t *)dev->backend_priv;
    if (lba + num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&vol->lock);
    uint32_t bs = dev->block_size;
    uint8_t *dst = (uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t cur_lba = lba + i;
        uint8_t *cur_buf = dst + ((size_t)i * bs);

        uint64_t phys_block = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_lookup(vol->map, cur_lba, &phys_block);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&vol->lock);
            return st;
        }

        if (phys_block == BF_BLOCK_UNMAPPED) {
            /* Sparse Read: unmapped virtual block reads as zero */
            memset(cur_buf, 0, bs);
            vol->stats.sparse_reads++;
        } else {
            st = bf_pool_read_block(vol->pool, phys_block, cur_buf);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&vol->lock);
                return st;
            }
        }
    }

    vol->stats.read_ops += num_blocks;
    pthread_mutex_unlock(&vol->lock);
    return BF_STATUS_OK;
}

static bf_status_t thin_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     const void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    bf_thin_volume_t *vol = (bf_thin_volume_t *)dev->backend_priv;
    if (lba + num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&vol->lock);
    uint32_t bs = dev->block_size;
    const uint8_t *src = (const uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t cur_lba = lba + i;
        const uint8_t *cur_buf = src + ((size_t)i * bs);

        /* Zero-detection optimization */
        if (bf_is_buffer_all_zero(cur_buf, bs)) {
            uint64_t old_phys = BF_BLOCK_UNMAPPED;
            (void)bf_block_map_unmap(vol->map, cur_lba, &old_phys);
            if (old_phys != BF_BLOCK_UNMAPPED) {
                (void)bf_pool_free_block(vol->pool, old_phys);
            }
            vol->stats.zero_blocks_deduped++;
            continue;
        }

        uint64_t phys_block = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_lookup(vol->map, cur_lba, &phys_block);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&vol->lock);
            return st;
        }

        if (phys_block == BF_BLOCK_UNMAPPED) {
            /* First write to unmapped block: allocate from pool */
            uint64_t new_phys = 0;
            st = bf_pool_alloc_block(vol->pool, &new_phys);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&vol->lock);
                return st;
            }

            st = bf_pool_write_block(vol->pool, new_phys, cur_buf);
            if (st != BF_STATUS_OK) {
                (void)bf_pool_free_block(vol->pool, new_phys);
                pthread_mutex_unlock(&vol->lock);
                return st;
            }

            st = bf_block_map_set(vol->map, cur_lba, new_phys);
            if (st != BF_STATUS_OK) {
                (void)bf_pool_free_block(vol->pool, new_phys);
                pthread_mutex_unlock(&vol->lock);
                return st;
            }
        } else {
            /* Block already mapped: check if shared with snapshot */
            uint32_t ref = bf_pool_get_block_ref(vol->pool, phys_block);
            if (ref == 1U) {
                /* Exclusively owned: overwrite directly */
                st = bf_pool_write_block(vol->pool, phys_block, cur_buf);
                if (st != BF_STATUS_OK) {
                    pthread_mutex_unlock(&vol->lock);
                    return st;
                }
            } else {
                /* Shared with snapshot (ref > 1): Copy-on-Write */
                uint64_t new_phys = 0;
                st = bf_pool_alloc_block(vol->pool, &new_phys);
                if (st != BF_STATUS_OK) {
                    pthread_mutex_unlock(&vol->lock);
                    return st;
                }

                st = bf_pool_write_block(vol->pool, new_phys, cur_buf);
                if (st != BF_STATUS_OK) {
                    (void)bf_pool_free_block(vol->pool, new_phys);
                    pthread_mutex_unlock(&vol->lock);
                    return st;
                }

                st = bf_block_map_set(vol->map, cur_lba, new_phys);
                if (st != BF_STATUS_OK) {
                    (void)bf_pool_free_block(vol->pool, new_phys);
                    pthread_mutex_unlock(&vol->lock);
                    return st;
                }

                (void)bf_pool_free_block(vol->pool, phys_block);
                bf_pool_record_cow(vol->pool);
                vol->stats.cow_triggers++;
            }
        }
    }

    vol->stats.write_ops += num_blocks;
    pthread_mutex_unlock(&vol->lock);
    return BF_STATUS_OK;
}

static bf_status_t thin_flush(bf_block_device_t *dev)
{
    if (dev == NULL)
        return BF_ERR_INVALID_ARG;
    bf_thin_volume_t *vol = (bf_thin_volume_t *)dev->backend_priv;
    if (vol->pool != NULL && vol->pool->dev != NULL && vol->pool->dev->ops != NULL &&
        vol->pool->dev->ops->flush != NULL) {
        return vol->pool->dev->ops->flush(vol->pool->dev);
    }
    return BF_STATUS_OK;
}

static bf_status_t thin_close(bf_block_device_t *dev)
{
    if (dev == NULL)
        return BF_ERR_INVALID_ARG;
    dev->is_open = false;
    return BF_STATUS_OK;
}

static void thin_destroy(bf_block_device_t *dev)
{
    if (dev == NULL)
        return;
    bf_thin_volume_destroy((bf_thin_volume_t *)dev->backend_priv);
}

static const bf_block_device_ops_t s_thin_volume_ops = {
    .read_blocks = thin_read_blocks,
    .write_blocks = thin_write_blocks,
    .flush = thin_flush,
    .close = thin_close,
    .destroy = thin_destroy,
};

/* ========================================================================== */
/* Public Thin Volume APIs                                                    */
/* ========================================================================== */

bf_status_t bf_thin_volume_create(bf_storage_pool_t *pool, const bf_volume_config_t *cfg,
                                  bf_thin_volume_t **out_vol)
{
    if (pool == NULL || cfg == NULL || out_vol == NULL || cfg->virtual_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    bf_thin_volume_t *vol = (bf_thin_volume_t *)calloc(1, sizeof(bf_thin_volume_t));
    if (vol == NULL) {
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = bf_block_map_create(cfg->virtual_blocks, &vol->map);
    if (st != BF_STATUS_OK) {
        free(vol);
        return st;
    }

    if (pthread_mutex_init(&vol->lock, NULL) != 0) {
        bf_block_map_destroy(vol->map, NULL);
        free(vol);
        return BF_ERR_INTERNAL;
    }

    vol->pool = pool;
    (void)snprintf(vol->name, sizeof(vol->name), "%s",
                   (cfg->name[0] != '\0') ? cfg->name : "thin_vol");

    vol->bdev.ops = &s_thin_volume_ops;
    vol->bdev.total_blocks = cfg->virtual_blocks;
    vol->bdev.block_size = pool->block_size;
    vol->bdev.flags = 0;
    vol->bdev.is_open = true;
    vol->bdev.backend_priv = vol;

    bf_pool_register_virtual(pool, cfg->virtual_blocks);
    *out_vol = vol;
    return BF_STATUS_OK;
}

bf_block_device_t *bf_thin_volume_get_bdev(bf_thin_volume_t *vol)
{
    return (vol != NULL) ? &vol->bdev : NULL;
}

bf_status_t bf_thin_volume_get_stats(const bf_thin_volume_t *vol, bf_volume_stats_t *out_stats)
{
    if (vol == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_thin_volume_t *non_const = (bf_thin_volume_t *)vol;
    pthread_mutex_lock(&non_const->lock);

    *out_stats = vol->stats;
    out_stats->virtual_blocks = vol->bdev.total_blocks;
    out_stats->mapped_blocks = vol->map->mapped_count;

    pthread_mutex_unlock(&non_const->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_thin_volume_discard(bf_thin_volume_t *vol, uint64_t lba, uint32_t num_blocks)
{
    if (vol == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (lba + num_blocks > vol->bdev.total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&vol->lock);
    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t old_phys = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_unmap(vol->map, lba + i, &old_phys);
        if (st == BF_STATUS_OK && old_phys != BF_BLOCK_UNMAPPED) {
            (void)bf_pool_free_block(vol->pool, old_phys);
            vol->stats.discard_blocks++;
        }
    }
    pthread_mutex_unlock(&vol->lock);
    return BF_STATUS_OK;
}

void bf_thin_volume_destroy(bf_thin_volume_t *vol)
{
    if (vol == NULL)
        return;

    pthread_mutex_lock(&vol->lock);
    bf_pool_unregister_virtual(vol->pool, vol->bdev.total_blocks);
    bf_block_map_destroy(vol->map, vol->pool);
    vol->map = NULL;
    pthread_mutex_unlock(&vol->lock);

    pthread_mutex_destroy(&vol->lock);
    free(vol);
}

/* ========================================================================== */
/* Snapshot Operations Table Implementation                                   */
/* ========================================================================== */

static bf_status_t snap_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                    void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    bf_snapshot_t *snap = (bf_snapshot_t *)dev->backend_priv;
    if (lba + num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&snap->lock);
    uint32_t bs = dev->block_size;
    uint8_t *dst = (uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t cur_lba = lba + i;
        uint8_t *cur_buf = dst + ((size_t)i * bs);

        uint64_t phys_block = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_lookup(snap->map, cur_lba, &phys_block);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&snap->lock);
            return st;
        }

        if (phys_block == BF_BLOCK_UNMAPPED) {
            memset(cur_buf, 0, bs);
        } else {
            st = bf_pool_read_block(snap->pool, phys_block, cur_buf);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&snap->lock);
                return st;
            }
        }
    }

    pthread_mutex_unlock(&snap->lock);
    return BF_STATUS_OK;
}

static bf_status_t snap_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     const void *buf)
{
    (void)dev;
    (void)lba;
    (void)num_blocks;
    (void)buf;
    return BF_ERR_UNSUPPORTED; /* Snapshots are strictly read-only */
}

static bf_status_t snap_flush(bf_block_device_t *dev)
{
    (void)dev;
    return BF_STATUS_OK;
}

static bf_status_t snap_close(bf_block_device_t *dev)
{
    if (dev == NULL)
        return BF_ERR_INVALID_ARG;
    dev->is_open = false;
    return BF_STATUS_OK;
}

static void snap_destroy(bf_block_device_t *dev)
{
    if (dev == NULL)
        return;
    bf_snapshot_destroy((bf_snapshot_t *)dev->backend_priv);
}

static const bf_block_device_ops_t s_snapshot_ops = {
    .read_blocks = snap_read_blocks,
    .write_blocks = snap_write_blocks,
    .flush = snap_flush,
    .close = snap_close,
    .destroy = snap_destroy,
};

/* ========================================================================== */
/* Public Snapshot APIs                                                       */
/* ========================================================================== */

bf_status_t bf_snapshot_create(bf_thin_volume_t *vol, const char *name, bf_snapshot_t **out_snap)
{
    if (vol == NULL || out_snap == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&vol->lock);

    bf_snapshot_t *snap = (bf_snapshot_t *)calloc(1, sizeof(bf_snapshot_t));
    if (snap == NULL) {
        pthread_mutex_unlock(&vol->lock);
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = bf_block_map_clone(vol->map, &snap->map);
    if (st != BF_STATUS_OK) {
        free(snap);
        pthread_mutex_unlock(&vol->lock);
        return st;
    }

    /* Increment references on all shared blocks */
    for (size_t i = 0; i < snap->map->l1_entries; i++) {
        uint64_t *leaf = snap->map->l1_table[i];
        if (leaf != NULL) {
            for (size_t j = 0; j < BF_BLOCK_MAP_L2_SIZE; j++) {
                uint64_t phys = leaf[j];
                if (phys != BF_BLOCK_UNMAPPED) {
                    (void)bf_pool_ref_block(vol->pool, phys);
                }
            }
        }
    }

    if (pthread_mutex_init(&snap->lock, NULL) != 0) {
        bf_block_map_destroy(snap->map, vol->pool);
        free(snap);
        pthread_mutex_unlock(&vol->lock);
        return BF_ERR_INTERNAL;
    }

    snap->pool = vol->pool;
    if (name != NULL && name[0] != '\0') {
        strncpy(snap->name, name, sizeof(snap->name) - 1U);
    } else {
        strncpy(snap->name, "snapshot", sizeof(snap->name) - 1U);
    }

    snap->bdev.ops = &s_snapshot_ops;
    snap->bdev.total_blocks = vol->bdev.total_blocks;
    snap->bdev.block_size = vol->bdev.block_size;
    snap->bdev.flags = BF_DEV_F_READONLY;
    snap->bdev.is_open = true;
    snap->bdev.backend_priv = snap;

    pthread_mutex_unlock(&vol->lock);
    *out_snap = snap;
    return BF_STATUS_OK;
}

bf_block_device_t *bf_snapshot_get_bdev(bf_snapshot_t *snap)
{
    return (snap != NULL) ? &snap->bdev : NULL;
}

bf_status_t bf_snapshot_rollback(bf_thin_volume_t *vol, const bf_snapshot_t *snap)
{
    if (vol == NULL || snap == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (vol->pool != snap->pool || vol->bdev.total_blocks != snap->bdev.total_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&vol->lock);
    bf_snapshot_t *non_const_snap = (bf_snapshot_t *)snap;
    pthread_mutex_lock(&non_const_snap->lock);

    /* Clone snapshot map to become volume's new live map */
    bf_block_map_t *new_live_map = NULL;
    bf_status_t st = bf_block_map_clone(snap->map, &new_live_map);
    if (st != BF_STATUS_OK) {
        pthread_mutex_unlock(&non_const_snap->lock);
        pthread_mutex_unlock(&vol->lock);
        return st;
    }

    /* Increment reference counts for newly cloned map */
    for (size_t i = 0; i < new_live_map->l1_entries; i++) {
        uint64_t *leaf = new_live_map->l1_table[i];
        if (leaf != NULL) {
            for (size_t j = 0; j < BF_BLOCK_MAP_L2_SIZE; j++) {
                uint64_t phys = leaf[j];
                if (phys != BF_BLOCK_UNMAPPED) {
                    (void)bf_pool_ref_block(vol->pool, phys);
                }
            }
        }
    }

    /* Release old live volume map */
    bf_block_map_destroy(vol->map, vol->pool);
    vol->map = new_live_map;

    pthread_mutex_unlock(&non_const_snap->lock);
    pthread_mutex_unlock(&vol->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_snapshot_diff(const bf_snapshot_t *snap1, const bf_snapshot_t *snap2,
                             uint64_t **out_changed_lbas, size_t *out_count)
{
    if (snap1 == NULL || snap2 == NULL || out_changed_lbas == NULL || out_count == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (snap1->bdev.total_blocks != snap2->bdev.total_blocks) {
        return BF_ERR_INVALID_ARG;
    }

    bf_snapshot_t *s1 = (bf_snapshot_t *)snap1;
    bf_snapshot_t *s2 = (bf_snapshot_t *)snap2;
    pthread_mutex_lock(&s1->lock);
    pthread_mutex_lock(&s2->lock);

    uint64_t total = snap1->bdev.total_blocks;
    size_t capacity = 64;
    size_t count = 0;
    uint64_t *diff_array = (uint64_t *)malloc(capacity * sizeof(uint64_t));
    if (diff_array == NULL) {
        pthread_mutex_unlock(&s2->lock);
        pthread_mutex_unlock(&s1->lock);
        return BF_ERR_NO_MEM;
    }

    for (uint64_t lba = 0; lba < total; lba++) {
        uint64_t p1 = BF_BLOCK_UNMAPPED;
        uint64_t p2 = BF_BLOCK_UNMAPPED;
        (void)bf_block_map_lookup(snap1->map, lba, &p1);
        (void)bf_block_map_lookup(snap2->map, lba, &p2);

        if (p1 != p2) {
            if (count >= capacity) {
                size_t new_cap = capacity * 2U;
                uint64_t *new_arr = (uint64_t *)realloc(diff_array, new_cap * sizeof(uint64_t));
                if (new_arr == NULL) {
                    free(diff_array);
                    pthread_mutex_unlock(&s2->lock);
                    pthread_mutex_unlock(&s1->lock);
                    return BF_ERR_NO_MEM;
                }
                diff_array = new_arr;
                capacity = new_cap;
            }
            diff_array[count++] = lba;
        }
    }

    pthread_mutex_unlock(&s2->lock);
    pthread_mutex_unlock(&s1->lock);

    *out_changed_lbas = diff_array;
    *out_count = count;
    return BF_STATUS_OK;
}

void bf_snapshot_destroy(bf_snapshot_t *snap)
{
    if (snap == NULL)
        return;

    pthread_mutex_lock(&snap->lock);
    bf_block_map_destroy(snap->map, snap->pool);
    snap->map = NULL;
    pthread_mutex_unlock(&snap->lock);

    pthread_mutex_destroy(&snap->lock);
    free(snap);
}

/* ========================================================================== */
/* Clone Operations Table Implementation                                      */
/* ========================================================================== */

static bf_status_t clone_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                     void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    bf_clone_t *clone = (bf_clone_t *)dev->backend_priv;
    if (lba + num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&clone->lock);
    uint32_t bs = dev->block_size;
    uint8_t *dst = (uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t cur_lba = lba + i;
        uint8_t *cur_buf = dst + ((size_t)i * bs);

        uint64_t phys_block = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_lookup(clone->map, cur_lba, &phys_block);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&clone->lock);
            return st;
        }

        if (phys_block == BF_BLOCK_UNMAPPED) {
            memset(cur_buf, 0, bs);
            clone->stats.sparse_reads++;
        } else {
            st = bf_pool_read_block(clone->pool, phys_block, cur_buf);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&clone->lock);
                return st;
            }
        }
    }

    clone->stats.read_ops += num_blocks;
    pthread_mutex_unlock(&clone->lock);
    return BF_STATUS_OK;
}

static bf_status_t clone_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                      const void *buf)
{
    if (dev == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    bf_clone_t *clone = (bf_clone_t *)dev->backend_priv;
    if (lba + num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    pthread_mutex_lock(&clone->lock);
    uint32_t bs = dev->block_size;
    const uint8_t *src = (const uint8_t *)buf;

    for (uint32_t i = 0; i < num_blocks; i++) {
        uint64_t cur_lba = lba + i;
        const uint8_t *cur_buf = src + ((size_t)i * bs);

        /* Zero-detection optimization */
        if (bf_is_buffer_all_zero(cur_buf, bs)) {
            uint64_t old_phys = BF_BLOCK_UNMAPPED;
            (void)bf_block_map_unmap(clone->map, cur_lba, &old_phys);
            if (old_phys != BF_BLOCK_UNMAPPED) {
                (void)bf_pool_free_block(clone->pool, old_phys);
            }
            clone->stats.zero_blocks_deduped++;
            continue;
        }

        uint64_t phys_block = BF_BLOCK_UNMAPPED;
        bf_status_t st = bf_block_map_lookup(clone->map, cur_lba, &phys_block);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&clone->lock);
            return st;
        }

        if (phys_block == BF_BLOCK_UNMAPPED) {
            /* First write: allocate from pool */
            uint64_t new_phys = 0;
            st = bf_pool_alloc_block(clone->pool, &new_phys);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&clone->lock);
                return st;
            }

            st = bf_pool_write_block(clone->pool, new_phys, cur_buf);
            if (st != BF_STATUS_OK) {
                (void)bf_pool_free_block(clone->pool, new_phys);
                pthread_mutex_unlock(&clone->lock);
                return st;
            }

            st = bf_block_map_set(clone->map, cur_lba, new_phys);
            if (st != BF_STATUS_OK) {
                (void)bf_pool_free_block(clone->pool, new_phys);
                pthread_mutex_unlock(&clone->lock);
                return st;
            }
        } else {
            /* Already mapped: check reference count */
            uint32_t ref = bf_pool_get_block_ref(clone->pool, phys_block);
            if (ref == 1U) {
                st = bf_pool_write_block(clone->pool, phys_block, cur_buf);
                if (st != BF_STATUS_OK) {
                    pthread_mutex_unlock(&clone->lock);
                    return st;
                }
            } else {
                /* Copy-on-Write */
                uint64_t new_phys = 0;
                st = bf_pool_alloc_block(clone->pool, &new_phys);
                if (st != BF_STATUS_OK) {
                    pthread_mutex_unlock(&clone->lock);
                    return st;
                }

                st = bf_pool_write_block(clone->pool, new_phys, cur_buf);
                if (st != BF_STATUS_OK) {
                    (void)bf_pool_free_block(clone->pool, new_phys);
                    pthread_mutex_unlock(&clone->lock);
                    return st;
                }

                st = bf_block_map_set(clone->map, cur_lba, new_phys);
                if (st != BF_STATUS_OK) {
                    (void)bf_pool_free_block(clone->pool, new_phys);
                    pthread_mutex_unlock(&clone->lock);
                    return st;
                }

                (void)bf_pool_free_block(clone->pool, phys_block);
                bf_pool_record_cow(clone->pool);
                clone->stats.cow_triggers++;
            }
        }
    }

    clone->stats.write_ops += num_blocks;
    pthread_mutex_unlock(&clone->lock);
    return BF_STATUS_OK;
}

static bf_status_t clone_flush(bf_block_device_t *dev)
{
    if (dev == NULL)
        return BF_ERR_INVALID_ARG;
    bf_clone_t *clone = (bf_clone_t *)dev->backend_priv;
    if (clone->pool != NULL && clone->pool->dev != NULL && clone->pool->dev->ops != NULL &&
        clone->pool->dev->ops->flush != NULL) {
        return clone->pool->dev->ops->flush(clone->pool->dev);
    }
    return BF_STATUS_OK;
}

static bf_status_t clone_close(bf_block_device_t *dev)
{
    if (dev == NULL)
        return BF_ERR_INVALID_ARG;
    dev->is_open = false;
    return BF_STATUS_OK;
}

static void clone_destroy(bf_block_device_t *dev)
{
    if (dev == NULL)
        return;
    bf_clone_destroy((bf_clone_t *)dev->backend_priv);
}

static const bf_block_device_ops_t s_clone_ops = {
    .read_blocks = clone_read_blocks,
    .write_blocks = clone_write_blocks,
    .flush = clone_flush,
    .close = clone_close,
    .destroy = clone_destroy,
};

/* ========================================================================== */
/* Public Clone APIs                                                          */
/* ========================================================================== */

bf_status_t bf_clone_create(bf_storage_pool_t *pool, const bf_snapshot_t *snap, const char *name,
                            bf_clone_t **out_clone)
{
    if (pool == NULL || snap == NULL || out_clone == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_snapshot_t *non_const_snap = (bf_snapshot_t *)snap;
    pthread_mutex_lock(&non_const_snap->lock);

    bf_clone_t *clone = (bf_clone_t *)calloc(1, sizeof(bf_clone_t));
    if (clone == NULL) {
        pthread_mutex_unlock(&non_const_snap->lock);
        return BF_ERR_NO_MEM;
    }

    bf_status_t st = bf_block_map_clone(snap->map, &clone->map);
    if (st != BF_STATUS_OK) {
        free(clone);
        pthread_mutex_unlock(&non_const_snap->lock);
        return st;
    }

    /* Increment reference counts for newly cloned branch */
    for (size_t i = 0; i < clone->map->l1_entries; i++) {
        uint64_t *leaf = clone->map->l1_table[i];
        if (leaf != NULL) {
            for (size_t j = 0; j < BF_BLOCK_MAP_L2_SIZE; j++) {
                uint64_t phys = leaf[j];
                if (phys != BF_BLOCK_UNMAPPED) {
                    (void)bf_pool_ref_block(pool, phys);
                }
            }
        }
    }

    if (pthread_mutex_init(&clone->lock, NULL) != 0) {
        bf_block_map_destroy(clone->map, pool);
        free(clone);
        pthread_mutex_unlock(&non_const_snap->lock);
        return BF_ERR_INTERNAL;
    }

    clone->pool = pool;
    if (name != NULL && name[0] != '\0') {
        strncpy(clone->name, name, sizeof(clone->name) - 1U);
    } else {
        strncpy(clone->name, "clone", sizeof(clone->name) - 1U);
    }

    clone->bdev.ops = &s_clone_ops;
    clone->bdev.total_blocks = snap->bdev.total_blocks;
    clone->bdev.block_size = pool->block_size;
    clone->bdev.flags = 0;
    clone->bdev.is_open = true;
    clone->bdev.backend_priv = clone;

    bf_pool_register_virtual(pool, snap->bdev.total_blocks);
    pthread_mutex_unlock(&non_const_snap->lock);

    *out_clone = clone;
    return BF_STATUS_OK;
}

bf_block_device_t *bf_clone_get_bdev(bf_clone_t *clone)
{
    return (clone != NULL) ? &clone->bdev : NULL;
}

bf_status_t bf_clone_get_stats(const bf_clone_t *clone, bf_volume_stats_t *out_stats)
{
    if (clone == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_clone_t *non_const = (bf_clone_t *)clone;
    pthread_mutex_lock(&non_const->lock);

    *out_stats = clone->stats;
    out_stats->virtual_blocks = clone->bdev.total_blocks;
    out_stats->mapped_blocks = clone->map->mapped_count;

    pthread_mutex_unlock(&non_const->lock);
    return BF_STATUS_OK;
}

void bf_clone_destroy(bf_clone_t *clone)
{
    if (clone == NULL)
        return;

    pthread_mutex_lock(&clone->lock);
    bf_pool_unregister_virtual(clone->pool, clone->bdev.total_blocks);
    bf_block_map_destroy(clone->map, clone->pool);
    clone->map = NULL;
    pthread_mutex_unlock(&clone->lock);

    pthread_mutex_destroy(&clone->lock);
    free(clone);
}
