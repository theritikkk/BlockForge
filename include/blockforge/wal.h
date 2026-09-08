/**
 * @file wal.h
 * @brief Write-Ahead Logging (WAL) and crash-consistent journaling engine.
 */

#ifndef BLOCKFORGE_WAL_H
#define BLOCKFORGE_WAL_H

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/page_cache.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* WAL Constants & Record Geometry                                            */
/* ========================================================================== */

#define BF_WAL_MAGIC        0x57414C30424C4B46ULL /* "WAL0BLKF" in ASCII */
#define BF_WAL_VERSION      1U
#define BF_WAL_HEADER_SIZE  4096U

#define BF_WAL_F_CREATE     0x01U
#define BF_WAL_F_TRUNC      0x02U
#define BF_WAL_F_SYNC       0x04U

typedef enum bf_wal_record_type {
    BF_WAL_REC_TX_BEGIN   = 1, /**< Transaction begin marker */
    BF_WAL_REC_DATA_WRITE = 2, /**< Data block payload record */
    BF_WAL_REC_TX_COMMIT  = 3, /**< Transaction commit marker */
    BF_WAL_REC_TX_ABORT   = 4, /**< Transaction abort marker */
    BF_WAL_REC_CHECKPOINT = 5  /**< Durable checkpoint marker */
} bf_wal_record_type_t;

/**
 * @brief 4096-byte page-aligned WAL file header stored at offset 0.
 */
typedef struct bf_wal_header {
    uint64_t magic;              /**< BF_WAL_MAGIC */
    uint32_t version;            /**< BF_WAL_VERSION */
    uint32_t block_size;         /**< Block alignment (4096) */
    uint64_t created_at_ns;      /**< Monotonic creation timestamp */
    uint64_t checkpoint_lsn;     /**< LSN of the latest durable checkpoint */
    uint64_t checkpoint_offset;  /**< File byte offset of the latest checkpoint */
    uint32_t header_crc32;       /**< CRC32 of header fields (with header_crc32 = 0) */
    uint8_t  padding[4052];      /**< Padded to exactly 4096 bytes */
} BF_PACKED bf_wal_header_t;

/**
 * @brief Fixed-size header preceding each log record on disk.
 */
typedef struct bf_wal_record_header {
    uint64_t lsn;                /**< Monotonically increasing Log Sequence Number */
    uint64_t prev_lsn;           /**< LSN of previous record in this tx (or 0) */
    uint64_t tx_id;              /**< Transaction ID */
    uint32_t type;               /**< bf_wal_record_type_t */
    uint64_t target_lba;         /**< Target LBA for DATA_WRITE */
    uint32_t block_count;        /**< Block count (0 for markers) */
    uint32_t payload_len;        /**< Length in bytes of following payload */
    uint32_t payload_crc32;      /**< CRC32 of payload (0 if no payload) */
    uint32_t header_crc32;       /**< CRC32 of this record header (with header_crc32 = 0) */
} BF_PACKED bf_wal_record_header_t;

/**
 * @brief Real-time runtime telemetry for WAL writer.
 */
typedef struct bf_wal_stats {
    uint64_t total_records_written;
    uint64_t total_bytes_written;
    uint64_t tx_begun;
    uint64_t tx_committed;
    uint64_t tx_aborted;
    uint64_t checkpoints_taken;
    uint64_t sync_ops;
    uint64_t last_flushed_lsn;
} bf_wal_stats_t;

/**
 * @brief Results reported by the ARIES crash recovery scanner.
 */
typedef struct bf_wal_recovery_stats {
    uint64_t records_scanned;
    uint64_t tx_committed;
    uint64_t tx_aborted_or_incomplete;
    uint64_t blocks_redone;
    uint64_t torn_writes_detected;
    uint64_t last_valid_lsn;
} bf_wal_recovery_stats_t;

/* Opaque WAL engine handle */
typedef struct bf_wal bf_wal_t;

/* ========================================================================== */
/* WAL Engine Public API                                                      */
/* ========================================================================== */

/**
 * @brief Opens or creates an append-only Write-Ahead Log file.
 *
 * @param wal_path Path to the WAL file on disk.
 * @param flags Creation/truncation flags (BF_WAL_F_CREATE, BF_WAL_F_TRUNC, BF_WAL_F_SYNC).
 * @param[out] out_wal Pointer to receive created WAL handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_open(const char *wal_path, uint32_t flags, bf_wal_t **out_wal);

/**
 * @brief Begins a new transaction in the WAL.
 *
 * Appends a BF_WAL_REC_TX_BEGIN record to the log.
 *
 * @param wal Pointer to WAL engine.
 * @param[out] out_tx_id Output pointer receiving newly assigned transaction ID.
 * @param[out] out_lsn Optional output pointer receiving assigned LSN (can be NULL).
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_begin_tx(bf_wal_t *wal, uint64_t *out_tx_id, uint64_t *out_lsn);

/**
 * @brief Logs a block write operation within an active transaction.
 *
 * Appends a BF_WAL_REC_DATA_WRITE record with block payload and CRC32.
 *
 * @param wal Pointer to WAL engine.
 * @param tx_id Transaction ID returned by bf_wal_begin_tx.
 * @param lba Target Logical Block Address on storage.
 * @param block_count Number of 4096-byte blocks in buffer.
 * @param buf Aligned data buffer containing block payload.
 * @param[out] out_lsn Optional output pointer receiving assigned LSN.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_log_write(bf_wal_t *wal,
                             uint64_t tx_id,
                             uint64_t lba,
                             uint32_t block_count,
                             const void *buf,
                             uint64_t *out_lsn);

/**
 * @brief Commits an active transaction in the WAL.
 *
 * Appends a BF_WAL_REC_TX_COMMIT record. If sync_to_disk is true,
 * immediately calls fdatasync to ensure durable persistence on storage.
 *
 * @param wal Pointer to WAL engine.
 * @param tx_id Transaction ID to commit.
 * @param sync_to_disk If true, issues fdatasync() to guarantee durability.
 * @param[out] out_lsn Optional output pointer receiving commit LSN.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_commit_tx(bf_wal_t *wal, uint64_t tx_id, bool sync_to_disk, uint64_t *out_lsn);

/**
 * @brief Aborts an active transaction in the WAL.
 *
 * Appends a BF_WAL_REC_TX_ABORT record.
 *
 * @param wal Pointer to WAL engine.
 * @param tx_id Transaction ID to abort.
 * @param[out] out_lsn Optional output pointer receiving abort LSN.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_abort_tx(bf_wal_t *wal, uint64_t tx_id, uint64_t *out_lsn);

/**
 * @brief Flushes pending WAL writes to durable storage (fdatasync).
 */
bf_status_t bf_wal_sync(bf_wal_t *wal);

/**
 * @brief Performs a consistent checkpoint.
 *
 * 1. Syncs all dirty page cache frames to the block device.
 * 2. Flushes the block device to disk.
 * 3. Appends a BF_WAL_REC_CHECKPOINT record to the WAL.
 * 4. Rewrites the WAL header checkpoint pointer and syncs it.
 *
 * @param wal Pointer to WAL engine.
 * @param dev Pointer to block device (can be NULL if cache passed or sync not needed).
 * @param cache Optional pointer to page cache (can be NULL).
 * @param[out] out_checkpoint_lsn Optional output pointer receiving checkpoint LSN.
 * @return BF_STATUS_OK on success, or error code.
 */
bf_status_t bf_wal_checkpoint(bf_wal_t *wal,
                              bf_block_device_t *dev,
                              bf_page_cache_t *cache,
                              uint64_t *out_checkpoint_lsn);

/**
 * @brief Executes ARIES crash recovery replay on a WAL file.
 *
 * Scans the WAL starting from the latest durable checkpoint:
 * - Redoes all writes belonging to committed transactions into target_dev.
 * - Discards all writes belonging to aborted or incomplete transactions (Undo).
 * - Detects and safely halts on torn writes without data corruption.
 *
 * @param wal_path Path to the WAL file to recover.
 * @param target_dev Block device to receive recovered updates (can be NULL to verify only).
 * @param[out] out_stats Optional output pointer receiving recovery statistics.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_recover(const char *wal_path,
                           bf_block_device_t *target_dev,
                           bf_wal_recovery_stats_t *out_stats);

/**
 * @brief Retrieves real-time runtime statistics from the WAL writer.
 */
bf_status_t bf_wal_get_stats(const bf_wal_t *wal, bf_wal_stats_t *out_stats);

/**
 * @brief Returns the last assigned Log Sequence Number.
 */
uint64_t bf_wal_get_last_lsn(const bf_wal_t *wal);

/**
 * @brief Closes the WAL file and frees internal resources.
 */
void bf_wal_close(bf_wal_t *wal);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_WAL_H */
