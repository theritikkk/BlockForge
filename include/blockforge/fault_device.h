/**
 * @file fault_device.h
 * @brief Fault-injecting block device simulator wrapper for crash consistency testing.
 */

#ifndef BLOCKFORGE_FAULT_DEVICE_H
#define BLOCKFORGE_FAULT_DEVICE_H

#include "blockforge/block_device.h"
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum bf_fault_mode {
    BF_FAULT_NONE                = 0, /**< Transparent pass-through */
    BF_FAULT_FAIL_AFTER_N_WRITES = 1, /**< Returns BF_ERR_IO on writes once write_limit reached */
    BF_FAULT_DROP_AFTER_N_WRITES = 2, /**< Returns BF_STATUS_OK but silently drops writes after limit */
    BF_FAULT_CORRUPT_PAYLOAD     = 3, /**< Flips bits in payload before dispatching to underlying storage */
    BF_FAULT_TORN_WRITE          = 4, /**< Injects partial/corrupted write on the N-th write operation */
    BF_FAULT_FAIL_FLUSH          = 5  /**< Returns BF_ERR_IO on flush() calls */
} bf_fault_mode_t;

typedef struct bf_fault_config {
    bf_fault_mode_t mode;
    uint64_t        write_limit;         /**< Number of writes allowed before fault triggers */
    uint32_t        corrupt_byte_offset; /**< Byte offset within block to apply corruption */
    uint8_t         corrupt_xor_mask;    /**< XOR mask for bit flipping (default 0xFF) */
    uint64_t        target_lba_start;    /**< Optional start LBA filter (0 = all) */
    uint64_t        target_lba_end;      /**< Optional end LBA filter (UINT64_MAX = all) */
} bf_fault_config_t;

typedef struct bf_fault_stats {
    uint64_t total_reads;
    uint64_t total_writes;
    uint64_t writes_passed;
    uint64_t writes_failed;
    uint64_t writes_dropped;
    uint64_t writes_corrupted;
    uint64_t writes_torn;
    uint64_t total_flushes;
    uint64_t flushes_failed;
} bf_fault_stats_t;

/**
 * @brief Wraps an existing block device with a fault-injecting proxy.
 *
 * @param underlying The target block device to wrap.
 * @param[out] out_dev Output pointer receiving newly allocated fault device.
 * @return BF_STATUS_OK on success, or error status.
 */
BF_WARN_UNUSED
bf_status_t bf_fault_device_create(bf_block_device_t *underlying, bf_block_device_t **out_dev);

/**
 * @brief Configures active fault injection rules on the fault device.
 */
bf_status_t bf_fault_device_configure(bf_block_device_t *dev, const bf_fault_config_t *config);

/**
 * @brief Resets fault injection counters and disables active faults (sets mode to BF_FAULT_NONE).
 */
bf_status_t bf_fault_device_reset(bf_block_device_t *dev);

/**
 * @brief Retrieves runtime statistics of injected faults and operations.
 */
bf_status_t bf_fault_device_get_stats(const bf_block_device_t *dev, bf_fault_stats_t *out_stats);

/**
 * @brief Unwraps the fault device and retrieves the underlying block device handle.
 *
 * The fault device wrapper is destroyed, but the underlying device remains open and valid.
 */
bf_status_t bf_fault_device_unwrap(bf_block_device_t *dev, bf_block_device_t **out_underlying);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_FAULT_DEVICE_H */
