/**
 * @file blockforge_bdev.c
 * @brief BlockForge Linux blk-mq Virtual Block Device Driver (/dev/blockforge0).
 *
 * Implements a high-performance, RAM-backed virtual block device using the
 * Linux Multi-Queue Block Layer (blk-mq).
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/vmalloc.h>
#include <linux/blkdev.h>
#include <linux/blk-mq.h>
#include <linux/hdreg.h>
#include <linux/version.h>

#include "blockforge_bdev.h"

struct bf_bdev g_bf_bdev;

/* ========================================================================== */
/* blk-mq Request Queue Operations                                            */
/* ========================================================================== */

static blk_status_t bf_bdev_queue_rq(struct blk_mq_hw_ctx *hctx,
                                    const struct blk_mq_queue_data *bd)
{
    struct request *rq = bd->rq;
    struct req_iterator iter;
    struct bio_vec bvec;
    sector_t pos_sector;
    loff_t dev_offset;
    unsigned int cmd_flags;
    (void)hctx;

    blk_mq_start_request(rq);

    cmd_flags = req_op(rq);
    pos_sector = blk_rq_pos(rq);
    dev_offset = (loff_t)pos_sector * (loff_t)BF_BDEV_SECTOR_SIZE;

    /* Boundary check */
    if (pos_sector + blk_rq_sectors(rq) > g_bf_bdev.capacity_sectors) {
        pr_err(BF_BDEV_NAME ": out-of-bounds request at sector %llu + %u > %llu\n",
               (unsigned long long)pos_sector, blk_rq_sectors(rq),
               (unsigned long long)g_bf_bdev.capacity_sectors);
        blk_mq_end_request(rq, BLK_STS_IOERR);
        return BLK_STS_IOERR;
    }

    /* Handle Discard / TRIM */
    if (cmd_flags == REQ_OP_DISCARD) {
        size_t len = (size_t)blk_rq_bytes(rq);
        if (dev_offset + (loff_t)len <= (loff_t)g_bf_bdev.capacity_bytes) {
            memset((char *)g_bf_bdev.data + dev_offset, 0, len);
        }
        spin_lock(&g_bf_bdev.lock);
        g_bf_bdev.discard_ops++;
        spin_unlock(&g_bf_bdev.lock);

        blk_mq_end_request(rq, BLK_STS_OK);
        return BLK_STS_OK;
    }

    /* Handle Flush / Barrier */
    if (cmd_flags == REQ_OP_FLUSH) {
        smp_mb();
        spin_lock(&g_bf_bdev.lock);
        g_bf_bdev.flush_ops++;
        spin_unlock(&g_bf_bdev.lock);

        blk_mq_end_request(rq, BLK_STS_OK);
        return BLK_STS_OK;
    }

    /* Process bio segments */
    rq_for_each_segment(bvec, rq, iter) {
        size_t len = bvec.bv_len;
        void *buffer;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 17, 0)
        buffer = bvec_kmap_local(&bvec);
#else
        buffer = kmap_atomic(bvec.bv_page) + bvec.bv_offset;
#endif

        if (cmd_flags == REQ_OP_READ) {
            memcpy(buffer, (char *)g_bf_bdev.data + dev_offset, len);
        } else if (cmd_flags == REQ_OP_WRITE) {
            memcpy((char *)g_bf_bdev.data + dev_offset, buffer, len);
        }

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 17, 0)
        kunmap_local(buffer);
#else
        kunmap_atomic(buffer);
#endif

        dev_offset += (loff_t)len;
    }

    spin_lock(&g_bf_bdev.lock);
    if (cmd_flags == REQ_OP_READ) {
        g_bf_bdev.read_ops++;
    } else {
        g_bf_bdev.write_ops++;
    }
    spin_unlock(&g_bf_bdev.lock);

    blk_mq_end_request(rq, BLK_STS_OK);
    return BLK_STS_OK;
}

static const struct blk_mq_ops bf_mq_ops = {
    .queue_rq = bf_bdev_queue_rq,
};

/* ========================================================================== */
/* Block Device Operations                                                    */
/* ========================================================================== */

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 5, 0)
static int bf_bdev_open(struct gendisk *disk, blk_mode_t mode)
{
    (void)disk;
    (void)mode;
    return 0;
}

static void bf_bdev_release(struct gendisk *disk)
{
    (void)disk;
}
#else
static int bf_bdev_open(struct block_device *bdev, fmode_t mode)
{
    (void)bdev;
    (void)mode;
    return 0;
}

static void bf_bdev_release(struct gendisk *disk, fmode_t mode)
{
    (void)disk;
    (void)mode;
}
#endif

/*
 * Linux 6.18 ("block: switch ->getgeo() to struct gendisk") changed the
 * callback to receive the gendisk directly instead of a block_device.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
static int bf_bdev_getgeo(struct gendisk *disk, struct hd_geometry *geo)
#else
static int bf_bdev_getgeo(struct block_device *bdev, struct hd_geometry *geo)
#endif
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
    sector_t total = get_capacity(disk);
#else
    sector_t total = get_capacity(bdev->bd_disk);
#endif
    geo->heads = 4;
    geo->sectors = 32;
    geo->cylinders = (unsigned short)(total / (geo->heads * geo->sectors));
    geo->start = 0;
    return 0;
}

static const struct block_device_operations bf_bdev_fops = {
    .owner   = THIS_MODULE,
    .open    = bf_bdev_open,
    .release = bf_bdev_release,
    .getgeo  = bf_bdev_getgeo,
};

/* ========================================================================== */
/* Block Device Lifecycle                                                     */
/* ========================================================================== */

int bf_bdev_module_init(void)
{
    int ret;

    memset(&g_bf_bdev, 0, sizeof(g_bf_bdev));
    spin_lock_init(&g_bf_bdev.lock);

    g_bf_bdev.capacity_bytes = BF_BDEV_DEFAULT_SIZE_MB * 1024ULL * 1024ULL;
    g_bf_bdev.capacity_sectors = (sector_t)(g_bf_bdev.capacity_bytes / BF_BDEV_SECTOR_SIZE);

    /* 1. Allocate backing store memory */
    g_bf_bdev.data = vzalloc(g_bf_bdev.capacity_bytes);
    if (!g_bf_bdev.data) {
        pr_err(BF_BDEV_NAME ": failed to allocate %llu bytes backing storage\n",
               (unsigned long long)g_bf_bdev.capacity_bytes);
        return -ENOMEM;
    }

    /* 2. Register block device region */
    g_bf_bdev.major = register_blkdev(0, BF_BDEV_NAME);
    if (g_bf_bdev.major < 0) {
        pr_err(BF_BDEV_NAME ": failed to register block device major\n");
        ret = g_bf_bdev.major;
        goto err_vfree;
    }

    /* 3. Configure blk-mq tag set */
    memset(&g_bf_bdev.tag_set, 0, sizeof(g_bf_bdev.tag_set));
    g_bf_bdev.tag_set.ops = &bf_mq_ops;
    g_bf_bdev.tag_set.nr_hw_queues = BF_BDEV_HW_QUEUES;
    g_bf_bdev.tag_set.queue_depth = BF_BDEV_QUEUE_DEPTH;
    g_bf_bdev.tag_set.numa_node = NUMA_NO_NODE;
    g_bf_bdev.tag_set.cmd_size = 0;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 14, 0)
    /* 6.14 removed this flag; request merging is now always on unless disabled. */
    g_bf_bdev.tag_set.flags = BLK_MQ_F_SHOULD_MERGE;
#endif
    g_bf_bdev.tag_set.driver_data = &g_bf_bdev;

    ret = blk_mq_alloc_tag_set(&g_bf_bdev.tag_set);
    if (ret) {
        pr_err(BF_BDEV_NAME ": failed to allocate blk-mq tag set (ret=%d)\n", ret);
        goto err_unregister_blkdev;
    }

    /* 4. Allocate gendisk with blk-mq queue */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
    {
        /*
         * 6.9+ takes the queue limits at allocation time; the old
         * blk_queue_*() setters were removed in 6.11.
         */
        struct queue_limits lim = {
            .logical_block_size  = (unsigned int)BF_BDEV_SECTOR_SIZE,
            .physical_block_size = (unsigned int)BF_BDEV_PHYS_BLOCK_SIZE,
            .max_hw_sectors      = BF_BDEV_MAX_SECTORS_KB * 2U,
        };

        g_bf_bdev.disk = blk_mq_alloc_disk(&g_bf_bdev.tag_set, &lim, &g_bf_bdev);
    }
    if (IS_ERR(g_bf_bdev.disk)) {
        ret = (int)PTR_ERR(g_bf_bdev.disk);
        pr_err(BF_BDEV_NAME ": failed to allocate gendisk (ret=%d)\n", ret);
        goto err_free_tag_set;
    }
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 14, 0)
    g_bf_bdev.disk = blk_mq_alloc_disk(&g_bf_bdev.tag_set, NULL);
    if (IS_ERR(g_bf_bdev.disk)) {
        ret = (int)PTR_ERR(g_bf_bdev.disk);
        pr_err(BF_BDEV_NAME ": failed to allocate gendisk (ret=%d)\n", ret);
        goto err_free_tag_set;
    }
#else
    {
        struct request_queue *q = blk_mq_init_queue(&g_bf_bdev.tag_set);
        if (IS_ERR(q)) {
            ret = (int)PTR_ERR(q);
            pr_err(BF_BDEV_NAME ": failed to init legacy queue (ret=%d)\n", ret);
            goto err_free_tag_set;
        }
        g_bf_bdev.disk = alloc_disk(BF_BDEV_MINORS);
        if (!g_bf_bdev.disk) {
            blk_cleanup_queue(q);
            ret = -ENOMEM;
            goto err_free_tag_set;
        }
        g_bf_bdev.disk->queue = q;
    }
#endif

    /* 5. Configure disk geometry and queue parameters */
    g_bf_bdev.disk->major = g_bf_bdev.major;
    g_bf_bdev.disk->first_minor = 0;
    g_bf_bdev.disk->minors = BF_BDEV_MINORS;
    g_bf_bdev.disk->fops = &bf_bdev_fops;
    g_bf_bdev.disk->private_data = &g_bf_bdev;
    snprintf(g_bf_bdev.disk->disk_name, DISK_NAME_LEN, "%s0", BF_BDEV_NAME);
    set_capacity(g_bf_bdev.disk, g_bf_bdev.capacity_sectors);

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
    blk_queue_logical_block_size(g_bf_bdev.disk->queue, (unsigned int)BF_BDEV_SECTOR_SIZE);
    blk_queue_physical_block_size(g_bf_bdev.disk->queue, (unsigned int)BF_BDEV_PHYS_BLOCK_SIZE);
    blk_queue_max_hw_sectors(g_bf_bdev.disk->queue, BF_BDEV_MAX_SECTORS_KB * 2U);
#endif

    /* 6. Publish disk node (/dev/blockforge0) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
    ret = add_disk(g_bf_bdev.disk);
    if (ret) {
        pr_err(BF_BDEV_NAME ": failed to add gendisk (ret=%d)\n", ret);
        goto err_put_disk;
    }
#else
    add_disk(g_bf_bdev.disk);
#endif

    pr_info(BF_BDEV_NAME ": /dev/blockforge0 initialized (%llu MiB, %u HW queues, %llu sectors)\n",
            (unsigned long long)BF_BDEV_DEFAULT_SIZE_MB, BF_BDEV_HW_QUEUES,
            (unsigned long long)g_bf_bdev.capacity_sectors);
    return 0;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
err_put_disk:
    put_disk(g_bf_bdev.disk);
#endif
err_free_tag_set:
    blk_mq_free_tag_set(&g_bf_bdev.tag_set);
err_unregister_blkdev:
    unregister_blkdev(g_bf_bdev.major, BF_BDEV_NAME);
err_vfree:
    vfree(g_bf_bdev.data);
    return ret;
}

void bf_bdev_module_exit(void)
{
    if (g_bf_bdev.disk) {
        del_gendisk(g_bf_bdev.disk);
        put_disk(g_bf_bdev.disk);
    }
    blk_mq_free_tag_set(&g_bf_bdev.tag_set);
    unregister_blkdev(g_bf_bdev.major, BF_BDEV_NAME);
    vfree(g_bf_bdev.data);

    pr_info(BF_BDEV_NAME ": /dev/blockforge0 removed cleanly\n");
}
