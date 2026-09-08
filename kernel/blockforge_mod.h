/**
 * @file blockforge_mod.h
 * @brief Internal header for BlockForge Linux kernel module (blockforge_mod.ko).
 */

#ifndef BLOCKFORGE_MOD_H
#define BLOCKFORGE_MOD_H

#include <linux/types.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/ktime.h>
#include "blockforge/kernel_abi.h"

#define BF_MOD_NAME        "blockforge_mod"
#define BF_MAX_DEVICES     1

/**
 * @brief BlockForge kernel module device state structure.
 */
struct bf_device {
    dev_t dev_num;                  /**< Allocated major/minor device number */
    struct cdev cdev;               /**< Character device structure */
    struct class *class;            /**< Device sysfs class pointer */
    struct device *device;          /**< Device sysfs node pointer */
    struct mutex lock;              /**< Reentrant concurrency lock */
    uint32_t active_clients;        /**< Number of active open file handles */
    uint64_t total_commands;        /**< Monotonic command counter */
    uint64_t total_bytes;           /**< Monotonic byte transfer counter */
    ktime_t load_time;              /**< Module initialization timestamp */
    uint32_t debug_level;           /**< Dynamic kernel logging level */
    uint32_t state;                 /**< Operational state (BF_DRIVER_STATE_*) */
};

extern struct bf_device g_bf_dev;

#endif /* BLOCKFORGE_MOD_H */
