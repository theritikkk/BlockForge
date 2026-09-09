/**
 * @file snapshot.h
 * @brief Copy-on-Write (CoW) Snapshots, Thin Provisioning, and Zero-Copy Clones Subsystem.
 */

#ifndef BLOCKFORGE_SNAPSHOT_H
#define BLOCKFORGE_SNAPSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Constants & Macro Definitions                                              */
/* ========================================================================== */

/** Sentinel value representing an unmapped virtual block in the block map. */
#define BF_BLOCK_UNMAPPED         ((uint64_t)UINT64_MAX)

/** Maximum length of volume, snapshot, or clone name. */
#define BF_SNAP_NAME_MAX          64U

/** Number of leaf entries in an L2 page table of the hierarchical block map. */
#define BF_BLOCK_MAP_L2_SIZE      1024U

/* ========================================================================== */
/* Data Structures & Configuration                                            */
/* ========================================================================== */

typedef struct bf_storage_pool bf_storage_pool_t;
typedef struct bf_block_map    bf_block_map_t;
typedef struct bf_thin_volume  bf_thin_volume_t;
typedef struct bf_snapshot     bf_snapshot_t;
typedef struct bf_clone        bf_clone_t;

/**
 * @brief Storage pool configuration defining physical allocation geometry.
 */
typedef struct bf_pool_config {
    bf_block_device_t *dev;                   /**< Underlying physical/virtual block device */
    uint32_t           block_size;            /**< Pool block size in bytes (must match dev->block_size) */
    uint64_t           total_physical_blocks; /**< Total physical blocks available in the pool */
    bool               take_ownership;        /**< If true, pool destroys dev on pool_destroy */
} bf_pool_config_t;

/**
 * @brief Physical storage pool allocation and utilization metrics.
 */
typedef struct bf_pool_stats {
    uint64_t total_blocks;        /**< Total physical capacity in blocks */
    uint64_t allocated_blocks;    /**< Number of physical blocks currently allocated */
    uint64_t free_blocks;         /**< Number of physical blocks remaining */
    uint64_t shared_blocks;       /**< Blocks shared across snapshots/clones (refcount > 1) */
    uint64_t cow_allocations;     /**< Total number of CoW block duplication allocations */
    double   overcommit_ratio;    /**< Ratio of total provisioned virtual blocks to physical */
} bf_pool_stats_t;

/**
 * @brief Thin-provisioned virtual volume provisioning configuration.
 */
typedef struct bf_volume_config {
    char     name[BF_SNAP_NAME_MAX]; /**< Volume identifier */
    uint64_t virtual_blocks;         /**< Provisioned logical capacity in blocks (can exceed pool) */
} bf_volume_config_t;

/**
 * @brief Thin volume telemetry and I/O metrics.
 */
typedef struct bf_volume_stats {
    uint64_t virtual_blocks;         /**< Total virtual capacity in blocks */
    uint64_t mapped_blocks;          /**< Currently allocated physical blocks for this volume */
    uint64_t read_ops;               /**< Total read block operations */
    uint64_t write_ops;              /**< Total write block operations */
    uint64_t sparse_reads;           /**< Reads to unmapped blocks returning zeroes without I/O */
    uint64_t cow_triggers;           /**< Writes that triggered Copy-on-Write block redirection */
    uint64_t zero_blocks_deduped;    /**< Writes of all-zeros optimized into unmapped blocks */
    uint64_t discard_blocks;         /**< Blocks freed via discard/TRIM space reclamation */
} bf_volume_stats_t;

/* ========================================================================== */
/* Physical Storage Pool Management APIs                                      */
/* ========================================================================== */

/**
 * @brief Creates a reference-counted physical storage pool over an underlying block device.
 *
 * @param cfg Pointer to pool configuration.
 * @param out_pool Receives the created storage pool instance.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_pool_create(const bf_pool_config_t *cfg, bf_storage_pool_t **out_pool);

/**
 * @brief Retrieves current physical utilization and overcommit statistics for a pool.
 *
 * @param pool Pointer to storage pool.
 * @param out_stats Receives the pool statistics.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_pool_get_stats(const bf_storage_pool_t *pool, bf_pool_stats_t *out_stats);

/**
 * @brief Destroys a physical storage pool and frees all pool resources.
 *
 * @param pool Pointer to storage pool.
 */
void bf_pool_destroy(bf_storage_pool_t *pool);

/* ========================================================================== */
/* Thin-Provisioned Virtual Volume APIs                                       */
/* ========================================================================== */

/**
 * @brief Provisions a new thin-provisioned virtual block device backed by a storage pool.
 *
 * @param pool Pointer to storage pool.
 * @param cfg Pointer to volume configuration.
 * @param out_vol Receives the provisioned thin volume instance.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_thin_volume_create(bf_storage_pool_t *pool,
                                  const bf_volume_config_t *cfg,
                                  bf_thin_volume_t **out_vol);

/**
 * @brief Obtains the unified bf_block_device_t interface for a thin volume.
 *
 * @param vol Pointer to thin volume.
 * @return Pointer to bf_block_device_t, or NULL if vol is invalid.
 */
bf_block_device_t *bf_thin_volume_get_bdev(bf_thin_volume_t *vol);

/**
 * @brief Retrieves performance and allocation statistics for a thin volume.
 *
 * @param vol Pointer to thin volume.
 * @param out_stats Receives volume statistics.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_thin_volume_get_stats(const bf_thin_volume_t *vol, bf_volume_stats_t *out_stats);

/**
 * @brief Discards/unmaps a contiguous range of blocks, reclaiming space to the physical pool.
 *
 * @param vol Pointer to thin volume.
 * @param lba Starting virtual logical block address.
 * @param num_blocks Number of contiguous blocks to unmap.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_thin_volume_discard(bf_thin_volume_t *vol, uint64_t lba, uint32_t num_blocks);

/**
 * @brief Destroys a thin volume and decrements references on all mapped blocks.
 *
 * @param vol Pointer to thin volume.
 */
void bf_thin_volume_destroy(bf_thin_volume_t *vol);

/* ========================================================================== */
/* Point-in-Time Snapshot APIs                                                */
/* ========================================================================== */

/**
 * @brief Creates an instantaneous read-only point-in-time snapshot of a thin volume.
 *
 * Snapshot creation executes in O(1) time by sharing block map leaves and incrementing
 * physical block reference counts.
 *
 * @param vol Pointer to source thin volume.
 * @param name Snapshot name identifier.
 * @param out_snap Receives the created snapshot instance.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_snapshot_create(bf_thin_volume_t *vol,
                               const char *name,
                               bf_snapshot_t **out_snap);

/**
 * @brief Obtains the read-only bf_block_device_t interface for a snapshot.
 *
 * @param snap Pointer to snapshot.
 * @return Pointer to bf_block_device_t, or NULL if snap is invalid.
 */
bf_block_device_t *bf_snapshot_get_bdev(bf_snapshot_t *snap);

/**
 * @brief Reverts a live thin volume to the exact state of a prior snapshot in O(1) time.
 *
 * @param vol Pointer to live thin volume.
 * @param snap Pointer to snapshot to revert to.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_snapshot_rollback(bf_thin_volume_t *vol, const bf_snapshot_t *snap);

/**
 * @brief Computes Change Block Tracking (CBT) delta between two snapshots.
 *
 * Returns an array of LBAs that were modified or newly mapped between snap1 and snap2.
 * The caller is responsible for freeing *out_changed_lbas via free().
 *
 * @param snap1 Pointer to baseline snapshot.
 * @param snap2 Pointer to subsequent snapshot.
 * @param out_changed_lbas Receives heap-allocated array of changed LBAs.
 * @param out_count Receives the number of changed LBAs.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_snapshot_diff(const bf_snapshot_t *snap1,
                             const bf_snapshot_t *snap2,
                             uint64_t **out_changed_lbas,
                             size_t *out_count);

/**
 * @brief Destroys a snapshot and releases references on its shared blocks.
 *
 * @param snap Pointer to snapshot.
 */
void bf_snapshot_destroy(bf_snapshot_t *snap);

/* ========================================================================== */
/* Writable Zero-Copy Clone APIs                                              */
/* ========================================================================== */

/**
 * @brief Creates an independent, writable zero-copy clone branched off a snapshot.
 *
 * The clone shares unchanged blocks with the parent snapshot and allocates private
 * physical blocks via Copy-on-Write only upon modification.
 *
 * @param pool Pointer to storage pool.
 * @param snap Pointer to source snapshot to branch from.
 * @param name Clone name identifier.
 * @param out_clone Receives the created writable clone instance.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_clone_create(bf_storage_pool_t *pool,
                            const bf_snapshot_t *snap,
                            const char *name,
                            bf_clone_t **out_clone);

/**
 * @brief Obtains the unified writable bf_block_device_t interface for a clone.
 *
 * @param clone Pointer to clone.
 * @return Pointer to bf_block_device_t, or NULL if clone is invalid.
 */
bf_block_device_t *bf_clone_get_bdev(bf_clone_t *clone);

/**
 * @brief Retrieves performance and allocation statistics for a clone.
 *
 * @param clone Pointer to clone.
 * @param out_stats Receives volume statistics.
 * @return BF_STATUS_OK on success, or an error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_clone_get_stats(const bf_clone_t *clone, bf_volume_stats_t *out_stats);

/**
 * @brief Destroys a writable clone and releases its allocated and shared blocks.
 *
 * @param clone Pointer to clone.
 */
void bf_clone_destroy(bf_clone_t *clone);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_SNAPSHOT_H */
