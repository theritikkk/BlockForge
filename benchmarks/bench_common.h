/**
 * @file bench_common.h
 * @brief Shared helpers for benchmarks that must measure the storage device,
 *        not the operating system's page cache.
 *
 * Without O_DIRECT every pread()/pwrite() on a freshly written file is served
 * from the kernel page cache, so "disk" benchmarks report memory bandwidth
 * (millions of IOPS on a cloud volume that can do a few thousand). These
 * helpers create the backing file through a normal descriptor, flush it and
 * evict it from the page cache, then reopen it so the measured I/O bypasses
 * the cache:
 *   - Linux:  O_DIRECT (buffers, offsets and lengths must be 4 KiB aligned)
 *   - macOS:  F_NOCACHE
 * If the filesystem rejects O_DIRECT (tmpfs, some overlay filesystems) the
 * helpers fall back to buffered I/O and say so in the reported mode string.
 */

#ifndef BLOCKFORGE_BENCH_COMMON_H
#define BLOCKFORGE_BENCH_COMMON_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/core.h"

#define BENCH_FILL_CHUNK (1024U * 1024U)

/**
 * Creates (or truncates) @p path, fills @p size_bytes with @p fill_byte, makes
 * it durable and evicts it from the page cache.
 *
 * @return 0 on success, -1 on failure (with a message on stderr).
 */
static BF_UNUSED int bench_prepare_file(const char *path, uint64_t size_bytes, uint8_t fill_byte)
{
    (void)unlink(path);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror("bench: create backing file");
        return -1;
    }

    void *chunk = NULL;
    if (posix_memalign(&chunk, 4096U, BENCH_FILL_CHUNK) != 0 || chunk == NULL) {
        (void)close(fd);
        return -1;
    }
    memset(chunk, fill_byte, BENCH_FILL_CHUNK);

    for (uint64_t off = 0U; off < size_bytes; off += BENCH_FILL_CHUNK) {
        size_t len = (size_bytes - off < BENCH_FILL_CHUNK) ? (size_t)(size_bytes - off) : BENCH_FILL_CHUNK;
        if (pwrite(fd, chunk, len, (off_t)off) != (ssize_t)len) {
            perror("bench: fill backing file");
            free(chunk);
            (void)close(fd);
            return -1;
        }
    }
    free(chunk);

    if (fsync(fd) != 0) {
        perror("bench: fsync backing file");
        (void)close(fd);
        return -1;
    }
#if defined(POSIX_FADV_DONTNEED)
    /* Drop the just-written pages so the first measured reads go to the device */
    (void)posix_fadvise(fd, 0, (off_t)size_bytes, POSIX_FADV_DONTNEED);
#endif
    (void)close(fd);
    return 0;
}

/**
 * Opens @p path read-write, bypassing the page cache where the platform and
 * filesystem allow it.
 *
 * @param[out] out_mode Human-readable description of the I/O mode in effect.
 * @return file descriptor, or -1 on failure.
 */
static BF_UNUSED int bench_open_uncached(const char *path, const char **out_mode)
{
    const char *mode = "buffered (page cache)";
    int fd = -1;

#if defined(O_DIRECT)
    fd = open(path, O_RDWR | O_DIRECT);
    if (fd >= 0) {
        mode = "O_DIRECT (bypasses page cache)";
    } else if (errno == EINVAL) {
        fd = open(path, O_RDWR);
        mode = "buffered: this filesystem rejects O_DIRECT (results include page cache)";
    }
#else
    fd = open(path, O_RDWR);
#if defined(__APPLE__) && defined(F_NOCACHE)
    if (fd >= 0 && fcntl(fd, F_NOCACHE, 1) == 0) {
        mode = "F_NOCACHE (macOS, bypasses unified buffer cache)";
    }
#endif
#endif

    if (fd < 0) {
        perror("bench: open backing file");
        return -1;
    }
    if (out_mode != NULL) {
        *out_mode = mode;
    }
    return fd;
}

#endif /* BLOCKFORGE_BENCH_COMMON_H */
