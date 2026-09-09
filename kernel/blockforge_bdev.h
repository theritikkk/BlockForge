/**
 * @file blockforge_bdev.h
 * @brief Internal header for BlockForge blk-mq virtual block device (/dev/blockforge0).
 */

#ifndef BLOCKFORGE_BDEV_H
#define BLOCKFORGE_BDEV_H

#include <linux/types.h>
#include <linux/blkdev.h>
#include <linux/blk-mq.h>

#define BF_BDEV_NAME              "blockforge"
#define BF_BDEV_DEFAULT_SIZE_MB   64ULL
#define BF_BDEV_SECTOR_SIZE       512ULL
#define BF_BDEV_PHYS_BLOCK_SIZE   4096ULL
#define BF_BDEV_HW_QUEUES         4U
#define BF_BDEV_QUEUE_DEPTH       64U
#define BF_BDEV_MAX_SECTORS_KB    512U
#define BF_BDEV_MINORS            16U

/**
 * @brief Block device state structure.
 */
struct bf_bdev {
    int                     major;
    struct blk_mq_tag_set   tag_set;
    struct gendisk         *disk;
    void                   *data;           /**< vmalloc-backed storage memory */
    size_t                  capacity_bytes; /**< Total byte capacity */
    sector_t                capacity_sectors;/**< Total 512B sectors */
    spinlock_t              lock;
    uint64_t                read_ops;
    uint64_t                write_ops;
    uint64_t                discard_ops;
    uint64_t                flush_ops;
};

extern struct bf_bdev g_bf_bdev;

/**
 * @brief Initializes the blk-mq block device driver and registers /dev/blockforge0.
 * @return 0 on success, or negative errno.
 */
int bf_bdev_module_init(void);

/**
 * @brief Unregisters and tears down the blk-mq block device driver.
 */
void bf_bdev_module_exit(void);

#endif /* BLOCKFORGE_BDEV_H */
