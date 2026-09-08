/**
 * @file file_backend.c
 * @brief POSIX file-backed storage device simulator.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "blockforge/block_device.h"

typedef struct bf_file_backend {
    int fd;
    char path[PATH_MAX];
} bf_file_backend_t;

static bf_status_t file_read_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks, void *buf)
{
    bf_file_backend_t *backend = (bf_file_backend_t *)dev->backend_priv;
    if (backend == NULL || backend->fd < 0) {
        return BF_ERR_DEVICE_CLOSED;
    }

    off_t offset = (off_t)(lba * (uint64_t)dev->block_size);
    size_t bytes_left = (size_t)num_blocks * (size_t)dev->block_size;
    uint8_t *ptr = (uint8_t *)buf;

    while (bytes_left > 0U) {
        ssize_t ret = pread(backend->fd, ptr, bytes_left, offset);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            return BF_ERR_IO;
        }

        if (ret == 0) {
            /* Unexpected end of file: short read */
            return BF_ERR_IO;
        }

        size_t bytes_read = (size_t)ret;
        ptr += bytes_read;
        bytes_left -= bytes_read;
        offset += (off_t)bytes_read;
    }

    return BF_STATUS_OK;
}

static bf_status_t file_write_blocks(bf_block_device_t *dev, uint64_t lba, uint32_t num_blocks, const void *buf)
{
    bf_file_backend_t *backend = (bf_file_backend_t *)dev->backend_priv;
    if (backend == NULL || backend->fd < 0) {
        return BF_ERR_DEVICE_CLOSED;
    }

    off_t offset = (off_t)(lba * (uint64_t)dev->block_size);
    size_t bytes_left = (size_t)num_blocks * (size_t)dev->block_size;
    const uint8_t *ptr = (const uint8_t *)buf;

    while (bytes_left > 0U) {
        ssize_t ret = pwrite(backend->fd, ptr, bytes_left, offset);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            return BF_ERR_IO;
        }

        if (ret == 0) {
            return BF_ERR_IO;
        }

        size_t bytes_written = (size_t)ret;
        ptr += bytes_written;
        bytes_left -= bytes_written;
        offset += (off_t)bytes_written;
    }

    return BF_STATUS_OK;
}

static bf_status_t file_flush(bf_block_device_t *dev)
{
    bf_file_backend_t *backend = (bf_file_backend_t *)dev->backend_priv;
    if (backend == NULL || backend->fd < 0) {
        return BF_ERR_DEVICE_CLOSED;
    }

#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (fcntl(backend->fd, F_FULLFSYNC) < 0) {
        if (fsync(backend->fd) < 0) {
            return BF_ERR_IO;
        }
    }
#else
    if (fdatasync(backend->fd) < 0) {
        if (fsync(backend->fd) < 0) {
            return BF_ERR_IO;
        }
    }
#endif

    return BF_STATUS_OK;
}

static bf_status_t file_close(bf_block_device_t *dev)
{
    bf_file_backend_t *backend = (bf_file_backend_t *)dev->backend_priv;
    if (backend == NULL) {
        return BF_STATUS_OK;
    }

    if (backend->fd >= 0) {
        if (close(backend->fd) < 0) {
            return BF_ERR_IO;
        }
        backend->fd = -1;
    }

    return BF_STATUS_OK;
}

static void file_destroy(bf_block_device_t *dev)
{
    if (dev == NULL) {
        return;
    }

    if (dev->backend_priv != NULL) {
        bf_file_backend_t *backend = (bf_file_backend_t *)dev->backend_priv;
        if (backend->fd >= 0) {
            (void)close(backend->fd);
            backend->fd = -1;
        }
        free(backend);
        dev->backend_priv = NULL;
    }

    free(dev);
}

static const bf_block_device_ops_t s_file_ops = {
    .read_blocks  = file_read_blocks,
    .write_blocks = file_write_blocks,
    .flush        = file_flush,
    .close        = file_close,
    .destroy      = file_destroy,
};

bf_status_t bf_file_device_open(const char *path,
                                uint64_t size_bytes,
                                uint32_t block_size,
                                uint32_t flags,
                                bf_block_device_t **out_dev)
{
    if (path == NULL || out_dev == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_dev = NULL;

    /* Validate block size: power of two and at least 512 bytes */
    if (block_size < (uint32_t)BF_SECTOR_SIZE || !BF_IS_POWER_OF_TWO(block_size)) {
        return BF_ERR_INVALID_ARG;
    }

    int open_flags = 0;
    if ((flags & BF_DEV_F_READONLY) != 0U) {
        open_flags |= O_RDONLY;
    } else {
        open_flags |= O_RDWR;
    }

    if ((flags & BF_DEV_F_CREATE) != 0U) {
        open_flags |= O_CREAT;
    }

    if ((flags & BF_DEV_F_TRUNC) != 0U) {
        open_flags |= O_TRUNC;
    }

#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif

#ifdef O_DIRECT
    if ((flags & BF_DEV_F_DIRECT) != 0U) {
        open_flags |= O_DIRECT;
    }
#endif

#ifdef O_SYNC
    if ((flags & BF_DEV_F_SYNC) != 0U) {
        open_flags |= O_SYNC;
    }
#endif

    mode_t mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
    int fd = open(path, open_flags, mode);
    if (fd < 0) {
        if (errno == ENOENT) {
            return BF_ERR_NOT_FOUND;
        }
        return BF_ERR_IO;
    }

#if defined(__APPLE__) && defined(F_NOCACHE)
    if ((flags & BF_DEV_F_DIRECT) != 0U) {
        (void)fcntl(fd, F_NOCACHE, 1);
    }
#endif

    struct stat st;
    if (fstat(fd, &st) < 0) {
        (void)close(fd);
        return BF_ERR_IO;
    }

    uint64_t actual_size = size_bytes;

    if (actual_size == 0ULL) {
        if (st.st_size <= 0) {
            (void)close(fd);
            return BF_ERR_INVALID_ARG;
        }
        actual_size = (uint64_t)st.st_size;
    } else {
        /* Ensure requested size is block-aligned */
        if (!BF_IS_ALIGNED(actual_size, block_size)) {
            (void)close(fd);
            return BF_ERR_ALIGNMENT;
        }

        /* If file is smaller than requested capacity, resize/preallocate */
        if ((uint64_t)st.st_size < actual_size) {
#if defined(__linux__)
            /* posix_fallocate allocates physical blocks on Linux */
            int ret = posix_fallocate(fd, 0, (off_t)actual_size);
            if (ret != 0) {
                if (ftruncate(fd, (off_t)actual_size) < 0) {
                    (void)close(fd);
                    return BF_ERR_IO;
                }
            }
#elif defined(__APPLE__)
            fstore_t fst;
            fst.fst_flags = F_ALLOCATEALL;
            fst.fst_posmode = F_PEOFPOSMODE;
            fst.fst_offset = 0;
            fst.fst_length = (off_t)actual_size;
            fst.fst_bytesalloc = 0;
            if (fcntl(fd, F_PREALLOCATE, &fst) < 0) {
                if (ftruncate(fd, (off_t)actual_size) < 0) {
                    (void)close(fd);
                    return BF_ERR_IO;
                }
            } else {
                if (ftruncate(fd, (off_t)actual_size) < 0) {
                    (void)close(fd);
                    return BF_ERR_IO;
                }
            }
#else
            if (ftruncate(fd, (off_t)actual_size) < 0) {
                (void)close(fd);
                return BF_ERR_IO;
            }
#endif
        }
    }

    if (!BF_IS_ALIGNED(actual_size, block_size)) {
        (void)close(fd);
        return BF_ERR_ALIGNMENT;
    }

    bf_file_backend_t *backend = (bf_file_backend_t *)calloc(1U, sizeof(bf_file_backend_t));
    if (backend == NULL) {
        (void)close(fd);
        return BF_ERR_NO_MEM;
    }

    backend->fd = fd;
    size_t path_len = strlen(path);
    if (path_len >= sizeof(backend->path)) {
        free(backend);
        (void)close(fd);
        return BF_ERR_INVALID_ARG;
    }
    (void)strncpy(backend->path, path, sizeof(backend->path) - 1U);

    bf_block_device_t *dev = (bf_block_device_t *)calloc(1U, sizeof(bf_block_device_t));
    if (dev == NULL) {
        free(backend);
        (void)close(fd);
        return BF_ERR_NO_MEM;
    }

    dev->ops = &s_file_ops;
    dev->total_blocks = actual_size / (uint64_t)block_size;
    dev->block_size = block_size;
    dev->flags = flags;
    dev->is_open = true;
    dev->backend_priv = backend;

    *out_dev = dev;
    return BF_STATUS_OK;
}

bf_status_t bf_file_device_get_fd(const bf_block_device_t *dev, int *out_fd)
{
    if (dev == NULL || out_fd == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (!dev->is_open || dev->backend_priv == NULL) {
        return BF_ERR_DEVICE_CLOSED;
    }
    const bf_file_backend_t *backend = (const bf_file_backend_t *)dev->backend_priv;
    if (backend->fd < 0) {
        return BF_ERR_DEVICE_CLOSED;
    }
    *out_fd = backend->fd;
    return BF_STATUS_OK;
}
