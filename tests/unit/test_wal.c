/**
 * @file test_wal.c
 * @brief Unit test suite for BlockForge Write-Ahead Logging (WAL) and ARIES recovery.
 */

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/crc32.h"
#include "blockforge/wal.h"
#include "test_framework.h"

#define TEST_WAL_FILE "test_engine.wal"
#define TEST_DEV_FILE "test_target_dev.img"

static void cleanup_test_files(void)
{
    (void)unlink(TEST_WAL_FILE);
    (void)unlink(TEST_DEV_FILE);
}

/* 1. Validate table-driven CRC32 and Castagnoli CRC32C */
static void test_crc32_checksums(void)
{
    const char *test_vector = "123456789";
    size_t len = strlen(test_vector);

    /* Standard IEEE 802.3 test vector: 0xCBF43926 */
    uint32_t crc_ieee = bf_crc32(test_vector, len);
    ASSERT_EQ(crc_ieee, 0xCBF43926U);

    /* Standard Castagnoli CRC32C test vector: 0xE3069283 */
    uint32_t crc_cast = bf_crc32c(test_vector, len);
    ASSERT_EQ(crc_cast, 0xE3069283U);

    /* Incremental update equivalence */
    uint32_t chunked = bf_crc32_update(0U, test_vector, 4);
    chunked = bf_crc32_update(chunked, test_vector + 4, len - 4);
    ASSERT_EQ(chunked, crc_ieee);

    /* Bit flip avalanche test: flipping one bit produces completely distinct checksum */
    char flipped[10];
    memcpy(flipped, test_vector, 10);
    flipped[0] ^= 0x01;
    uint32_t flipped_crc = bf_crc32(flipped, len);
    ASSERT_NE(flipped_crc, crc_ieee);
}

/* 2. Validate WAL creation, header integrity, monotonic LSNs, and reopen */
static void test_wal_lifecycle_and_records(void)
{
    cleanup_test_files();

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));
    ASSERT_NOT_NULL(wal);

    uint64_t tx_id = 0ULL;
    uint64_t lsn_begin = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx_id, &lsn_begin));
    ASSERT_EQ(tx_id, 1ULL);
    ASSERT_EQ(lsn_begin, 1ULL);

    /* Log 1 data block write */
    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x5A, 4096);

    uint64_t lsn_write = 0ULL;
    ASSERT_OK(bf_wal_log_write(wal, tx_id, 10ULL, 1U, buf, &lsn_write));
    ASSERT_EQ(lsn_write, 2ULL);

    /* Commit transaction with sync */
    uint64_t lsn_commit = 0ULL;
    ASSERT_OK(bf_wal_commit_tx(wal, tx_id, true, &lsn_commit));
    ASSERT_EQ(lsn_commit, 3ULL);
    ASSERT_EQ(bf_wal_get_last_lsn(wal), 3ULL);

    bf_wal_stats_t stats;
    ASSERT_OK(bf_wal_get_stats(wal, &stats));
    ASSERT_EQ(stats.tx_begun, 1ULL);
    ASSERT_EQ(stats.tx_committed, 1ULL);
    ASSERT_EQ(stats.tx_aborted, 0ULL);
    ASSERT_EQ(stats.total_records_written, 3ULL);
    ASSERT_EQ(stats.sync_ops, 1ULL);

    bf_wal_close(wal);
    free(buf);

    /* Reopen existing WAL file */
    bf_wal_t *wal_reopened = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_FILE, BF_WAL_F_CREATE, &wal_reopened));
    ASSERT_NOT_NULL(wal_reopened);
    ASSERT_EQ(bf_wal_get_last_lsn(wal_reopened), 3ULL);

    /* Next transaction starts with tx_id = 2 */
    uint64_t next_tx = 0ULL;
    uint64_t next_lsn = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal_reopened, &next_tx, &next_lsn));
    ASSERT_EQ(next_tx, 2ULL);
    ASSERT_EQ(next_lsn, 4ULL);

    bf_wal_close(wal_reopened);
    cleanup_test_files();
}

/* 3. ARIES crash recovery: Redo all committed transactions into target block device */
static void test_wal_crash_recovery_committed(void)
{
    cleanup_test_files();

    /* 1. Create target block device of 32 blocks (128 KB) */
    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DEV_FILE, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    /* Initialize target blocks to zero */
    void *zero_buf = NULL;
    ASSERT_EQ(posix_memalign(&zero_buf, 4096, 4096), 0);
    memset(zero_buf, 0, 4096);
    for (uint64_t i = 0; i < 4; ++i) {
        ASSERT_OK(bf_dev_write_blocks(dev, i, 1U, zero_buf));
    }
    ASSERT_OK(bf_dev_flush(dev));

    /* 2. Open WAL and append two committed transactions */
    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf_a = NULL;
    void *buf_b = NULL;
    void *buf_c = NULL;
    ASSERT_EQ(posix_memalign(&buf_a, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&buf_b, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&buf_c, 4096, 4096), 0);
    memset(buf_a, 0xAA, 4096);
    memset(buf_b, 0xBB, 4096);
    memset(buf_c, 0xCC, 4096);

    /* Tx 1 writes LBA 0 (0xAA) and LBA 1 (0xBB) */
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, buf_a, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 1ULL, 1U, buf_b, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));

    /* Tx 2 writes LBA 2 (0xCC) */
    uint64_t tx2 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx2, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 2ULL, 1U, buf_c, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx2, true, NULL));

    bf_wal_close(wal);

    /* Verify target block device is STILL all zeroes (data was buffered, never flushed to dev) */
    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, 4096, 4096), 0);
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, zero_buf, 4096), 0);

    /* 3. Execute ARIES crash recovery replay */
    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_WAL_FILE, dev, &rstats));

    ASSERT_EQ(rstats.records_scanned, 7ULL);
    ASSERT_EQ(rstats.tx_committed, 2ULL);
    ASSERT_EQ(rstats.tx_aborted_or_incomplete, 0ULL);
    ASSERT_EQ(rstats.blocks_redone, 3ULL);
    ASSERT_EQ(rstats.torn_writes_detected, 0ULL);

    /* 4. Verify target block device now contains reconstructed data */
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf_a, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 1ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf_b, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 2ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf_c, 4096), 0);

    bf_dev_destroy(dev);
    free(zero_buf);
    free(buf_a);
    free(buf_b);
    free(buf_c);
    free(read_buf);
    cleanup_test_files();
}

/* 4. ARIES crash recovery: Rollback uncommitted and aborted transactions */
static void test_wal_crash_recovery_uncommitted_rollback(void)
{
    cleanup_test_files();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DEV_FILE, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    void *zero_buf = NULL;
    void *data_buf = NULL;
    ASSERT_EQ(posix_memalign(&zero_buf, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&data_buf, 4096, 4096), 0);
    memset(zero_buf, 0, 4096);
    memset(data_buf, 0x77, 4096);

    for (uint64_t i = 0; i < 4; ++i) {
        ASSERT_OK(bf_dev_write_blocks(dev, i, 1U, zero_buf));
    }
    ASSERT_OK(bf_dev_flush(dev));

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    /* Tx 1: Committed write to LBA 0 */
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, data_buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));

    /* Tx 2: Uncommitted write to LBA 1 (simulated crash before commit) */
    uint64_t tx2 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx2, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 1ULL, 1U, data_buf, NULL));
    /* NO COMMIT */

    /* Tx 3: Explicitly aborted write to LBA 2 */
    uint64_t tx3 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx3, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx3, 2ULL, 1U, data_buf, NULL));
    ASSERT_OK(bf_wal_abort_tx(wal, tx3, NULL));

    bf_wal_close(wal);

    /* Replay recovery */
    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_WAL_FILE, dev, &rstats));

    ASSERT_EQ(rstats.tx_committed, 1ULL);
    ASSERT_EQ(rstats.tx_aborted_or_incomplete, 2ULL);
    ASSERT_EQ(rstats.blocks_redone, 1ULL);

    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, 4096, 4096), 0);

    /* LBA 0 must be updated */
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, data_buf, 4096), 0);

    /* LBA 1 and 2 must remain zero */
    ASSERT_OK(bf_dev_read_blocks(dev, 1ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, zero_buf, 4096), 0);

    ASSERT_OK(bf_dev_read_blocks(dev, 2ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, zero_buf, 4096), 0);

    bf_dev_destroy(dev);
    free(zero_buf);
    free(data_buf);
    free(read_buf);
    cleanup_test_files();
}

/* 5. Torn-write fault tolerance and checkpoint pointer validation */
static void test_wal_torn_write_and_checkpoint(void)
{
    cleanup_test_files();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DEV_FILE, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_FILE, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);
    memset(buf, 0x42, 4096);

    /* Tx 1 commits */
    uint64_t tx1 = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx1, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx1, 0ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx1, true, NULL));

    /* Create checkpoint */
    uint64_t ckpt_lsn = 0ULL;
    ASSERT_OK(bf_wal_checkpoint(wal, dev, NULL, &ckpt_lsn));
    ASSERT_EQ(ckpt_lsn, 4ULL); /* 1(begin) + 2(write) + 3(commit) + 4(checkpoint) */

    /* Tx 2 commits after checkpoint */
    uint64_t tx2 = 0ULL;
    memset(buf, 0x99, 4096);
    ASSERT_OK(bf_wal_begin_tx(wal, &tx2, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx2, 1ULL, 1U, buf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx2, true, NULL));

    bf_wal_close(wal);

    /* Inject torn write at end of WAL file (simulate power loss mid-write) */
    int fd = open(TEST_WAL_FILE, O_WRONLY | O_APPEND);
    ASSERT_TRUE(fd >= 0);
    const char torn_garbage[] = "TORN_PARTIAL_BYTES_XYZ!";
    ssize_t w = write(fd, torn_garbage, sizeof(torn_garbage));
    ASSERT_EQ(w, (ssize_t)sizeof(torn_garbage));
    (void)close(fd);

    /* Recovery must detect torn write, halt cleanly without error, and recover committed data */
    bf_wal_recovery_stats_t rstats;
    ASSERT_OK(bf_wal_recover(TEST_WAL_FILE, dev, &rstats));

    ASSERT_EQ(rstats.torn_writes_detected, 1ULL);
    ASSERT_EQ(rstats.tx_committed, 1ULL); /* Scanned from checkpoint: Tx 2 committed */
    ASSERT_EQ(rstats.blocks_redone, 1ULL);

    void *read_buf = NULL;
    ASSERT_EQ(posix_memalign(&read_buf, 4096, 4096), 0);
    ASSERT_OK(bf_dev_read_blocks(dev, 1ULL, 1U, read_buf));
    ASSERT_EQ(memcmp(read_buf, buf, 4096), 0);

    bf_dev_destroy(dev);
    free(buf);
    free(read_buf);
    cleanup_test_files();
}

int main(void)
{
    TEST_SUITE_INIT("Write-Ahead Log (WAL) & ARIES Recovery Tests");

    RUN_TEST(test_crc32_checksums);
    RUN_TEST(test_wal_lifecycle_and_records);
    RUN_TEST(test_wal_crash_recovery_committed);
    RUN_TEST(test_wal_crash_recovery_uncommitted_rollback);
    RUN_TEST(test_wal_torn_write_and_checkpoint);

    TEST_SUITE_SUMMARY();
}
