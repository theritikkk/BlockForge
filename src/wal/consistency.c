/**
 * @file consistency.c
 * @brief Implementation of BlockForge consistency checker (bf_fsck).
 */

#include "blockforge/consistency.h"
#include "blockforge/crc32.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

typedef struct fsck_tx {
    uint64_t         tx_id;
    bool             committed;
    bool             aborted;
    uint32_t         write_count;
    struct fsck_tx  *next;
} fsck_tx_t;

static fsck_tx_t *find_or_create_tx(fsck_tx_t **head, uint64_t tx_id)
{
    for (fsck_tx_t *curr = *head; curr != NULL; curr = curr->next) {
        if (curr->tx_id == tx_id) {
            return curr;
        }
    }

    fsck_tx_t *tx = (fsck_tx_t *)calloc(1, sizeof(fsck_tx_t));
    if (tx == NULL) {
        return NULL;
    }
    tx->tx_id = tx_id;
    tx->next = *head;
    *head = tx;
    return tx;
}

static void free_tx_list(fsck_tx_t *head)
{
    while (head != NULL) {
        fsck_tx_t *next = head->next;
        free(head);
        head = next;
    }
}

bf_status_t bf_fsck_wal(const char *wal_path, bf_fsck_wal_report_t *out_report)
{
    if (wal_path == NULL || out_report == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    memset(out_report, 0, sizeof(*out_report));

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
        out_report->header_valid = false;
        out_report->is_clean = false;
        return BF_STATUS_OK;
    }

    bf_wal_header_t header;
    if (pread(fd, &header, sizeof(header), 0) != (ssize_t)sizeof(header)) {
        (void)close(fd);
        return BF_ERR_IO;
    }

    if (header.magic == BF_WAL_MAGIC && header.header_crc32 == compute_header_crc(&header)) {
        out_report->header_valid = true;
        out_report->checkpoint_lsn = header.checkpoint_lsn;
    } else {
        out_report->header_valid = false;
        out_report->is_clean = false;
        (void)close(fd);
        return BF_STATUS_OK;
    }

    off_t offset = sizeof(bf_wal_header_t);
    uint64_t prev_lsn = 0ULL;
    fsck_tx_t *tx_list = NULL;

    while (offset < st.st_size) {
        out_report->records_total++;

        bf_wal_record_header_t rec;
        ssize_t r = pread(fd, &rec, sizeof(rec), offset);
        if (r != (ssize_t)sizeof(rec)) {
            /* Partial record header at EOF */
            out_report->torn_writes_detected++;
            break;
        }

        if (rec.header_crc32 != compute_record_header_crc(&rec)) {
            /* Check if at EOF */
            if (offset + (off_t)sizeof(rec) >= st.st_size) {
                out_report->torn_writes_detected++;
            } else {
                out_report->records_corrupted++;
            }
            break;
        }

        if (rec.lsn <= prev_lsn && prev_lsn > 0ULL) {
            out_report->records_corrupted++;
        }
        prev_lsn = rec.lsn;

        if (rec.payload_len > 0) {
            void *payload = malloc(rec.payload_len);
            if (payload == NULL) {
                free_tx_list(tx_list);
                (void)close(fd);
                return BF_ERR_NO_MEM;
            }

            ssize_t pr = pread(fd, payload, rec.payload_len, offset + (off_t)sizeof(rec));
            if (pr != (ssize_t)rec.payload_len || bf_crc32(payload, rec.payload_len) != rec.payload_crc32) {
                free(payload);
                if (offset + (off_t)sizeof(rec) + (off_t)rec.payload_len >= st.st_size) {
                    out_report->torn_writes_detected++;
                } else {
                    out_report->records_corrupted++;
                }
                break;
            }
            free(payload);
        }

        out_report->records_valid++;
        out_report->last_lsn = rec.lsn;

        fsck_tx_t *tx = find_or_create_tx(&tx_list, rec.tx_id);
        if (tx != NULL) {
            switch (rec.type) {
            case BF_WAL_REC_TX_BEGIN:
                break;
            case BF_WAL_REC_DATA_WRITE:
                tx->write_count += rec.block_count;
                break;
            case BF_WAL_REC_TX_COMMIT:
                tx->committed = true;
                break;
            case BF_WAL_REC_TX_ABORT:
                tx->aborted = true;
                break;
            default:
                break;
            }
        }

        offset += (off_t)(sizeof(rec) + rec.payload_len);
    }

    (void)close(fd);

    /* Aggregate transaction status counts */
    for (fsck_tx_t *curr = tx_list; curr != NULL; curr = curr->next) {
        if (curr->committed && !curr->aborted) {
            out_report->tx_committed++;
        } else if (curr->aborted) {
            out_report->tx_aborted++;
        } else {
            out_report->tx_incomplete++;
        }
    }

    free_tx_list(tx_list);

    out_report->is_clean = (out_report->header_valid &&
                            out_report->records_corrupted == 0ULL &&
                            out_report->torn_writes_detected == 0ULL);

    out_report->recovery_needed = (!out_report->is_clean ||
                                   out_report->tx_incomplete > 0ULL ||
                                   out_report->records_valid > 0ULL);

    return BF_STATUS_OK;
}

typedef struct block_entry {
    uint64_t             tx_id;
    uint64_t             lba;
    uint32_t             block_count;
    uint32_t             payload_len;
    uint8_t             *payload;
    struct block_entry  *next;
} block_entry_t;

bf_status_t bf_fsck_device(bf_block_device_t *dev,
                           const char *wal_path,
                           bf_fsck_device_report_t *out_report)
{
    if (dev == NULL || wal_path == NULL || out_report == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    memset(out_report, 0, sizeof(*out_report));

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

    fsck_tx_t *tx_list = NULL;
    block_entry_t *blocks_head = NULL;
    block_entry_t *blocks_tail = NULL;

    off_t offset = (off_t)header.checkpoint_offset;
    if (offset < (off_t)sizeof(bf_wal_header_t) || offset >= st.st_size) {
        offset = (off_t)sizeof(bf_wal_header_t);
    }

    while (offset < st.st_size) {
        bf_wal_record_header_t rec;
        ssize_t r = pread(fd, &rec, sizeof(rec), offset);
        if (r != (ssize_t)sizeof(rec) || rec.header_crc32 != compute_record_header_crc(&rec)) {
            break;
        }

        uint8_t *payload = NULL;
        if (rec.payload_len > 0) {
            payload = (uint8_t *)malloc(rec.payload_len);
            if (payload == NULL) {
                (void)close(fd);
                return BF_ERR_NO_MEM;
            }

            ssize_t pr = pread(fd, payload, rec.payload_len, offset + (off_t)sizeof(rec));
            if (pr != (ssize_t)rec.payload_len || bf_crc32(payload, rec.payload_len) != rec.payload_crc32) {
                free(payload);
                break;
            }
        }

        fsck_tx_t *tx = find_or_create_tx(&tx_list, rec.tx_id);
        if (rec.type == BF_WAL_REC_TX_COMMIT) {
            if (tx != NULL) {
                tx->committed = true;
            }
        } else if (rec.type == BF_WAL_REC_TX_ABORT) {
            if (tx != NULL) {
                tx->aborted = true;
            }
        } else if (rec.type == BF_WAL_REC_DATA_WRITE && payload != NULL) {
            block_entry_t *entry = (block_entry_t *)calloc(1, sizeof(block_entry_t));
            if (entry != NULL) {
                entry->tx_id = rec.tx_id;
                entry->lba = rec.target_lba;
                entry->block_count = rec.block_count;
                entry->payload_len = rec.payload_len;
                entry->payload = payload;
                payload = NULL; /* Transfer ownership */

                if (blocks_tail == NULL) {
                    blocks_head = entry;
                    blocks_tail = entry;
                } else {
                    blocks_tail->next = entry;
                    blocks_tail = entry;
                }
            }
        }

        free(payload);
        offset += (off_t)(sizeof(rec) + rec.payload_len);
    }

    (void)close(fd);

    void *disk_buf = NULL;
    if (posix_memalign(&disk_buf, dev->block_size, dev->block_size) != 0) {
        free_tx_list(tx_list);
        while (blocks_head != NULL) {
            block_entry_t *nb = blocks_head->next;
            free(blocks_head->payload);
            free(blocks_head);
            blocks_head = nb;
        }
        return BF_ERR_NO_MEM;
    }

    /* Check each block write against disk */
    for (block_entry_t *be = blocks_head; be != NULL; be = be->next) {
        /* Determine if this specific write's transaction was committed */
        bool committed = false;
        for (fsck_tx_t *tx = tx_list; tx != NULL; tx = tx->next) {
            if (tx->tx_id == be->tx_id) {
                if (tx->committed && !tx->aborted) {
                    committed = true;
                }
                break;
            }
        }

        out_report->blocks_checked++;

        /* Read actual block from device */
        bf_status_t rd_st = bf_dev_read_blocks(dev, be->lba, 1U, disk_buf);
        if (rd_st != BF_STATUS_OK) {
            continue;
        }

        if (committed) {
            if (memcmp(disk_buf, be->payload, dev->block_size) == 0) {
                out_report->blocks_consistent++;
            } else {
                out_report->missing_committed_writes++;
            }
        } else {
            /* Uncommitted transaction: disk MUST NOT match uncommitted payload! */
            if (memcmp(disk_buf, be->payload, dev->block_size) == 0) {
                out_report->uncommitted_leaks++;
            } else {
                out_report->blocks_consistent++;
            }
        }
    }

    free(disk_buf);
    free_tx_list(tx_list);

    while (blocks_head != NULL) {
        block_entry_t *nb = blocks_head->next;
        free(blocks_head->payload);
        free(blocks_head);
        blocks_head = nb;
    }

    out_report->is_consistent = (out_report->missing_committed_writes == 0ULL &&
                                 out_report->uncommitted_leaks == 0ULL);

    return BF_STATUS_OK;
}

void bf_fsck_print_report(const bf_fsck_wal_report_t *wal_rep,
                          const bf_fsck_device_report_t *dev_rep)
{
    printf("\n");
    printf("================================================================================\n");
    printf("                  BLOCKFORGE CONSISTENCY AUDIT REPORT (fsck)\n");
    printf("================================================================================\n");

    if (wal_rep != NULL) {
        printf(" WAL Journal Audit:\n");
        printf("   Header Status:         %s\n", wal_rep->header_valid ? "VALID" : "CORRUPT");
        printf("   Clean State:           %s\n", wal_rep->is_clean ? "CLEAN" : "DIRTY / ANOMALIES PRESENT");
        printf("   Recovery Needed:       %s\n", wal_rep->recovery_needed ? "YES" : "NO");
        printf("   Total Records:         %llu\n", (unsigned long long)wal_rep->records_total);
        printf("   Valid Records:         %llu\n", (unsigned long long)wal_rep->records_valid);
        printf("   Corrupted Records:     %llu\n", (unsigned long long)wal_rep->records_corrupted);
        printf("   Torn Writes Detected:  %llu\n", (unsigned long long)wal_rep->torn_writes_detected);
        printf("   Committed Tx:          %llu\n", (unsigned long long)wal_rep->tx_committed);
        printf("   Aborted Tx:            %llu\n", (unsigned long long)wal_rep->tx_aborted);
        printf("   Incomplete / Open Tx:  %llu\n", (unsigned long long)wal_rep->tx_incomplete);
        printf("   Latest LSN:            %llu\n", (unsigned long long)wal_rep->last_lsn);
        printf("   Checkpoint LSN:        %llu\n", (unsigned long long)wal_rep->checkpoint_lsn);
        printf("--------------------------------------------------------------------------------\n");
    }

    if (dev_rep != NULL) {
        printf(" Block Device Invariant Audit:\n");
        printf("   Device Consistency:    %s\n", dev_rep->is_consistent ? "CONSISTENT" : "INCONSISTENT / RECOVERY REQUIRED");
        printf("   Blocks Checked:        %llu\n", (unsigned long long)dev_rep->blocks_checked);
        printf("   Blocks Consistent:     %llu\n", (unsigned long long)dev_rep->blocks_consistent);
        printf("   Missing Committed:     %llu\n", (unsigned long long)dev_rep->missing_committed_writes);
        printf("   Uncommitted Leaks:     %llu\n", (unsigned long long)dev_rep->uncommitted_leaks);
        printf("================================================================================\n\n");
    }
}
