/**
 * @file wal.c
 * @brief Implementation of Write-Ahead Log (WAL) and ARIES crash recovery engine.
 */

#include "blockforge/wal.h"
#include "blockforge/crc32.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct bf_wal {
    char             path[256];
    int              fd;
    uint32_t         flags;
    bf_wal_header_t  header;
    uint64_t         append_offset;
    uint64_t         last_lsn;
    uint64_t         next_tx_id;
    pthread_mutex_t  lock;
    bf_wal_stats_t   stats;
};

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static uint32_t compute_header_crc(const bf_wal_header_t *hdr)
{
    bf_wal_header_t temp = *hdr;
    temp.header_crc32 = 0U;
    return bf_crc32(&temp, offsetof(bf_wal_header_t, header_crc32));
}

static uint32_t compute_record_header_crc(const bf_wal_record_header_t *rec)
{
    bf_wal_record_header_t temp = *rec;
    temp.header_crc32 = 0U;
    return bf_crc32(&temp, offsetof(bf_wal_record_header_t, header_crc32));
}

static bf_status_t wal_write_header_locked(bf_wal_t *wal)
{
    wal->header.header_crc32 = compute_header_crc(&wal->header);

    const uint8_t *ptr = (const uint8_t *)&wal->header;
    size_t remaining = sizeof(bf_wal_header_t);
    off_t offset = 0;

    while (remaining > 0) {
        ssize_t written = pwrite(wal->fd, ptr, remaining, offset);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return BF_ERR_IO;
        }
        ptr += written;
        remaining -= (size_t)written;
        offset += written;
    }

#if defined(__APPLE__) && defined(F_FULLFSYNC)
    (void)fcntl(wal->fd, F_FULLFSYNC);
#else
    (void)fdatasync(wal->fd);
#endif

    return BF_STATUS_OK;
}

static bf_status_t wal_append_record_locked(bf_wal_t *wal,
                                            uint32_t type,
                                            uint64_t tx_id,
                                            uint64_t lba,
                                            uint32_t block_count,
                                            const void *payload,
                                            uint32_t payload_len,
                                            uint64_t *out_lsn)
{
    uint64_t lsn = ++wal->last_lsn;

    bf_wal_record_header_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.lsn = lsn;
    rec.prev_lsn = 0ULL;
    rec.tx_id = tx_id;
    rec.type = type;
    rec.target_lba = lba;
    rec.block_count = block_count;
    rec.payload_len = payload_len;
    rec.payload_crc32 = (payload != NULL && payload_len > 0) ? bf_crc32(payload, payload_len) : 0U;
    rec.header_crc32 = compute_record_header_crc(&rec);

    /* Write record header */
    const uint8_t *hdr_ptr = (const uint8_t *)&rec;
    size_t hdr_rem = sizeof(rec);
    off_t off = (off_t)wal->append_offset;

    while (hdr_rem > 0) {
        ssize_t w = pwrite(wal->fd, hdr_ptr, hdr_rem, off);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return BF_ERR_IO;
        }
        hdr_ptr += w;
        hdr_rem -= (size_t)w;
        off += w;
    }
    wal->append_offset += sizeof(rec);
    wal->stats.total_bytes_written += sizeof(rec);

    /* Write payload if present */
    if (payload != NULL && payload_len > 0) {
        const uint8_t *payload_ptr = (const uint8_t *)payload;
        size_t p_rem = payload_len;
        while (p_rem > 0) {
            ssize_t w = pwrite(wal->fd, payload_ptr, p_rem, off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return BF_ERR_IO;
            }
            payload_ptr += w;
            p_rem -= (size_t)w;
            off += w;
        }
        wal->append_offset += payload_len;
        wal->stats.total_bytes_written += payload_len;
    }

    wal->stats.total_records_written++;
    if (out_lsn != NULL) {
        *out_lsn = lsn;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_wal_open(const char *wal_path, uint32_t flags, bf_wal_t **out_wal)
{
    if (wal_path == NULL || out_wal == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_wal = NULL;

    int open_flags = O_RDWR;
    if ((flags & BF_WAL_F_CREATE) != 0U) {
        open_flags |= O_CREAT;
    }
    if ((flags & BF_WAL_F_TRUNC) != 0U) {
        open_flags |= O_TRUNC;
    }

    mode_t mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
    int fd = open(wal_path, open_flags, mode);
    if (fd < 0) {
        if (errno == ENOENT) {
            return BF_ERR_NOT_FOUND;
        }
        return BF_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) < 0) {
        (void)close(fd);
        return BF_ERR_IO;
    }

    bf_wal_t *wal = (bf_wal_t *)calloc(1, sizeof(bf_wal_t));
    if (wal == NULL) {
        (void)close(fd);
        return BF_ERR_NO_MEM;
    }

    strncpy(wal->path, wal_path, sizeof(wal->path) - 1U);
    wal->fd = fd;
    wal->flags = flags;
    pthread_mutex_init(&wal->lock, NULL);

    if (st.st_size < (off_t)sizeof(bf_wal_header_t) || ((flags & BF_WAL_F_TRUNC) != 0U)) {
        /* Initialize brand new WAL file */
        wal->header.magic = BF_WAL_MAGIC;
        wal->header.version = BF_WAL_VERSION;
        wal->header.block_size = BF_WAL_HEADER_SIZE;
        wal->header.created_at_ns = get_monotonic_ns();
        wal->header.checkpoint_lsn = 0ULL;
        wal->header.checkpoint_offset = sizeof(bf_wal_header_t);

        bf_status_t st_hdr = wal_write_header_locked(wal);
        if (st_hdr != BF_STATUS_OK) {
            pthread_mutex_destroy(&wal->lock);
            (void)close(fd);
            free(wal);
            return st_hdr;
        }

        wal->append_offset = sizeof(bf_wal_header_t);
        wal->last_lsn = 0ULL;
        wal->next_tx_id = 1ULL;
    } else {
        /* Read existing header */
        ssize_t r = pread(fd, &wal->header, sizeof(bf_wal_header_t), 0);
        if (r != (ssize_t)sizeof(bf_wal_header_t)) {
            pthread_mutex_destroy(&wal->lock);
            (void)close(fd);
            free(wal);
            return BF_ERR_IO;
        }

        if (wal->header.magic != BF_WAL_MAGIC) {
            pthread_mutex_destroy(&wal->lock);
            (void)close(fd);
            free(wal);
            return BF_ERR_CORRUPT;
        }

        if (wal->header.header_crc32 != compute_header_crc(&wal->header)) {
            pthread_mutex_destroy(&wal->lock);
            (void)close(fd);
            free(wal);
            return BF_ERR_CORRUPT;
        }

        wal->append_offset = (uint64_t)st.st_size;
        wal->last_lsn = wal->header.checkpoint_lsn;
        wal->next_tx_id = 1ULL;

        /* Scan forward from checkpoint_offset to find max LSN and next tx_id */
        off_t scan_off = (off_t)wal->header.checkpoint_offset;
        while (scan_off < st.st_size) {
            bf_wal_record_header_t rec;
            ssize_t rec_r = pread(fd, &rec, sizeof(rec), scan_off);
            if (rec_r != (ssize_t)sizeof(rec)) {
                break;
            }
            if (rec.header_crc32 != compute_record_header_crc(&rec)) {
                break;
            }
            if (rec.lsn > wal->last_lsn) {
                wal->last_lsn = rec.lsn;
            }
            if (rec.tx_id >= wal->next_tx_id) {
                wal->next_tx_id = rec.tx_id + 1ULL;
            }
            scan_off += (off_t)(sizeof(rec) + rec.payload_len);
        }
    }

    *out_wal = wal;
    return BF_STATUS_OK;
}

bf_status_t bf_wal_begin_tx(bf_wal_t *wal, uint64_t *out_tx_id, uint64_t *out_lsn)
{
    if (wal == NULL || out_tx_id == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wal->lock);

    uint64_t tx_id = wal->next_tx_id++;
    *out_tx_id = tx_id;

    bf_status_t st = wal_append_record_locked(wal,
                                              BF_WAL_REC_TX_BEGIN,
                                              tx_id,
                                              0ULL,
                                              0U,
                                              NULL,
                                              0U,
                                              out_lsn);

    if (st == BF_STATUS_OK) {
        wal->stats.tx_begun++;
    }

    pthread_mutex_unlock(&wal->lock);
    return st;
}

bf_status_t bf_wal_log_write(bf_wal_t *wal,
                             uint64_t tx_id,
                             uint64_t lba,
                             uint32_t block_count,
                             const void *buf,
                             uint64_t *out_lsn)
{
    if (wal == NULL || buf == NULL || block_count == 0) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t payload_len = block_count * BF_WAL_HEADER_SIZE;

    pthread_mutex_lock(&wal->lock);

    bf_status_t st = wal_append_record_locked(wal,
                                              BF_WAL_REC_DATA_WRITE,
                                              tx_id,
                                              lba,
                                              block_count,
                                              buf,
                                              payload_len,
                                              out_lsn);

    pthread_mutex_unlock(&wal->lock);
    return st;
}

bf_status_t bf_wal_commit_tx(bf_wal_t *wal, uint64_t tx_id, bool sync_to_disk, uint64_t *out_lsn)
{
    if (wal == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wal->lock);

    bf_status_t st = wal_append_record_locked(wal,
                                              BF_WAL_REC_TX_COMMIT,
                                              tx_id,
                                              0ULL,
                                              0U,
                                              NULL,
                                              0U,
                                              out_lsn);

    if (st == BF_STATUS_OK) {
        wal->stats.tx_committed++;
        if (sync_to_disk || ((wal->flags & BF_WAL_F_SYNC) != 0U)) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
            (void)fcntl(wal->fd, F_FULLFSYNC);
#else
            (void)fdatasync(wal->fd);
#endif
            wal->stats.sync_ops++;
            wal->stats.last_flushed_lsn = wal->last_lsn;
        }
    }

    pthread_mutex_unlock(&wal->lock);
    return st;
}

bf_status_t bf_wal_abort_tx(bf_wal_t *wal, uint64_t tx_id, uint64_t *out_lsn)
{
    if (wal == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wal->lock);

    bf_status_t st = wal_append_record_locked(wal,
                                              BF_WAL_REC_TX_ABORT,
                                              tx_id,
                                              0ULL,
                                              0U,
                                              NULL,
                                              0U,
                                              out_lsn);

    if (st == BF_STATUS_OK) {
        wal->stats.tx_aborted++;
    }

    pthread_mutex_unlock(&wal->lock);
    return st;
}

bf_status_t bf_wal_sync(bf_wal_t *wal)
{
    if (wal == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wal->lock);
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    int ret = fcntl(wal->fd, F_FULLFSYNC);
#else
    int ret = fdatasync(wal->fd);
#endif
    if (ret == 0) {
        wal->stats.sync_ops++;
        wal->stats.last_flushed_lsn = wal->last_lsn;
    }
    pthread_mutex_unlock(&wal->lock);

    return (ret == 0) ? BF_STATUS_OK : BF_ERR_IO;
}

bf_status_t bf_wal_checkpoint(bf_wal_t *wal,
                              bf_block_device_t *dev,
                              bf_page_cache_t *cache,
                              uint64_t *out_checkpoint_lsn)
{
    if (wal == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    /* 1. Flush page cache dirty frames to underlying block device */
    if (cache != NULL) {
        bf_status_t st = bf_page_cache_sync(cache);
        if (st != BF_STATUS_OK) {
            return st;
        }
    }

    /* 2. Flush block device to disk */
    if (dev != NULL) {
        bf_status_t st = bf_dev_flush(dev);
        if (st != BF_STATUS_OK) {
            return st;
        }
    }

    pthread_mutex_lock(&wal->lock);

    /* 3. Append CHECKPOINT record to WAL */
    uint64_t checkpoint_lsn = 0ULL;
    off_t ckpt_record_offset = (off_t)wal->append_offset;

    bf_status_t st = wal_append_record_locked(wal,
                                              BF_WAL_REC_CHECKPOINT,
                                              0ULL,
                                              0ULL,
                                              0U,
                                              NULL,
                                              0U,
                                              &checkpoint_lsn);
    if (st != BF_STATUS_OK) {
        pthread_mutex_unlock(&wal->lock);
        return st;
    }

    /* 4. Update WAL header checkpoint pointers */
    wal->header.checkpoint_lsn = checkpoint_lsn;
    wal->header.checkpoint_offset = (uint64_t)ckpt_record_offset;

    st = wal_write_header_locked(wal);
    if (st != BF_STATUS_OK) {
        pthread_mutex_unlock(&wal->lock);
        return st;
    }

    wal->stats.checkpoints_taken++;
    if (out_checkpoint_lsn != NULL) {
        *out_checkpoint_lsn = checkpoint_lsn;
    }

    pthread_mutex_unlock(&wal->lock);
    return BF_STATUS_OK;
}

/* ========================================================================== */
/* ARIES Crash Recovery Replay Engine                                         */
/* ========================================================================== */

typedef struct pending_write {
    uint64_t              tx_id;
    uint64_t              lba;
    uint32_t              block_count;
    uint32_t              payload_len;
    uint8_t              *payload;
    struct pending_write *next;
} pending_write_t;

typedef struct active_tx {
    uint64_t          tx_id;
    bool              committed;
    bool              aborted;
    struct active_tx *next;
} active_tx_t;

static active_tx_t *find_or_create_tx(active_tx_t **head, uint64_t tx_id)
{
    for (active_tx_t *curr = *head; curr != NULL; curr = curr->next) {
        if (curr->tx_id == tx_id) {
            return curr;
        }
    }

    active_tx_t *tx = (active_tx_t *)calloc(1, sizeof(active_tx_t));
    if (tx == NULL) {
        return NULL;
    }

    tx->tx_id = tx_id;
    tx->next = *head;
    *head = tx;
    return tx;
}

static void free_recovery_resources(active_tx_t *tx_list, pending_write_t *writes_head)
{
    while (writes_head != NULL) {
        pending_write_t *next_w = writes_head->next;
        free(writes_head->payload);
        free(writes_head);
        writes_head = next_w;
    }

    while (tx_list != NULL) {
        active_tx_t *next_tx = tx_list->next;
        free(tx_list);
        tx_list = next_tx;
    }
}

bf_status_t bf_wal_recover(const char *wal_path,
                           bf_block_device_t *target_dev,
                           bf_wal_recovery_stats_t *out_stats)
{
    if (wal_path == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_wal_recovery_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    int fd = open(wal_path, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) {
            return BF_ERR_NOT_FOUND;
        }
        return BF_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(bf_wal_header_t)) {
        (void)close(fd);
        return BF_ERR_CORRUPT;
    }

    bf_wal_header_t header;
    if (pread(fd, &header, sizeof(header), 0) != (ssize_t)sizeof(header)) {
        (void)close(fd);
        return BF_ERR_IO;
    }

    if (header.magic != BF_WAL_MAGIC || header.header_crc32 != compute_header_crc(&header)) {
        (void)close(fd);
        return BF_ERR_CORRUPT;
    }

    off_t offset = (off_t)header.checkpoint_offset;
    if (offset < (off_t)sizeof(bf_wal_header_t) || offset >= st.st_size) {
        offset = (off_t)sizeof(bf_wal_header_t);
    }

    active_tx_t *tx_list = NULL;
    pending_write_t *writes_head = NULL;
    pending_write_t *writes_tail = NULL;
    bf_status_t status = BF_STATUS_OK;

    /* Phase 1: Analysis pass - scan forward from checkpoint */
    while (offset < st.st_size) {
        bf_wal_record_header_t rec;
        ssize_t r = pread(fd, &rec, sizeof(rec), offset);
        if (r != (ssize_t)sizeof(rec)) {
            /* Truncated header at EOF (torn write) */
            stats.torn_writes_detected++;
            break;
        }

        if (rec.header_crc32 != compute_record_header_crc(&rec)) {
            /* Corrupted header at EOF (torn write) */
            stats.torn_writes_detected++;
            break;
        }

        uint8_t *payload = NULL;
        if (rec.payload_len > 0) {
            int ret = posix_memalign((void **)&payload, 4096, rec.payload_len);
            if (ret != 0 || payload == NULL) {
                free_recovery_resources(tx_list, writes_head);
                (void)close(fd);
                return BF_ERR_NO_MEM;
            }

            ssize_t pr = pread(fd, payload, rec.payload_len, offset + (off_t)sizeof(rec));
            if (pr != (ssize_t)rec.payload_len || bf_crc32(payload, rec.payload_len) != rec.payload_crc32) {
                /* Payload corrupted or truncated (torn write) */
                free(payload);
                stats.torn_writes_detected++;
                break;
            }
        }

        /* Valid record confirmed */
        stats.records_scanned++;
        if (rec.lsn > stats.last_valid_lsn) {
            stats.last_valid_lsn = rec.lsn;
        }

        switch (rec.type) {
        case BF_WAL_REC_TX_BEGIN: {
            active_tx_t *tx = find_or_create_tx(&tx_list, rec.tx_id);
            if (tx == NULL) {
                free(payload);
                free_recovery_resources(tx_list, writes_head);
                (void)close(fd);
                return BF_ERR_NO_MEM;
            }
            break;
        }
        case BF_WAL_REC_DATA_WRITE: {
            (void)find_or_create_tx(&tx_list, rec.tx_id);

            pending_write_t *pw = (pending_write_t *)calloc(1, sizeof(pending_write_t));
            if (pw == NULL) {
                free(payload);
                free_recovery_resources(tx_list, writes_head);
                (void)close(fd);
                return BF_ERR_NO_MEM;
            }
            pw->tx_id = rec.tx_id;
            pw->lba = rec.target_lba;
            pw->block_count = rec.block_count;
            pw->payload_len = rec.payload_len;
            pw->payload = payload;
            payload = NULL; /* Transfer ownership to pw */

            if (writes_tail == NULL) {
                writes_head = pw;
                writes_tail = pw;
            } else {
                writes_tail->next = pw;
                writes_tail = pw;
            }
            break;
        }
        case BF_WAL_REC_TX_COMMIT: {
            active_tx_t *tx = find_or_create_tx(&tx_list, rec.tx_id);
            if (tx != NULL) {
                tx->committed = true;
            }
            break;
        }
        case BF_WAL_REC_TX_ABORT: {
            active_tx_t *tx = find_or_create_tx(&tx_list, rec.tx_id);
            if (tx != NULL) {
                tx->aborted = true;
            }
            break;
        }
        case BF_WAL_REC_CHECKPOINT:
            /* Checkpoint markers do not alter transaction states */
            break;
        default:
            break;
        }

        free(payload);
        offset += (off_t)(sizeof(rec) + rec.payload_len);
    }

    (void)close(fd);

    /* Phase 2: Redo pass - replay writes of committed transactions in chronological log order */
    for (pending_write_t *w = writes_head; w != NULL; w = w->next) {
        active_tx_t *tx = find_or_create_tx(&tx_list, w->tx_id);
        if (tx != NULL && tx->committed && !tx->aborted) {
            if (target_dev != NULL) {
                bf_status_t wst = bf_dev_write_blocks(target_dev, w->lba, w->block_count, w->payload);
                if (wst != BF_STATUS_OK) {
                    status = wst;
                    break;
                }
            }
            stats.blocks_redone += w->block_count;
        }
    }

    if (status == BF_STATUS_OK && target_dev != NULL) {
        status = bf_dev_flush(target_dev); /* redo is only durable once flushed */
    }

    /* Aggregate transaction stats */
    for (active_tx_t *curr = tx_list; curr != NULL; curr = curr->next) {
        if (curr->committed && !curr->aborted) {
            stats.tx_committed++;
        } else {
            stats.tx_aborted_or_incomplete++;
        }
    }

    free_recovery_resources(tx_list, writes_head);

    if (status != BF_STATUS_OK) {
        return status;
    }

    if (out_stats != NULL) {
        *out_stats = stats;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_wal_get_stats(const bf_wal_t *wal, bf_wal_stats_t *out_stats)
{
    if (wal == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock((pthread_mutex_t *)&wal->lock);
    *out_stats = wal->stats;
    pthread_mutex_unlock((pthread_mutex_t *)&wal->lock);

    return BF_STATUS_OK;
}

uint64_t bf_wal_get_last_lsn(const bf_wal_t *wal)
{
    if (wal == NULL) {
        return 0ULL;
    }

    pthread_mutex_lock((pthread_mutex_t *)&wal->lock);
    uint64_t lsn = wal->last_lsn;
    pthread_mutex_unlock((pthread_mutex_t *)&wal->lock);

    return lsn;
}

void bf_wal_close(bf_wal_t *wal)
{
    if (wal == NULL) {
        return;
    }

    pthread_mutex_lock(&wal->lock);
    if (wal->fd >= 0) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
        (void)fcntl(wal->fd, F_FULLFSYNC);
#else
        (void)fdatasync(wal->fd);
#endif
        (void)close(wal->fd);
        wal->fd = -1;
    }
    pthread_mutex_unlock(&wal->lock);

    pthread_mutex_destroy(&wal->lock);
    free(wal);
}
