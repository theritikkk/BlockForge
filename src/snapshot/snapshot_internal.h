/**
 * @file snapshot_internal.h
 * @brief Internal declarations for Storage Pool, Block Map, and Thin Volumes.
 */

#ifndef BLOCKFORGE_SNAPSHOT_INTERNAL_H
#define BLOCKFORGE_SNAPSHOT_INTERNAL_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Storage Pool Internal Definition                                           */
/* ========================================================================== */

struct bf_storage_pool {
    bf_block_device_t *dev;                   /**< Underlying block device */
    uint32_t           block_size;            /**< Logical sector size */
    uint64_t           total_physical_blocks; /**< Total allocatable blocks */
    uint64_t           allocated_blocks;      /**< Current active allocations */
    uint64_t           cow_allocations;       /**< Total CoW duplications */
    uint64_t           total_virt_provisioned;/**< Total virtual blocks provisioned across volumes */
    bool               take_ownership;        /**< Ownership flag */
    pthread_mutex_t    lock;                  /**< Pool mutex */
    uint8_t           *bitmap;                /**< Allocation bitmap (1 = allocated) */
    uint32_t          *ref_counts;            /**< Per-block reference count array */
};

/* ========================================================================== */
/* Hierarchical Block Map Internal Definition                                 */
/* ========================================================================== */

struct bf_block_map {
    uint64_t   virtual_blocks;  /**< Number of virtual blocks mapped */
    size_t     l1_entries;      /**< Size of L1 directory table */
    uint64_t **l1_table;        /**< Array of pointers to L2 leaf tables */
    uint64_t   mapped_count;    /**< Count of currently mapped blocks */
};

/* ========================================================================== */
/* Thin Volume Internal Definition                                            */
/* ========================================================================== */

struct bf_thin_volume {
    bf_block_device_t  bdev;                   /**< Common block device interface */
    bf_storage_pool_t *pool;                   /**< Backing storage pool */
    bf_block_map_t    *map;                    /**< Virtual-to-physical block map */
    char               name[BF_SNAP_NAME_MAX]; /**< Volume identifier */
    bf_volume_stats_t  stats;                  /**< Volume statistics */
    pthread_mutex_t    lock;                   /**< Volume serialization lock */
};

/* ========================================================================== */
/* Snapshot Internal Definition                                               */
/* ========================================================================== */

struct bf_snapshot {
    bf_block_device_t  bdev;                   /**< Read-only block device interface */
    bf_storage_pool_t *pool;                   /**< Shared storage pool */
    bf_block_map_t    *map;                    /**< Frozen point-in-time block map */
    char               name[BF_SNAP_NAME_MAX]; /**< Snapshot identifier */
    pthread_mutex_t    lock;                   /**< Snapshot lock */
};

/* ========================================================================== */
/* Writable Clone Internal Definition                                         */
/* ========================================================================== */

struct bf_clone {
    bf_block_device_t  bdev;                   /**< Writable block device interface */
    bf_storage_pool_t *pool;                   /**< Shared storage pool */
    bf_block_map_t    *map;                    /**< Private CoW block map */
    char               name[BF_SNAP_NAME_MAX]; /**< Clone identifier */
    bf_volume_stats_t  stats;                  /**< Clone statistics */
    pthread_mutex_t    lock;                   /**< Clone lock */
};

/* ========================================================================== */
/* Pool Helper Functions                                                      */
/* ========================================================================== */

bf_status_t bf_pool_alloc_block(bf_storage_pool_t *pool, uint64_t *out_phys_block);
bf_status_t bf_pool_ref_block(bf_storage_pool_t *pool, uint64_t phys_block);
bf_status_t bf_pool_free_block(bf_storage_pool_t *pool, uint64_t phys_block);
uint32_t    bf_pool_get_block_ref(bf_storage_pool_t *pool, uint64_t phys_block);
bf_status_t bf_pool_read_block(bf_storage_pool_t *pool, uint64_t phys_block, void *buf);
bf_status_t bf_pool_write_block(bf_storage_pool_t *pool, uint64_t phys_block, const void *buf);
void        bf_pool_register_virtual(bf_storage_pool_t *pool, uint64_t virt_blocks);
void        bf_pool_unregister_virtual(bf_storage_pool_t *pool, uint64_t virt_blocks);
void        bf_pool_record_cow(bf_storage_pool_t *pool);

/* ========================================================================== */
/* Block Map Helper Functions                                                 */
/* ========================================================================== */

bf_status_t bf_block_map_create(uint64_t virtual_blocks, bf_block_map_t **out_map);
bf_status_t bf_block_map_lookup(const bf_block_map_t *map, uint64_t lba, uint64_t *out_phys_block);
bf_status_t bf_block_map_set(bf_block_map_t *map, uint64_t lba, uint64_t phys_block);
bf_status_t bf_block_map_unmap(bf_block_map_t *map, uint64_t lba, uint64_t *out_old_phys);
bf_status_t bf_block_map_clone(const bf_block_map_t *src, bf_block_map_t **out_dst);
void        bf_block_map_destroy(bf_block_map_t *map, bf_storage_pool_t *pool_to_deref);

/* Helper to check if a memory block consists purely of zeroes */
bool bf_is_buffer_all_zero(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_SNAPSHOT_INTERNAL_H */
