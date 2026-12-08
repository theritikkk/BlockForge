/**
 * @file block_device.h
 * @brief Unified Block Device interface and operations dispatch table.
 */

#ifndef BLOCKFORGE_BLOCK_DEVICE_H
#define BLOCKFORGE_BLOCK_DEVICE_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Device Configuration Flags                                                 */
/* ========================================================================== */

/** Create backing file/device if it does not already exist. */
#define BF_DEV_F_CREATE (1U << 0)

/** Bypass kernel page cache using direct I/O (O_DIRECT / F_NOCACHE). */
#define BF_DEV_F_DIRECT (1U << 1)

/** Synchronous writes (O_SYNC / O_DSYNC semantics). */
#define BF_DEV_F_SYNC (1U << 2)

/** Open device in read-only mode (all writes return error). */
#define BF_DEV_F_READONLY (1U << 3)

/** Truncate existing device image to zero bytes on open if creating. */
#define BF_DEV_F_TRUNC (1U << 4)

/* ========================================================================== */
/* Block Device Data Structures                                               */
/* ========================================================================== */

typedef struct bf_block_device bf_block_device_t;

/**
 * @brief Pluggable backend operations table.
 */
typedef struct bf_block_device_ops {
    /** Reads contiguous blocks from the device starting at LBA. */
    bf_status_t (*read_blocks)(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                               void *buf);

    /** Writes contiguous blocks to the device starting at LBA. */
    bf_status_t (*write_blocks)(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                const void *buf);

    /** Flushes any in-flight or volatile dirty data to persistent storage. */
    bf_status_t (*flush)(bf_block_device_t *dev);

    /** Closes open handles associated with the device. */
    bf_status_t (*close)(bf_block_device_t *dev);

    /** Destroys the device and frees all allocated resources. */
    void (*destroy)(bf_block_device_t *dev);
} bf_block_device_ops_t;

/**
 * @brief Common block device abstraction.
 */
struct bf_block_device {
    const bf_block_device_ops_t *ops; /**< Backend operation dispatch table */
    uint64_t total_blocks;            /**< Total capacity in logical blocks */
    uint32_t block_size;              /**< Logical block size in bytes (e.g. 4096) */
    uint32_t flags;                   /**< Open flags (BF_DEV_F_*) */
    bool is_open;                     /**< Device open status */
    void *backend_priv;               /**< Backend private context pointer */
};

/* ========================================================================== */
/* Public Block Device API                                                    */
/* ========================================================================== */

/**
 * @brief Reads contiguous blocks from the device.
 * @param dev Pointer to block device.
 * @param lba Logical Block Address to begin reading from.
 * @param num_blocks Number of contiguous blocks to read.
 * @param buf Target buffer (must be aligned to dev->block_size).
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_dev_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                               void *buf);

/**
 * @brief Writes contiguous blocks to the device.
 * @param dev Pointer to block device.
 * @param lba Logical Block Address to begin writing to.
 * @param num_blocks Number of contiguous blocks to write.
 * @param buf Source buffer (must be aligned to dev->block_size).
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_dev_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                const void *buf);

/**
 * @brief Flushes all dirty data and metadata to persistent media.
 * @param dev Pointer to block device.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_dev_flush(bf_block_device_t *dev);

/**
 * @brief Closes the block device.
 * @param dev Pointer to block device.
 * @return BF_STATUS_OK on success, or error status code.
 */
bf_status_t bf_dev_close(bf_block_device_t *dev);

/**
 * @brief Closes and destroys the block device, freeing internal memory.
 * @param dev Pointer to block device.
 */
void bf_dev_destroy(bf_block_device_t *dev);

/* ========================================================================== */
/* Device Geometry & State Queries                                            */
/* ========================================================================== */

uint64_t bf_dev_get_total_blocks(const bf_block_device_t *dev);
uint32_t bf_dev_get_block_size(const bf_block_device_t *dev);
uint64_t bf_dev_get_capacity_bytes(const bf_block_device_t *dev);
uint32_t bf_dev_get_flags(const bf_block_device_t *dev);
bool bf_dev_is_open(const bf_block_device_t *dev);

/* ========================================================================== */
/* POSIX File Backend Factory                                                 */
/* ========================================================================== */

/**
 * @brief Opens or creates a file-backed block device simulator.
 * @param path Path to backing image file.
 * @param size_bytes Total capacity in bytes (if creating; 0 to read existing size).
 * @param block_size Logical block size (must be power of two >= 512, typically 4096).
 * @param flags Configuration flags (BF_DEV_F_*).
 * @param out_dev Output pointer receiving newly allocated block device.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_file_device_open(const char *path, uint64_t size_bytes, uint32_t block_size,
                                uint32_t flags, bf_block_device_t **out_dev);

/**
 * @brief Retrieves the underlying OS file descriptor for a file-backed device.
 * @param dev Pointer to block device.
 * @param out_fd Output pointer receiving file descriptor.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_file_device_get_fd(const bf_block_device_t *dev, int *out_fd);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_BLOCK_DEVICE_H */
