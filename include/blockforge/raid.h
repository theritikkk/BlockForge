/**
 * @file raid.h
 * @brief Software-Defined RAID (0, 1, 5, 6) & Galois Field GF(2^8) Erasure Coding Subsystem.
 *
 * Provides a virtual block device interface backed by fault-tolerant multi-disk arrays:
 * - RAID-0: Chunk striping for aggregated throughput.
 * - RAID-1: Multi-way mirroring with parallel writes and round-robin load-balanced reads.
 * - RAID-5: Left-symmetric single parity rotation with on-the-fly degraded XOR reconstruction.
 * - RAID-6: Dual parity (P + Q) over Galois Field GF(2^8) with simultaneous dual-drive recovery.
 * - Background parity scrubbing, online background rebuild, and real-time telemetry.
 */

#ifndef BLOCKFORGE_RAID_H
#define BLOCKFORGE_RAID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#include "blockforge/block_device.h"
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BF_RAID_MAX_DISKS          16U
#define BF_RAID_DEFAULT_CHUNK_SIZE 4096U

/* ========================================================================== */
/* RAID Subsystem Enums & Configurations                                      */
/* ========================================================================== */

/**
 * @brief Supported RAID Levels.
 */
typedef enum bf_raid_level {
    BF_RAID_0 = 0, /**< Striping (No redundancy, max throughput) */
    BF_RAID_1 = 1, /**< Mirroring (Tolerates N-1 failures) */
    BF_RAID_5 = 5, /**< Distributed single parity (Tolerates 1 failure) */
    BF_RAID_6 = 6  /**< Dual parity P + Q over GF(2^8) (Tolerates 2 failures) */
} bf_raid_level_t;

/**
 * @brief Health state of the RAID array.
 */
typedef enum bf_raid_state {
    BF_RAID_STATE_OPTIMAL     = 0, /**< All member disks online and healthy */
    BF_RAID_STATE_DEGRADED    = 1, /**< 1 or 2 disks failed, array serving I/O via reconstruction */
    BF_RAID_STATE_REBUILDING  = 2, /**< Replacement disk actively undergoing background rebuild */
    BF_RAID_STATE_FAILED      = 3  /**< Failed disks exceed parity tolerance; I/O cannot proceed */
} bf_raid_state_t;

/**
 * @brief Configuration parameters for creating a new RAID array.
 */
typedef struct bf_raid_config {
    bf_raid_level_t    level;            /**< RAID level (0, 1, 5, 6) */
    uint32_t           chunk_size_bytes; /**< Chunk size in bytes (must be power of two >= 4096) */
    uint32_t           num_disks;        /**< Total member disk count (>= 2 for RAID-0/1, >= 3 for RAID-5, >= 4 for RAID-6) */
    bf_block_device_t *disks[BF_RAID_MAX_DISKS]; /**< Pointers to underlying member block devices */
    bool               take_ownership;   /**< If true, destroying RAID will destroy member devices */
} bf_raid_config_t;

/**
 * @brief Operational statistics and health telemetry.
 */
typedef struct bf_raid_stats {
    uint64_t read_ops;                  /**< Total logical read operations executed */
    uint64_t write_ops;                 /**< Total logical write operations executed */
    uint64_t degraded_reads;            /**< Read operations requiring on-the-fly reconstruction */
    uint64_t degraded_writes;           /**< Write operations executed in degraded mode */
    uint64_t reconstructed_bytes;       /**< Total bytes dynamically reconstructed during degraded I/O */
    uint64_t scrub_parity_mismatches;   /**< Parity errors detected and corrected during scrubbing */
    uint64_t rebuild_progress_pct;      /**< Current rebuild percentage (0 - 100) */
} bf_raid_stats_t;

/* ========================================================================== */
/* Galois Field GF(2^8) Erasure Coding Primitives                             */
/* ========================================================================== */

/**
 * @brief Initializes the global Galois Field GF(2^8) lookup tables (log, exp, inv).
 * Safe to call multiple times.
 */
void bf_gf8_init(void);

/**
 * @brief Addition in GF(2^8) (equivalent to bitwise XOR).
 */
static inline uint8_t bf_gf8_add(uint8_t a, uint8_t b)
{
    return (uint8_t)(a ^ b);
}

/**
 * @brief Subtraction in GF(2^8) (equivalent to bitwise XOR).
 */
static inline uint8_t bf_gf8_sub(uint8_t a, uint8_t b)
{
    return (uint8_t)(a ^ b);
}

/**
 * @brief Fast O(1) table-driven multiplication in GF(2^8).
 */
uint8_t bf_gf8_mul(uint8_t a, uint8_t b);

/**
 * @brief Fast O(1) table-driven division in GF(2^8).
 */
uint8_t bf_gf8_div(uint8_t a, uint8_t b);

/**
 * @brief Multiplicative inverse in GF(2^8) such that a * inv(a) = 1.
 */
uint8_t bf_gf8_inv(uint8_t a);

/**
 * @brief Returns the Galois Field GF(2^8) generator power g^power (where g=2).
 */
uint8_t bf_gf8_pow2(uint32_t power);

/**
 * @brief Vector multiply in GF(2^8): dst[i] = coeff * src[i].
 */
void bf_gf8_vec_mul(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len);

/**
 * @brief Vector multiply-accumulate in GF(2^8): dst[i] ^= coeff * src[i].
 */
void bf_gf8_vec_mul_add(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len);

/**
 * @brief Solves a 2x2 system of linear equations over GF(2^8) for dual-drive failure recovery:
 *        a11 * x1 + a12 * x2 = b1
 *        a21 * x1 + a22 * x2 = b2
 *
 * @return BF_STATUS_OK if non-singular system solved, BF_ERR_CORRUPT if singular.
 */
BF_WARN_UNUSED
bf_status_t bf_gf8_solve_2x2(uint8_t a11, uint8_t a12,
                             uint8_t a21, uint8_t a22,
                             uint8_t b1, uint8_t b2,
                             uint8_t *x1, uint8_t *x2);

/* ========================================================================== */
/* RAID-6 Syndromic Calculation & Dual-Failure Recovery Functions             */
/* ========================================================================== */

/**
 * @brief Computes RAID-6 dual parity syndromes P (XOR) and Q (GF(2^8) Galois field).
 *
 * @param data_ptrs Array of pointers to input data buffers for this stripe.
 * @param num_data Number of data disks in the stripe.
 * @param block_size Size in bytes of each block buffer.
 * @param p_syndrome Output buffer for P syndrome (bitwise XOR).
 * @param q_syndrome Output buffer for Q syndrome (Galois Field weighted sum).
 */
void bf_raid6_calc_syndromes(const uint8_t *const *data_ptrs,
                             size_t num_data,
                             size_t block_size,
                             uint8_t *p_syndrome,
                             uint8_t *q_syndrome);

/**
 * @brief Recovers two simultaneously failed disks in a RAID-6 stripe.
 *
 * @param surviving_ptrs Array of buffers for all surviving member disks (data & parities).
 * @param surviving_indices Array of member disk indices corresponding to surviving_ptrs.
 * @param num_surviving Count of surviving disks.
 * @param failed_idx1 First failed disk index.
 * @param failed_idx2 Second failed disk index.
 * @param num_data Number of data disks in the array.
 * @param block_size Size of block in bytes.
 * @param out_recovered1 Buffer to receive recovered data for failed_idx1.
 * @param out_recovered2 Buffer to receive recovered data for failed_idx2.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid6_recover_two(const uint8_t *const *surviving_ptrs,
                                 const size_t *surviving_indices,
                                 size_t num_surviving,
                                 size_t failed_idx1,
                                 size_t failed_idx2,
                                 size_t num_data,
                                 size_t block_size,
                                 uint8_t *out_recovered1,
                                 uint8_t *out_recovered2);

/* ========================================================================== */
/* In-Memory RAM Block Device Factory (Fast & Self-Contained Testing)         */
/* ========================================================================== */

/**
 * @brief Creates a high-speed in-memory block device for deterministic testing.
 *
 * @param size_bytes Total storage capacity in bytes.
 * @param block_size Logical block size (typically 4096).
 * @param out_dev Pointer to receive allocated block device handle.
 * @return BF_STATUS_OK on success, BF_ERR_NO_MEM on allocation failure.
 */
BF_WARN_UNUSED
bf_status_t bf_ram_device_create(uint64_t size_bytes,
                                 uint32_t block_size,
                                 bf_block_device_t **out_dev);

/* ========================================================================== */
/* RAID Virtual Block Device API                                              */
/* ========================================================================== */

typedef struct bf_raid bf_raid_t;

/**
 * @brief Creates and mounts a new Software-Defined RAID array.
 *
 * Exposes a standard bf_block_device_t interface so that any BlockForge subsystem
 * (page cache, request engine, WAL, NVMe-oF target) can use it directly.
 *
 * @param cfg Pointer to array configuration parameters.
 * @param out_raid Pointer to receive allocated RAID array handle.
 * @param out_dev Pointer to receive virtual block device abstraction.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_create(const bf_raid_config_t *cfg,
                           bf_raid_t **out_raid,
                           bf_block_device_t **out_dev);

/**
 * @brief Retrieves the block device abstraction handle from a RAID instance.
 */
BF_WARN_UNUSED
bf_block_device_t *bf_raid_get_block_device(bf_raid_t *raid);

/**
 * @brief Queries the operational health state of the RAID array.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_get_state(const bf_raid_t *raid, bf_raid_state_t *out_state);

/**
 * @brief Simulates a disk failure on a specific member disk (fault injection).
 *
 * Transitions array from OPTIMAL to DEGRADED (or FAILED if tolerance exceeded).
 *
 * @param raid RAID handle.
 * @param disk_idx Index of member disk to fail (0 to num_disks-1).
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_fail_disk(bf_raid_t *raid, uint32_t disk_idx);

/**
 * @brief Replaces a failed disk with a new spare disk.
 *
 * The array remains DEGRADED until bf_raid_rebuild_start() completes.
 *
 * @param raid RAID handle.
 * @param disk_idx Index of disk slot being replaced.
 * @param new_dev New block device to attach into the slot.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_replace_disk(bf_raid_t *raid,
                                 uint32_t disk_idx,
                                 bf_block_device_t *new_dev);

/**
 * @brief Initiates an asynchronous background rebuild onto a replaced spare drive.
 *
 * The rebuild worker executes concurrently while live I/O continues to be served.
 *
 * @param raid RAID handle.
 * @param target_disk_idx Index of disk slot undergoing rebuild.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_rebuild_start(bf_raid_t *raid, uint32_t target_disk_idx);

/**
 * @brief Blocks until the background rebuild finishes.
 *
 * Upon completion, the array transitions from REBUILDING back to OPTIMAL.
 *
 * @param raid RAID handle.
 * @return BF_STATUS_OK on success, error code if rebuild failed.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_rebuild_wait(bf_raid_t *raid);

/**
 * @brief Performs a full-array parity scrub, verifying consistency across all stripes.
 *
 * Automatically recalculates and repairs any inconsistent parity blocks (self-healing).
 *
 * @param raid RAID handle.
 * @param out_corrected_blocks Output pointer receiving count of corrected blocks.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_scrub(bf_raid_t *raid, uint64_t *out_corrected_blocks);

/**
 * @brief Retrieves operational metrics, I/O counters, and rebuild telemetry.
 */
BF_WARN_UNUSED
bf_status_t bf_raid_get_stats(const bf_raid_t *raid, bf_raid_stats_t *out_stats);

/**
 * @brief Destroys the RAID array, flushing pending data and releasing all resources.
 */
void bf_raid_destroy(bf_raid_t *raid);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_RAID_H */
