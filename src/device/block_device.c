/**
 * @file block_device.c
 * @brief Common block device wrapper enforcing bounds, alignment, and lifecycle checks.
 */

#include "blockforge/block_device.h"

bf_status_t bf_dev_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks, void *buf)
{
    if (dev == NULL || buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (!dev->is_open) {
        return BF_ERR_DEVICE_CLOSED;
    }

    if (num_blocks == 0U) {
        return BF_STATUS_OK;
    }

    /* Integer overflow protection */
    if (UINT64_MAX - lba < (uint64_t)num_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* Boundary bounds check */
    if (lba + (uint64_t)num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* Buffer alignment check */
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    if (dev->ops == NULL || dev->ops->read_blocks == NULL) {
        return BF_ERR_UNSUPPORTED;
    }

    return dev->ops->read_blocks(dev, lba, num_blocks, buf);
}

bf_status_t bf_dev_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks,
                                const void *buf)
{
    if (dev == NULL || buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (!dev->is_open) {
        return BF_ERR_DEVICE_CLOSED;
    }

    if ((dev->flags & BF_DEV_F_READONLY) != 0U) {
        return BF_ERR_UNSUPPORTED;
    }

    if (num_blocks == 0U) {
        return BF_STATUS_OK;
    }

    /* Integer overflow protection */
    if (UINT64_MAX - lba < (uint64_t)num_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* Boundary bounds check */
    if (lba + (uint64_t)num_blocks > dev->total_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* Buffer alignment check */
    if (!BF_IS_ALIGNED(buf, dev->block_size)) {
        return BF_ERR_ALIGNMENT;
    }

    if (dev->ops == NULL || dev->ops->write_blocks == NULL) {
        return BF_ERR_UNSUPPORTED;
    }

    return dev->ops->write_blocks(dev, lba, num_blocks, buf);
}

bf_status_t bf_dev_flush(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (!dev->is_open) {
        return BF_ERR_DEVICE_CLOSED;
    }

    if (dev->ops == NULL || dev->ops->flush == NULL) {
        return BF_ERR_UNSUPPORTED;
    }

    return dev->ops->flush(dev);
}

bf_status_t bf_dev_close(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (!dev->is_open) {
        return BF_STATUS_OK;
    }

    bf_status_t status = BF_STATUS_OK;
    if (dev->ops != NULL && dev->ops->close != NULL) {
        status = dev->ops->close(dev);
    }

    dev->is_open = false;
    return status;
}

void bf_dev_destroy(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return;
    }

    if (dev->is_open) {
        (void)bf_dev_close(dev);
    }

    if (dev->ops != NULL && dev->ops->destroy != NULL) {
        dev->ops->destroy(dev);
    }
}

uint64_t bf_dev_get_total_blocks(const bf_block_device_t *dev)
{
    return (dev != NULL) ? dev->total_blocks : 0ULL;
}

uint32_t bf_dev_get_block_size(const bf_block_device_t *dev)
{
    return (dev != NULL) ? dev->block_size : 0U;
}

uint64_t bf_dev_get_capacity_bytes(const bf_block_device_t *dev)
{
    if (dev == NULL) {
        return 0ULL;
    }
    return dev->total_blocks * (uint64_t)dev->block_size;
}

uint32_t bf_dev_get_flags(const bf_block_device_t *dev)
{
    return (dev != NULL) ? dev->flags : 0U;
}

bool bf_dev_is_open(const bf_block_device_t *dev)
{
    return (dev != NULL) && dev->is_open;
}
