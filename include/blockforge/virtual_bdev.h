/**
 * @file virtual_bdev.h
 * @brief Userspace virtual block device interface and dual-mode blk-mq subsystem.
 *
 * Exposes a uniform block storage interface supporting:
 * 1. Live Linux block device mode: Direct I/O (O_DIRECT) against /dev/blockforge0.
 * 2. High-fidelity in-memory blk-mq emulation mode: Multi-queue dispatch,
 *    sector-level addressing, discard/trim, flush, and partition tables.
 */

#ifndef BLOCKFORGE_VIRTUAL_BDEV_H
#define BLOCKFORGE_VIRTUAL_BDEV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BF_VDEV_NAME              "blockforge0"
#define BF_VDEV_PATH              "/dev/blockforge0"
#define BF_VDEV_DEFAULT_SIZE_MB   64ULL
#define BF_VDEV_SECTOR_SIZE       512ULL
#define BF_VDEV_PHYS_BLOCK_SIZE   4096ULL
#define BF_VDEV_HW_QUEUES         4U
#define BF_VDEV_QUEUE_DEPTH       64U
#define BF_MBR_SIGNATURE          0xAA55U
#define BF_MBR_PARTITION_TYPE_LINUX 0x83U

/**
 * @brief Opaque handle to a BlockForge virtual block device.
 */
typedef struct bf_virtual_bdev bf_virtual_bdev_t;

/**
 * @brief Block device geometry and hardware queue topology.
 */
typedef struct bf_bdev_geometry {
    uint64_t total_sectors;         /**< Total addressable 512-byte sectors */
    uint64_t capacity_bytes;        /**< Total device capacity in bytes */
    uint32_t logical_block_size;    /**< Logical sector size (512) */
    uint32_t physical_block_size;   /**< Physical sector size (4096) */
    uint32_t hw_queues;             /**< Number of blk-mq hardware queues (4) */
    uint32_t queue_depth;           /**< Hardware queue depth per queue (64) */
    char     device_name[32];       /**< Device node name string */
} bf_bdev_geometry_t;

/**
 * @brief Block device operational metrics and telemetry.
 */
typedef struct bf_bdev_stats {
    uint64_t read_ops;              /**< Total read operations completed */
    uint64_t write_ops;             /**< Total write operations completed */
    uint64_t discard_ops;           /**< Total discard/TRIM operations */
    uint64_t flush_ops;             /**< Total cache flush/barrier operations */
    uint64_t read_bytes;            /**< Total bytes read */
    uint64_t write_bytes;           /**< Total bytes written */
    uint64_t avg_latency_ns;        /**< Average end-to-end operation latency */
} bf_bdev_stats_t;

/**
 * @brief MBR Partition entry descriptor.
 */
typedef struct bf_bdev_partition {
    uint8_t  status;                /**< Boot indicator (0x80 = active/bootable, 0x00 = normal) */
    uint8_t  partition_type;        /**< Filesystem partition type (e.g. 0x83 = Linux native) */
    uint32_t lba_start;             /**< Starting LBA sector */
    uint32_t num_sectors;           /**< Total sectors allocated to partition */
} bf_bdev_partition_t;

/**
 * @brief Opens or instantiates a BlockForge virtual block device session.
 *
 * If path points to an existing device (e.g. /dev/blockforge0), establishes a live
 * kernel block device session. Otherwise, transparently creates an in-memory blk-mq
 * emulation device of the requested capacity.
 *
 * @param path Path to block device node (e.g. BF_VDEV_PATH), or NULL for default.
 * @param size_mb Capacity in megabytes (used for emulation mode or verification).
 * @param[out] out_dev Pointer to store the instantiated device handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_open(const char *path, size_t size_mb, bf_virtual_bdev_t **out_dev);

/**
 * @brief Closes the virtual block device and releases all associated resources.
 *
 * @param dev Virtual block device handle (safe if NULL).
 * @return BF_STATUS_OK on success, or error code.
 */
bf_status_t bf_virtual_bdev_close(bf_virtual_bdev_t *dev);

/**
 * @brief Reads contiguous 512-byte sectors from the block device.
 *
 * @param dev Virtual block device handle.
 * @param sector Starting logical sector address.
 * @param num_sectors Number of 512-byte sectors to read.
 * @param[out] buf Destination buffer (must be at least num_sectors * 512 bytes).
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_read(bf_virtual_bdev_t *dev, uint64_t sector,
                                 uint32_t num_sectors, void *buf);

/**
 * @brief Writes contiguous 512-byte sectors to the block device.
 *
 * @param dev Virtual block device handle.
 * @param sector Starting logical sector address.
 * @param num_sectors Number of 512-byte sectors to write.
 * @param buf Source buffer containing data to write.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_write(bf_virtual_bdev_t *dev, uint64_t sector,
                                  uint32_t num_sectors, const void *buf);

/**
 * @brief Issues a DISCARD / TRIM command to erase/zero a sector range.
 *
 * @param dev Virtual block device handle.
 * @param sector Starting logical sector address.
 * @param num_sectors Number of sectors to discard.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_discard(bf_virtual_bdev_t *dev, uint64_t sector,
                                    uint32_t num_sectors);

/**
 * @brief Issues a cache flush barrier to ensure all dirty data is committed.
 *
 * @param dev Virtual block device handle.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_flush(bf_virtual_bdev_t *dev);

/**
 * @brief Retrieves geometry and multi-queue parameters.
 *
 * @param dev Virtual block device handle.
 * @param[out] out_geo Destination geometry struct.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_get_geometry(const bf_virtual_bdev_t *dev,
                                         bf_bdev_geometry_t *out_geo);

/**
 * @brief Queries current runtime metrics and operation counters.
 *
 * @param dev Virtual block device handle.
 * @param[out] out_stats Destination stats struct.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_get_stats(const bf_virtual_bdev_t *dev,
                                      bf_bdev_stats_t *out_stats);

/**
 * @brief Resets all operational performance counters to zero.
 *
 * @param dev Virtual block device handle.
 * @return BF_STATUS_OK on success, or error code.
 */
bf_status_t bf_virtual_bdev_reset_stats(bf_virtual_bdev_t *dev);

/**
 * @brief Checks whether the device handle is connected to a live kernel device node.
 *
 * @param dev Virtual block device handle.
 * @return true if connected to real /dev/blockforge0, false if in emulation mode.
 */
bool bf_virtual_bdev_is_live(const bf_virtual_bdev_t *dev);

/**
 * @brief Writes an MBR partition table entry on Sector 0.
 *
 * @param dev Virtual block device handle.
 * @param start_sector First sector of the partition (e.g. 2048 for 1 MiB alignment).
 * @param num_sectors Length of partition in sectors.
 * @param part_type Partition type code (e.g. BF_MBR_PARTITION_TYPE_LINUX).
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_write_mbr(bf_virtual_bdev_t *dev, uint32_t start_sector,
                                      uint32_t num_sectors, uint8_t part_type);

/**
 * @brief Reads an MBR partition entry from Sector 0.
 *
 * @param dev Virtual block device handle.
 * @param part_index Partition slot index (0 to 3).
 * @param[out] out_part Destination partition struct.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_virtual_bdev_read_mbr(bf_virtual_bdev_t *dev, uint32_t part_index,
                                     bf_bdev_partition_t *out_part);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_VIRTUAL_BDEV_H */
