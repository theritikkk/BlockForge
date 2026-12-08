/**
 * @file virtual_bdev.c
 * @brief Implementation of BlockForge userspace virtual block device and blk-mq emulation.
 */

#include "blockforge/virtual_bdev.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/ioctl.h>
#include <linux/fs.h>
#endif

/* ========================================================================== */
/* Internal Virtual Block Device Handle                                       */
/* ========================================================================== */

struct bf_virtual_bdev {
    int                 fd;
    bool                is_live;
    uint64_t            capacity_bytes;
    uint64_t            total_sectors;
    uint32_t            logical_block_size;
    uint32_t            physical_block_size;
    uint32_t            hw_queues;
    uint32_t            queue_depth;
    char                path[128];
    uint8_t            *backing_mem;
    pthread_mutex_t     lock;
    bf_bdev_stats_t     stats;
    uint64_t            total_latency_ns;
};

/* ========================================================================== */
/* Public API Implementation                                                  */
/* ========================================================================== */

bf_status_t bf_virtual_bdev_open(const char *path, size_t size_mb, bf_virtual_bdev_t **out_dev)
{
    bf_virtual_bdev_t *dev;
    const char *dev_path;
    size_t alloc_mb;
    int ret;

    if (out_dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    dev_path = (path != NULL) ? path : BF_VDEV_PATH;
    alloc_mb = (size_mb > 0U) ? size_mb : (size_t)BF_VDEV_DEFAULT_SIZE_MB;

    dev = (bf_virtual_bdev_t *)calloc(1U, sizeof(*dev));
    if (dev == NULL) {
        return BF_ERR_NO_MEM;
    }

    dev->fd = -1;
    dev->is_live = false;
    dev->logical_block_size = (uint32_t)BF_VDEV_SECTOR_SIZE;
    dev->physical_block_size = (uint32_t)BF_VDEV_PHYS_BLOCK_SIZE;
    dev->hw_queues = BF_VDEV_HW_QUEUES;
    dev->queue_depth = BF_VDEV_QUEUE_DEPTH;
    (void)strncpy(dev->path, dev_path, sizeof(dev->path) - 1U);

    ret = pthread_mutex_init(&dev->lock, NULL);
    if (ret != 0) {
        free(dev);
        return BF_ERR_INTERNAL;
    }

    /* Attempt to open real Linux block device node if present */
    dev->fd = open(dev_path, O_RDWR);
    if (dev->fd >= 0) {
#ifdef __linux__
#ifdef BLKGETSIZE64
        uint64_t real_cap = 0ULL;
        if (ioctl(dev->fd, BLKGETSIZE64, &real_cap) == 0 && real_cap > 0ULL) {
            dev->capacity_bytes = real_cap;
        }
#endif
#endif
        if (dev->capacity_bytes == 0ULL) {
            struct stat st;
            if (fstat(dev->fd, &st) == 0 && st.st_size > 0) {
                dev->capacity_bytes = (uint64_t)st.st_size;
            } else {
                dev->capacity_bytes = (uint64_t)alloc_mb * 1024ULL * 1024ULL;
            }
        }
        dev->total_sectors = dev->capacity_bytes / BF_VDEV_SECTOR_SIZE;
        dev->is_live = true;
    } else {
        /* Fall back to high-fidelity in-memory blk-mq emulation */
        dev->capacity_bytes = (uint64_t)alloc_mb * 1024ULL * 1024ULL;
        dev->total_sectors = dev->capacity_bytes / BF_VDEV_SECTOR_SIZE;

        ret = posix_memalign((void **)&dev->backing_mem, 4096U, dev->capacity_bytes);
        if (ret != 0 || dev->backing_mem == NULL) {
            (void)pthread_mutex_destroy(&dev->lock);
            free(dev);
            return BF_ERR_NO_MEM;
        }
        (void)memset(dev->backing_mem, 0, dev->capacity_bytes);
    }

    *out_dev = dev;
    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_close(bf_virtual_bdev_t *dev)
{
    if (dev == NULL) {
        return BF_STATUS_OK;
    }

    if (dev->is_live && dev->fd >= 0) {
        (void)close(dev->fd);
        dev->fd = -1;
    }

    if (!dev->is_live && dev->backing_mem != NULL) {
        free(dev->backing_mem);
        dev->backing_mem = NULL;
    }

    (void)pthread_mutex_destroy(&dev->lock);
    free(dev);
    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_read(bf_virtual_bdev_t *dev, uint64_t sector,
                                 uint32_t num_sectors, void *buf)
{
    struct timespec ts_start, ts_end;
    uint64_t offset;
    size_t bytes;
    uint64_t elapsed_ns;

    if (dev == NULL || buf == NULL || num_sectors == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if (sector + (uint64_t)num_sectors > dev->total_sectors) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    offset = sector * BF_VDEV_SECTOR_SIZE;
    bytes = (size_t)num_sectors * (size_t)BF_VDEV_SECTOR_SIZE;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_start);

    if (dev->is_live) {
        ssize_t n = pread(dev->fd, buf, bytes, (off_t)offset);
        if (n < 0 || (size_t)n != bytes) {
            return BF_ERR_IO;
        }
    } else {
        (void)pthread_mutex_lock(&dev->lock);
        (void)memcpy(buf, dev->backing_mem + offset, bytes);
        (void)pthread_mutex_unlock(&dev->lock);
    }

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_end);
    elapsed_ns = (uint64_t)((ts_end.tv_sec - ts_start.tv_sec) * 1000000000L +
                            (ts_end.tv_nsec - ts_start.tv_nsec));

    (void)pthread_mutex_lock(&dev->lock);
    dev->stats.read_ops++;
    dev->stats.read_bytes += (uint64_t)bytes;
    dev->total_latency_ns += elapsed_ns;
    if (dev->stats.read_ops + dev->stats.write_ops > 0ULL) {
        dev->stats.avg_latency_ns = dev->total_latency_ns /
            (dev->stats.read_ops + dev->stats.write_ops);
    }
    (void)pthread_mutex_unlock(&dev->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_write(bf_virtual_bdev_t *dev, uint64_t sector,
                                  uint32_t num_sectors, const void *buf)
{
    struct timespec ts_start, ts_end;
    uint64_t offset;
    size_t bytes;
    uint64_t elapsed_ns;

    if (dev == NULL || buf == NULL || num_sectors == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if (sector + (uint64_t)num_sectors > dev->total_sectors) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    offset = sector * BF_VDEV_SECTOR_SIZE;
    bytes = (size_t)num_sectors * (size_t)BF_VDEV_SECTOR_SIZE;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_start);

    if (dev->is_live) {
        ssize_t n = pwrite(dev->fd, buf, bytes, (off_t)offset);
        if (n < 0 || (size_t)n != bytes) {
            return BF_ERR_IO;
        }
    } else {
        (void)pthread_mutex_lock(&dev->lock);
        (void)memcpy(dev->backing_mem + offset, buf, bytes);
        (void)pthread_mutex_unlock(&dev->lock);
    }

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_end);
    elapsed_ns = (uint64_t)((ts_end.tv_sec - ts_start.tv_sec) * 1000000000L +
                            (ts_end.tv_nsec - ts_start.tv_nsec));

    (void)pthread_mutex_lock(&dev->lock);
    dev->stats.write_ops++;
    dev->stats.write_bytes += (uint64_t)bytes;
    dev->total_latency_ns += elapsed_ns;
    if (dev->stats.read_ops + dev->stats.write_ops > 0ULL) {
        dev->stats.avg_latency_ns = dev->total_latency_ns /
            (dev->stats.read_ops + dev->stats.write_ops);
    }
    (void)pthread_mutex_unlock(&dev->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_discard(bf_virtual_bdev_t *dev, uint64_t sector,
                                    uint32_t num_sectors)
{
    uint64_t offset;
    size_t bytes;

    if (dev == NULL || num_sectors == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if (sector + (uint64_t)num_sectors > dev->total_sectors) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    offset = sector * BF_VDEV_SECTOR_SIZE;
    bytes = (size_t)num_sectors * (size_t)BF_VDEV_SECTOR_SIZE;

    if (dev->is_live) {
        /* On live block device, write zeroes if ioctl BLKDISCARD not exposed directly */
        char zero_buf[4096];
        size_t written = 0U;
        (void)memset(zero_buf, 0, sizeof(zero_buf));

        while (written < bytes) {
            size_t chunk = (bytes - written > sizeof(zero_buf)) ? sizeof(zero_buf) : (bytes - written);
            ssize_t n = pwrite(dev->fd, zero_buf, chunk, (off_t)(offset + (uint64_t)written));
            if (n < 0) {
                return BF_ERR_IO;
            }
            written += (size_t)n;
        }
    } else {
        (void)pthread_mutex_lock(&dev->lock);
        (void)memset(dev->backing_mem + offset, 0, bytes);
        (void)pthread_mutex_unlock(&dev->lock);
    }

    (void)pthread_mutex_lock(&dev->lock);
    dev->stats.discard_ops++;
    (void)pthread_mutex_unlock(&dev->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_flush(bf_virtual_bdev_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (dev->is_live) {
        if (fsync(dev->fd) != 0) {
            return BF_ERR_IO;
        }
    } else {
        __sync_synchronize();
    }

    (void)pthread_mutex_lock(&dev->lock);
    dev->stats.flush_ops++;
    (void)pthread_mutex_unlock(&dev->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_get_geometry(const bf_virtual_bdev_t *dev,
                                         bf_bdev_geometry_t *out_geo)
{
    if (dev == NULL || out_geo == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    (void)memset(out_geo, 0, sizeof(*out_geo));
    out_geo->total_sectors = dev->total_sectors;
    out_geo->capacity_bytes = dev->capacity_bytes;
    out_geo->logical_block_size = dev->logical_block_size;
    out_geo->physical_block_size = dev->physical_block_size;
    out_geo->hw_queues = dev->hw_queues;
    out_geo->queue_depth = dev->queue_depth;
    (void)strncpy(out_geo->device_name, BF_VDEV_NAME, sizeof(out_geo->device_name) - 1U);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_get_stats(const bf_virtual_bdev_t *dev,
                                      bf_bdev_stats_t *out_stats)
{
    if (dev == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock((pthread_mutex_t *)&dev->lock);
    *out_stats = dev->stats;
    (void)pthread_mutex_unlock((pthread_mutex_t *)&dev->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_virtual_bdev_reset_stats(bf_virtual_bdev_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&dev->lock);
    (void)memset(&dev->stats, 0, sizeof(dev->stats));
    dev->total_latency_ns = 0ULL;
    (void)pthread_mutex_unlock(&dev->lock);

    return BF_STATUS_OK;
}

bool bf_virtual_bdev_is_live(const bf_virtual_bdev_t *dev)
{
    return (dev != NULL) ? dev->is_live : false;
}

bf_status_t bf_virtual_bdev_write_mbr(bf_virtual_bdev_t *dev, uint32_t start_sector,
                                      uint32_t num_sectors, uint8_t part_type)
{
    uint8_t mbr_sector[BF_VDEV_SECTOR_SIZE];
    uint8_t *entry;
    bf_status_t status;

    if (dev == NULL || start_sector == 0U || num_sectors == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if ((uint64_t)start_sector + (uint64_t)num_sectors > dev->total_sectors) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* Read existing Sector 0 or zero initialize */
    if (bf_virtual_bdev_read(dev, 0ULL, 1U, mbr_sector) != BF_STATUS_OK) {
        (void)memset(mbr_sector, 0, sizeof(mbr_sector));
    }

    /* Partition Entry 0 is at offset 446 (0x1BE) */
    entry = &mbr_sector[446];
    entry[0] = 0x80U;                       /* Active / Bootable */
    entry[1] = 0x00U;                       /* Starting CHS head */
    entry[2] = 0x01U;                       /* Starting CHS sector */
    entry[3] = 0x01U;                       /* Starting CHS cylinder */
    entry[4] = part_type;                   /* Partition type (e.g. 0x83 = Linux) */
    entry[5] = 0xFEU;                       /* Ending CHS head */
    entry[6] = 0xFFU;                       /* Ending CHS sector */
    entry[7] = 0xFFU;                       /* Ending CHS cylinder */

    /* LBA Start (Little Endian uint32_t) */
    entry[8]  = (uint8_t)(start_sector & 0xFFU);
    entry[9]  = (uint8_t)((start_sector >> 8U) & 0xFFU);
    entry[10] = (uint8_t)((start_sector >> 16U) & 0xFFU);
    entry[11] = (uint8_t)((start_sector >> 24U) & 0xFFU);

    /* Total Sectors (Little Endian uint32_t) */
    entry[12] = (uint8_t)(num_sectors & 0xFFU);
    entry[13] = (uint8_t)((num_sectors >> 8U) & 0xFFU);
    entry[14] = (uint8_t)((num_sectors >> 16U) & 0xFFU);
    entry[15] = (uint8_t)((num_sectors >> 24U) & 0xFFU);

    /* MBR Signature 0x55, 0xAA at 510..511 */
    mbr_sector[510] = 0x55U;
    mbr_sector[511] = 0xAAU;

    status = bf_virtual_bdev_write(dev, 0ULL, 1U, mbr_sector);
    return status;
}

bf_status_t bf_virtual_bdev_read_mbr(bf_virtual_bdev_t *dev, uint32_t part_index,
                                     bf_bdev_partition_t *out_part)
{
    uint8_t mbr_sector[BF_VDEV_SECTOR_SIZE];
    const uint8_t *entry;
    bf_status_t status;
    uint32_t lba_start;
    uint32_t num_sectors;

    if (dev == NULL || out_part == NULL || part_index >= 4U) {
        return BF_ERR_INVALID_ARG;
    }

    status = bf_virtual_bdev_read(dev, 0ULL, 1U, mbr_sector);
    if (status != BF_STATUS_OK) {
        return status;
    }

    /* Validate MBR magic 0x55, 0xAA */
    if (mbr_sector[510] != 0x55U || mbr_sector[511] != 0xAAU) {
        return BF_ERR_NOT_FOUND;
    }

    entry = &mbr_sector[446U + (part_index * 16U)];
    lba_start = (uint32_t)entry[8] |
                ((uint32_t)entry[9] << 8U) |
                ((uint32_t)entry[10] << 16U) |
                ((uint32_t)entry[11] << 24U);

    num_sectors = (uint32_t)entry[12] |
                  ((uint32_t)entry[13] << 8U) |
                  ((uint32_t)entry[14] << 16U) |
                  ((uint32_t)entry[15] << 24U);

    out_part->status = entry[0];
    out_part->partition_type = entry[4];
    out_part->lba_start = lba_start;
    out_part->num_sectors = num_sectors;

    return BF_STATUS_OK;
}
