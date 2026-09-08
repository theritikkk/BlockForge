/**
 * @file heal.c
 * @brief Implementation of WAL-driven self-healing engine.
 */

#include "blockforge/heal.h"
#include "blockforge/crc32.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct bf_wal_healer {
    char            wal_path[256];
    pthread_mutex_t lock;
};

static uint32_t compute_record_header_crc(const bf_wal_record_header_t *rec)
{
    bf_wal_record_header_t temp = *rec;
    temp.header_crc32 = 0U;
    return bf_crc32(&temp, offsetof(bf_wal_record_header_t, header_crc32));
}

bf_status_t bf_wal_healer_create(const char *wal_path, bf_wal_healer_t **out_healer)
{
    if (wal_path == NULL || out_healer == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_healer = NULL;

    bf_wal_healer_t *healer = (bf_wal_healer_t *)calloc(1, sizeof(bf_wal_healer_t));
    if (healer == NULL) {
        return BF_ERR_NO_MEM;
    }

    strncpy(healer->wal_path, wal_path, sizeof(healer->wal_path) - 1U);
    pthread_mutex_init(&healer->lock, NULL);

    *out_healer = healer;
    return BF_STATUS_OK;
}

typedef struct tx_status {
    uint64_t          tx_id;
    bool              committed;
    bool              aborted;
    struct tx_status *next;
} tx_status_t;

typedef struct candidate_write {
    uint64_t                tx_id;
    uint64_t                lsn;
    off_t                   payload_file_offset;
    uint32_t                payload_len;
    uint32_t                payload_crc32;
    struct candidate_write *next;
} candidate_write_t;

bf_status_t bf_wal_heal_lookup(uint64_t lba, void *out_buf, void *user_ctx)
{
    if (out_buf == NULL || user_ctx == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_wal_healer_t *healer = (bf_wal_healer_t *)user_ctx;
    pthread_mutex_lock(&healer->lock);

    int fd = open(healer->wal_path, O_RDONLY);
    if (fd < 0) {
        pthread_mutex_unlock(&healer->lock);
        return BF_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(bf_wal_header_t)) {
        (void)close(fd);
        pthread_mutex_unlock(&healer->lock);
        return BF_ERR_CORRUPT;
    }

    bf_wal_header_t header;
    if (pread(fd, &header, sizeof(header), 0) != (ssize_t)sizeof(header) || header.magic != BF_WAL_MAGIC) {
        (void)close(fd);
        pthread_mutex_unlock(&healer->lock);
        return BF_ERR_CORRUPT;
    }

    off_t offset = (off_t)header.checkpoint_offset;
    if (offset < (off_t)sizeof(bf_wal_header_t) || offset >= st.st_size) {
        offset = (off_t)sizeof(bf_wal_header_t);
    }

    tx_status_t *tx_list = NULL;
    candidate_write_t *candidates = NULL;

    while (offset < st.st_size) {
        bf_wal_record_header_t rec;
        ssize_t r = pread(fd, &rec, sizeof(rec), offset);
        if (r != (ssize_t)sizeof(rec) || rec.header_crc32 != compute_record_header_crc(&rec)) {
            break;
        }

        /* Update transaction status */
        tx_status_t *curr_tx = NULL;
        for (tx_status_t *curr = tx_list; curr != NULL; curr = curr->next) {
            if (curr->tx_id == rec.tx_id) {
                curr_tx = curr;
                break;
            }
        }
        if (curr_tx == NULL) {
            curr_tx = (tx_status_t *)calloc(1, sizeof(tx_status_t));
            if (curr_tx != NULL) {
                curr_tx->tx_id = rec.tx_id;
                curr_tx->next = tx_list;
                tx_list = curr_tx;
            }
        }

        if (rec.type == BF_WAL_REC_TX_COMMIT && curr_tx != NULL) {
            curr_tx->committed = true;
        } else if (rec.type == BF_WAL_REC_TX_ABORT && curr_tx != NULL) {
            curr_tx->aborted = true;
        } else if (rec.type == BF_WAL_REC_DATA_WRITE) {
            /* Check if this write encompasses target lba */
            if (lba >= rec.target_lba && lba < rec.target_lba + (uint64_t)rec.block_count) {
                candidate_write_t *cw = (candidate_write_t *)calloc(1, sizeof(candidate_write_t));
                if (cw != NULL) {
                    cw->tx_id = rec.tx_id;
                    cw->lsn = rec.lsn;
                    off_t block_index = (off_t)(lba - rec.target_lba);
                    cw->payload_file_offset = offset + (off_t)sizeof(rec) + block_index * 4096;
                    cw->payload_len = 4096U;
                    cw->next = candidates;
                    candidates = cw;
                }
            }
        }

        offset += (off_t)(sizeof(rec) + rec.payload_len);
    }

    /* Find candidate with highest LSN belonging to a committed transaction */
    candidate_write_t *best = NULL;
    for (candidate_write_t *cw = candidates; cw != NULL; cw = cw->next) {
        bool is_committed = false;
        for (tx_status_t *t = tx_list; t != NULL; t = t->next) {
            if (t->tx_id == cw->tx_id && t->committed && !t->aborted) {
                is_committed = true;
                break;
            }
        }

        if (is_committed) {
            if (best == NULL || cw->lsn > best->lsn) {
                best = cw;
            }
        }
    }

    bf_status_t status = BF_ERR_NOT_FOUND;
    if (best != NULL) {
        ssize_t pr = pread(fd, out_buf, 4096, best->payload_file_offset);
        if (pr == 4096) {
            status = BF_STATUS_OK;
        } else {
            status = BF_ERR_IO;
        }
    }

    (void)close(fd);

    /* Free candidate and transaction lists */
    while (candidates != NULL) {
        candidate_write_t *next_c = candidates->next;
        free(candidates);
        candidates = next_c;
    }
    while (tx_list != NULL) {
        tx_status_t *next_t = tx_list->next;
        free(tx_list);
        tx_list = next_t;
    }

    pthread_mutex_unlock(&healer->lock);
    return status;
}

void bf_wal_healer_destroy(bf_wal_healer_t *healer)
{
    if (healer == NULL) {
        return;
    }

    pthread_mutex_destroy(&healer->lock);
    free(healer);
}
