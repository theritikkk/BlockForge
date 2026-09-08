/**
 * @file consistency.h
 * @brief Storage engine consistency verification tool (bf_fsck) for BlockForge.
 */

#ifndef BLOCKFORGE_CONSISTENCY_H
#define BLOCKFORGE_CONSISTENCY_H

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/wal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_fsck_wal_report {
    bool     header_valid;
    uint64_t records_total;
    uint64_t records_valid;
    uint64_t records_corrupted;
    uint64_t torn_writes_detected;
    uint64_t tx_committed;
    uint64_t tx_aborted;
    uint64_t tx_incomplete;
    uint64_t last_lsn;
    uint64_t checkpoint_lsn;
    bool     is_clean;              /**< True if header is valid, 0 corruptions, 0 torn writes */
    bool     recovery_needed;       /**< True if unapplied committed writes or active transactions exist */
} bf_fsck_wal_report_t;

typedef struct bf_fsck_device_report {
    uint64_t blocks_checked;
    uint64_t blocks_consistent;
    uint64_t uncommitted_leaks;       /**< Count of uncommitted/aborted blocks found written on device */
    uint64_t missing_committed_writes; /**< Count of committed writes missing on device */
    bool     is_consistent;           /**< True if zero uncommitted leaks and zero missing writes */
} bf_fsck_device_report_t;

/**
 * @brief Audits a WAL file for structural integrity, checksums, LSN monotonicity, and transaction closure.
 *
 * @param wal_path Path to WAL file on disk.
 * @param[out] out_report Output structure populated with audit findings.
 * @return BF_STATUS_OK on success, or error code if file cannot be read.
 */
BF_WARN_UNUSED
bf_status_t bf_fsck_wal(const char *wal_path, bf_fsck_wal_report_t *out_report);

/**
 * @brief Validates persistent block device contents against committed transactions in a WAL.
 *
 * Checks:
 * 1. Every committed data write in the WAL is present with exact matching byte contents on dev.
 * 2. No uncommitted or aborted transaction write was written to dev (checks for write leakage).
 *
 * @param dev Block device to audit.
 * @param wal_path Path to associated WAL file.
 * @param[out] out_report Output structure populated with audit findings.
 * @return BF_STATUS_OK on success, or error code.
 */
BF_WARN_UNUSED
bf_status_t bf_fsck_device(bf_block_device_t *dev,
                           const char *wal_path,
                           bf_fsck_device_report_t *out_report);

/**
 * @brief Prints human-readable consistency audit report to stdout.
 */
void bf_fsck_print_report(const bf_fsck_wal_report_t *wal_rep,
                          const bf_fsck_device_report_t *dev_rep);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_CONSISTENCY_H */
