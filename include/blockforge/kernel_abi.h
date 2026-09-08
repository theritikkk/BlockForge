/**
 * @file kernel_abi.h
 * @brief Common User/Kernel ABI for BlockForge character device control interface.
 *
 * Shared between the out-of-tree Linux kernel module (blockforge_mod.ko) and
 * userspace client library / tools.
 */

#ifndef BLOCKFORGE_KERNEL_ABI_H
#define BLOCKFORGE_KERNEL_ABI_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#else
#include <stdbool.h>
#include <stdint.h>
#include <sys/ioctl.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Device Node & Sysfs Constants                                              */
/* ========================================================================== */

#define BF_CHRDEV_NAME         "blockforge_ctrl"
#define BF_DEV_CTRL_PATH       "/dev/blockforge_ctrl"
#define BF_SYSFS_CLASS_NAME    "blockforge"
#define BF_SYSFS_CLASS_PATH    "/sys/class/blockforge"

#define BF_KMOD_VERSION_MAJOR  1U
#define BF_KMOD_VERSION_MINOR  0U
#define BF_KMOD_VERSION_PATCH  0U
#define BF_KMOD_ABI_REVISION   1U

/* Capability flags */
#define BF_CAP_DIRECT_IO       (1ULL << 0)
#define BF_CAP_BLK_MQ          (1ULL << 1)
#define BF_CAP_NVME_PRP        (1ULL << 2)
#define BF_CAP_RING_BUFFER     (1ULL << 3)

/* Command types for BF_IOCTL_SUBMIT_CMD */
#define BF_CMD_TYPE_PING       1U
#define BF_CMD_TYPE_SYNC       2U
#define BF_CMD_TYPE_BARRIER    3U
#define BF_CMD_TYPE_ECHO       4U

/* Driver states */
#define BF_DRIVER_STATE_UNINIT 0U
#define BF_DRIVER_STATE_IDLE   1U
#define BF_DRIVER_STATE_ACTIVE 2U
#define BF_DRIVER_STATE_ERROR  3U

/* ========================================================================== */
/* IOCTL Data Structures (Strictly aligned for 32/64-bit compatibility)       */
/* ========================================================================== */

/**
 * @brief Version and capability information.
 */
typedef struct bf_ioctl_version {
    uint32_t major;             /**< Major version */
    uint32_t minor;             /**< Minor version */
    uint32_t patch;             /**< Patch version */
    uint32_t abi_revision;      /**< ABI revision level */
    uint64_t capabilities;      /**< Bitmask of supported features (BF_CAP_*) */
    char     driver_name[32];   /**< Module name string */
} bf_ioctl_version_t;

/**
 * @brief Real-time runtime status and driver metrics.
 */
typedef struct bf_ioctl_status {
    uint32_t state;             /**< Driver operational state (BF_DRIVER_STATE_*) */
    uint32_t active_clients;    /**< Count of currently open file descriptors */
    uint64_t total_commands;    /**< Monotonic total commands executed */
    uint64_t total_bytes;       /**< Total bytes transferred */
    uint64_t uptime_seconds;    /**< Module uptime in seconds */
    uint64_t kernel_mem_bytes;  /**< Kernel memory allocated by module */
    uint32_t debug_level;       /**< Current kernel logging level */
    uint32_t reserved;          /**< Explicit alignment padding */
} bf_ioctl_status_t;

/**
 * @brief Command submission payload.
 */
typedef struct bf_ioctl_cmd {
    uint32_t cmd_type;          /**< Command opcode (BF_CMD_TYPE_*) */
    uint32_t flags;             /**< Execution flags */
    uint64_t lba;               /**< Logical block address */
    uint32_t num_blocks;        /**< Block count */
    uint32_t block_size;        /**< Block size (e.g. 4096) */
    uint64_t user_buffer;       /**< Userspace buffer address (cast to uintptr_t) */
    int32_t  status;            /**< Output execution status (0 = success) */
    uint32_t reserved;          /**< Explicit alignment padding */
    uint64_t latency_ns;        /**< Kernel-measured execution latency in ns */
} bf_ioctl_cmd_t;

/**
 * @brief Userspace shared memory ring buffer registration (Phase 15 prep).
 */
typedef struct bf_ioctl_ring_cfg {
    uint32_t ring_entries;      /**< Number of ring slots (power of two) */
    uint32_t flags;             /**< Ring configuration flags */
    uint64_t sq_ring_addr;      /**< Userspace address of Submission Ring */
    uint64_t cq_ring_addr;      /**< Userspace address of Completion Ring */
} bf_ioctl_ring_cfg_t;

/* ========================================================================== */
/* IOCTL Magic & Command Numbers                                              */
/* ========================================================================== */

#define BF_IOCTL_MAGIC          'B'

#define BF_IOCTL_GET_VERSION    _IOR(BF_IOCTL_MAGIC, 1, bf_ioctl_version_t)
#define BF_IOCTL_GET_STATUS     _IOR(BF_IOCTL_MAGIC, 2, bf_ioctl_status_t)
#define BF_IOCTL_RESET_STATS    _IO(BF_IOCTL_MAGIC, 3)
#define BF_IOCTL_SUBMIT_CMD     _IOWR(BF_IOCTL_MAGIC, 4, bf_ioctl_cmd_t)
#define BF_IOCTL_REGISTER_RING  _IOW(BF_IOCTL_MAGIC, 5, bf_ioctl_ring_cfg_t)

#ifndef __KERNEL__
_Static_assert(sizeof(bf_ioctl_version_t) == 56, "bf_ioctl_version_t size mismatch");
_Static_assert(sizeof(bf_ioctl_status_t) == 48, "bf_ioctl_status_t size mismatch");
_Static_assert(sizeof(bf_ioctl_cmd_t) == 48, "bf_ioctl_cmd_t size mismatch");
_Static_assert(sizeof(bf_ioctl_ring_cfg_t) == 24, "bf_ioctl_ring_cfg_t size mismatch");
#endif

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_KERNEL_ABI_H */
