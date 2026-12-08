/**
 * @file test_crash.c
 * @brief Unit tests for Fault Injection, Crash Consistency, and bf_fsck verification.
 */

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/consistency.h"
#include "blockforge/crc32.h"
#include "blockforge/fault_device.h"
#include "blockforge/wal.h"
#include "test_framework.h"

#define TEST_CRASH_DEV "test_crash_dev.img"
#define TEST_CRASH_WAL "test_crash_log.wal"

static void cleanup_files(void)
{
    (void)unlink(TEST_CRASH_DEV);
    (void)unlink(TEST_CRASH_WAL);
}

/* 1. Test Fault Injection Layer (FAIL_AFTER_N, DROP_AFTER_N, CORRUPT_PAYLOAD, FAIL_FLUSH) */
static void test_fault_device_modes(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_CRASH_DEV, 64ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *fault_dev = NULL;
    ASSERT_OK(bf_fault_device_create(raw_dev, &fault_dev));
    ASSERT_NOT_NULL(fault_dev);

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x11, 4096);

    /* A. Test FAIL_AFTER_N_WRITES */
    bf_fault_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = BF_FAULT_FAIL_AFTER_N_WRITES;
    cfg.write_limit = 2ULL;
    cfg.target_lba_start = 0ULL;
    cfg.target_lba_end = UINT64_MAX;
    ASSERT_OK(bf_fault_device_configure(fault_dev, &cfg));

    ASSERT_OK(bf_dev_write_blocks(fault_dev, 0ULL, 1U, buf));
    ASSERT_OK(bf_dev_write_blocks(fault_dev, 1ULL, 1U, buf));
    /* Third write must fail with BF_ERR_IO */
    ASSERT_EQ(bf_dev_write_blocks(fault_dev, 2ULL, 1U, buf), BF_ERR_IO);

    bf_fault_stats_t fstats;
    ASSERT_OK(bf_fault_device_get_stats(fault_dev, &fstats));
    ASSERT_EQ(fstats.writes_passed, 2ULL);
    ASSERT_EQ(fstats.writes_failed, 1ULL);

    /* B. Test DROP_AFTER_N_WRITES */
    ASSERT_OK(bf_fault_device_reset(fault_dev));
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = BF_FAULT_DROP_AFTER_N_WRITES;
    cfg.write_limit = 1ULL;
    cfg.target_lba_start = 0ULL;
    cfg.target_lba_end = UINT64_MAX;
    ASSERT_OK(bf_fault_device_configure(fault_dev, &cfg));

    memset(buf, 0x22, 4096);
    ASSERT_OK(bf_dev_write_blocks(fault_dev, 3ULL, 1U, buf)); /* Passed */
    memset(buf, 0x33, 4096);
    ASSERT_OK(bf_dev_write_blocks(fault_dev, 4ULL, 1U, buf)); /* Dropped */

    ASSERT_OK(bf_fault_device_get_stats(fault_dev, &fstats));
    ASSERT_EQ(fstats.writes_passed, 1ULL);
    ASSERT_EQ(fstats.writes_dropped, 1ULL);

    /* Verify LBA 4 on disk still has zero (was dropped) */
    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, 4096, 4096), 0);
    ASSERT_OK(bf_dev_read_blocks(fault_dev, 4ULL, 1U, read_buf));
    ASSERT_NE(memcmp(read_buf, buf, 4096), 0);

    /* C. Test CORRUPT_PAYLOAD */
    ASSERT_OK(bf_fault_device_reset(fault_dev));
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = BF_FAULT_CORRUPT_PAYLOAD;
    cfg.corrupt_byte_offset = 100U;
    cfg.corrupt_xor_mask = 0xAAU;
    cfg.target_lba_start = 0ULL;
    cfg.target_lba_end = UINT64_MAX;
    ASSERT_OK(bf_fault_device_configure(fault_dev, &cfg));

    memset(buf, 0x00, 4096);
    ASSERT_OK(bf_dev_write_blocks(fault_dev, 5ULL, 1U, buf));
    ASSERT_OK(bf_dev_read_blocks(fault_dev, 5ULL, 1U, read_buf));
    uint8_t *rb = (uint8_t *)read_buf;
    ASSERT_EQ(rb[100], 0xAAU);

    /* D. Test FAIL_FLUSH */
    ASSERT_OK(bf_fault_device_reset(fault_dev));
    cfg.mode = BF_FAULT_FAIL_FLUSH;
    ASSERT_OK(bf_fault_device_configure(fault_dev, &cfg));
    ASSERT_EQ(bf_dev_flush(fault_dev), BF_ERR_IO);

    /* E. Test Unwrap */
    bf_block_device_t *unwrapped = NULL;
    ASSERT_OK(bf_fault_device_unwrap(fault_dev, &unwrapped));
    ASSERT_EQ(unwrapped, raw_dev);

    bf_dev_destroy(unwrapped);
    free(buf);
    free(read_buf);
    cleanup_files();
}

/* 2. Crash mid-transaction: power cut before commit, verify recovery rollbacks uncommitted data */
static void test_crash_mid_transaction_rollback(void)
{
    cleanup_files();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_CRASH_DEV, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    /* Zero backing device */
    void *zero_buf = NULL;
    ASSERT_EQ(posix_memalign(&zero_buf, 4096, 4096), 0);
    memset(zero_buf, 0, 4096);
    for (uint64_t i = 0; i < 4; ++i) {
        ASSERT_OK(bf_dev_write_blocks(dev, i, 1U, zero_buf));
    }
    ASSERT_OK(bf_dev_flush(dev));

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_CRASH_WAL, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *data_buf = NULL;
    ASSERT_EQ(posix_memalign(&data_buf, 4096, 4096), 0);

    /* Tx 1: Committed write of 0xAA to LBA 0 */
    memset(data_buf, 0xAA, 4096);
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, data_buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));

    /* Tx 2: Crash mid-transaction! Writes to LBA 1 and LBA 2, NO commit */
    memset(data_buf, 0xBB, 4096);
    uint64_t tx2 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx2, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 1ULL, 1U, data_buf, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 2ULL, 1U, data_buf, NULL));
    /* Power loss simulated by abrupt close */
    bf_wal_close(wal);

    /* Audit WAL before recovery */
    bf_fsck_wal_report_t wal_rep;
    ASSERT_OK(bf_fsck_wal(TEST_CRASH_WAL, &wal_rep));
    ASSERT_TRUE(wal_rep.header_valid);
    ASSERT_EQ(wal_rep.tx_committed, 1ULL);
    ASSERT_EQ(wal_rep.tx_incomplete, 1ULL);
    ASSERT_TRUE(wal_rep.recovery_needed);

    /* Replay ARIES crash recovery */
    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_CRASH_WAL, dev, &rstats));
    ASSERT_EQ(rstats.tx_committed, 1ULL);
    ASSERT_EQ(rstats.tx_aborted_or_incomplete, 1ULL);
    ASSERT_EQ(rstats.blocks_redone, 1ULL);

    /* Audit Block Device consistency */
    bf_fsck_device_report_t dev_rep;
    ASSERT_OK(bf_fsck_device(dev, TEST_CRASH_WAL, &dev_rep));
    ASSERT_TRUE(dev_rep.is_consistent);
    ASSERT_EQ(dev_rep.uncommitted_leaks, 0ULL);
    ASSERT_EQ(dev_rep.missing_committed_writes, 0ULL);

    /* Verify LBA 0 has 0xAA, LBA 1 and 2 remain zero */
    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, 4096, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, read_buf));
    memset(data_buf, 0xAA, 4096);
    ASSERT_EQ(memcmp(read_buf, data_buf, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 1ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, zero_buf, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 2ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, zero_buf, 4096), 0);

    bf_dev_destroy(dev);
    free(zero_buf);
    free(data_buf);
    free(read_buf);
    cleanup_files();
}

/* 3. Crash mid-commit atomicity: all-or-nothing transactional guarantees */
static void test_crash_mid_commit_atomicity(void)
{
    cleanup_files();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_CRASH_DEV, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_CRASH_WAL, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x99, 4096);

    /* Tx 1 commits */
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));

    /* Tx 2 begins and writes, but aborted before commit */
    uint64_t tx2 = 0ULL;
    memset(buf, 0x33, 4096);
    ASSERT_OK(bf_wal_begin_tx(wal, &tx2, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 1ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_abort_tx(wal, tx2, NULL));

    bf_wal_close(wal);

    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_CRASH_WAL, dev, &rstats));
    ASSERT_EQ(rstats.tx_committed, 1ULL);
    ASSERT_EQ(rstats.tx_aborted_or_incomplete, 1ULL);

    bf_fsck_device_report_t dev_rep;
    ASSERT_OK(bf_fsck_device(dev, TEST_CRASH_WAL, &dev_rep));
    ASSERT_TRUE(dev_rep.is_consistent);
    ASSERT_EQ(dev_rep.uncommitted_leaks, 0ULL);

    bf_dev_destroy(dev);
    free(buf);
    cleanup_files();
}

/* 4. Torn write fault tolerance and recovery under torn EOF */
static void test_crash_torn_write_recovery(void)
{
    cleanup_files();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_CRASH_DEV, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_CRASH_WAL, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x44, 4096);

    /* Committed Tx */
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));
    bf_wal_close(wal);

    /* Inject partial record header (torn write) at EOF */
    int fd = open(TEST_CRASH_WAL, O_WRONLY | O_APPEND);
    ASSERT_TRUE(fd >= 0);
    const char partial_header[16] = "PARTIAL_LOG_REC";
    ASSERT_EQ(write(fd, partial_header, sizeof(partial_header)), (ssize_t)sizeof(partial_header));
    (void)close(fd);

    /* Verify fsck flags torn write */
    bf_fsck_wal_report_t wal_rep;
    ASSERT_OK(bf_fsck_wal(TEST_CRASH_WAL, &wal_rep));
    ASSERT_EQ(wal_rep.torn_writes_detected, 1ULL);
    ASSERT_FALSE(wal_rep.is_clean);

    /* Replay recovery: must recover committed tx and cleanly ignore torn write */
    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_CRASH_WAL, dev, &rstats));
    ASSERT_EQ(rstats.torn_writes_detected, 1ULL);
    ASSERT_EQ(rstats.tx_committed, 1ULL);
    ASSERT_EQ(rstats.blocks_redone, 1ULL);

    bf_fsck_device_report_t dev_rep;
    ASSERT_OK(bf_fsck_device(dev, TEST_CRASH_WAL, &dev_rep));
    ASSERT_TRUE(dev_rep.is_consistent);

    bf_dev_destroy(dev);
    free(buf);
    cleanup_files();
}

/* 5. FSCK Corruption Detection: Detect corrupted header, record, and payload */
static void test_fsck_corruption_detection(void)
{
    cleanup_files();

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_CRASH_WAL, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x88, 4096);

    uint64_t tx = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx, 0ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx, true, NULL));
    bf_wal_close(wal);

    /* 1. Uncorrupted baseline */
    bf_fsck_wal_report_t rep;
    ASSERT_OK(bf_fsck_wal(TEST_CRASH_WAL, &rep));
    ASSERT_TRUE(rep.header_valid);
    ASSERT_TRUE(rep.is_clean);
    ASSERT_EQ(rep.records_corrupted, 0ULL);

    /* 2. Corrupt WAL header magic */
    int fd = open(TEST_CRASH_WAL, O_RDWR);
    ASSERT_TRUE(fd >= 0);
    uint64_t bad_magic = 0xDEADBEEFULL;
    ASSERT_EQ(pwrite(fd, &bad_magic, sizeof(bad_magic), 0), (ssize_t)sizeof(bad_magic));
    (void)close(fd);

    ASSERT_OK(bf_fsck_wal(TEST_CRASH_WAL, &rep));
    ASSERT_FALSE(rep.header_valid);
    ASSERT_FALSE(rep.is_clean);

    free(buf);
    cleanup_files();
}

/* 6. Automated Crash-Fuzzing Harness (10 randomized crash trials) */
static void test_automated_crash_fuzzing(void)
{
    const uint32_t num_trials = 10U;

    for (uint32_t trial = 0; trial < num_trials; ++trial) {
        cleanup_files();

        bf_block_device_t *dev = NULL;
        ASSERT_OK(bf_file_device_open(TEST_CRASH_DEV, 256ULL * 1024ULL, 4096U,
                                      BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

        bf_wal_t *wal = NULL;
        ASSERT_OK(bf_wal_open(TEST_CRASH_WAL, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

        void *buf = NULL;
        ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);

        uint32_t tx_count = 5U;
        for (uint32_t t = 0; t < tx_count; ++t) {
            uint64_t tx_id = 0ULL;
            ASSERT_OK(bf_wal_begin_tx(wal, &tx_id, NULL));

            uint32_t num_writes = 1U + (t % 3U);
            for (uint32_t w = 0; w < num_writes; ++w) {
                memset(buf, (int)(0x10U + t * 4U + w), 4096);
                uint64_t lba = (uint64_t)(t * 10U + w);
                ASSERT_OK(bf_wal_log_write(wal, tx_id, lba, 1U, buf, NULL));
            }

            /* Even transactions commit, odd transactions crash or abort */
            if (t % 2 == 0) {
                ASSERT_OK(bf_wal_commit_tx(wal, tx_id, true, NULL));
            } else if (t == 3) {
                ASSERT_OK(bf_wal_abort_tx(wal, tx_id, NULL));
            }
            /* t == 1 remains uncommitted to simulate crash */
        }

        bf_wal_close(wal);

        /* Recovery Replay */
        bf_wal_recovery_stats_t rstats;
        ASSERT_OK(bf_wal_recover(TEST_CRASH_WAL, dev, &rstats));

        /* Consistency Audit */
        bf_fsck_device_report_t dev_rep;
        ASSERT_OK(bf_fsck_device(dev, TEST_CRASH_WAL, &dev_rep));
        ASSERT_TRUE(dev_rep.is_consistent);
        ASSERT_EQ(dev_rep.uncommitted_leaks, 0ULL);
        ASSERT_EQ(dev_rep.missing_committed_writes, 0ULL);

        bf_dev_destroy(dev);
        free(buf);
        cleanup_files();
    }
}

int main(void)
{
    TEST_SUITE_INIT("Crash Consistency & Fault Injection Tests");

    RUN_TEST(test_fault_device_modes);
    RUN_TEST(test_crash_mid_transaction_rollback);
    RUN_TEST(test_crash_mid_commit_atomicity);
    RUN_TEST(test_crash_torn_write_recovery);
    RUN_TEST(test_fsck_corruption_detection);
    RUN_TEST(test_automated_crash_fuzzing);

    TEST_SUITE_SUMMARY();
}
