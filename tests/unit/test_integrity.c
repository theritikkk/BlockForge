/**
 * @file test_integrity.c
 * @brief Unit tests for Block Integrity Tags, Bit-Rot Detection, and WAL Self-Healing.
 */

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/crc32.h"
#include "blockforge/heal.h"
#include "blockforge/integrity.h"
#include "blockforge/wal.h"
#include "test_framework.h"

#define TEST_DATA_IMG "test_intg_data.img"
#define TEST_META_IMG "test_intg_meta.img"
#define TEST_WAL_IMG  "test_intg_journal.wal"

static void cleanup_files(void)
{
    (void)unlink(TEST_DATA_IMG);
    (void)unlink(TEST_META_IMG);
    (void)unlink(TEST_WAL_IMG);
}

/* 1. Validate 64-byte tag layout and self-CRC calculation */
static void test_integrity_tag_format(void)
{
    ASSERT_EQ(sizeof(bf_integrity_tag_t), 64ULL);

    bf_integrity_tag_t tag;
    memset(&tag, 0, sizeof(tag));
    tag.magic = BF_INTEGRITY_MAGIC;
    tag.payload_crc32c = 0x12345678U;
    tag.lba = 42ULL;
    tag.generation = 1ULL;
    tag.timestamp_ns = 999999ULL;
    tag.flags = BF_TAG_F_VALID;

    uint32_t crc1 = bf_integrity_compute_tag_crc(&tag);
    ASSERT_NE(crc1, 0U);

    tag.tag_crc32 = crc1;
    ASSERT_EQ(bf_integrity_compute_tag_crc(&tag), crc1);
}

/* 2. Validate clean end-to-end read and write with tag generation */
static void test_integrity_device_read_write(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DATA_IMG, 64ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    ASSERT_OK(bf_integrity_device_create(raw_dev, TEST_META_IMG, &intg_dev));
    ASSERT_NOT_NULL(intg_dev);

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&rbuf, 4096, 4096), 0);

    memset(wbuf, 0xAB, 4096);
    ASSERT_OK(bf_dev_write_blocks(intg_dev, 0ULL, 1U, wbuf));
    ASSERT_OK(bf_dev_flush(intg_dev));

    memset(rbuf, 0, 4096);
    ASSERT_OK(bf_dev_read_blocks(intg_dev, 0ULL, 1U, rbuf));
    ASSERT_EQ(memcmp(wbuf, rbuf, 4096), 0);

    bf_integrity_stats_t stats;
    ASSERT_OK(bf_integrity_device_get_stats(intg_dev, &stats));
    ASSERT_EQ(stats.reads_verified, 1ULL);
    ASSERT_EQ(stats.checksum_passes, 1ULL);
    ASSERT_EQ(stats.bit_rot_detected, 0ULL);

    bf_dev_destroy(intg_dev);
    free(wbuf);
    free(rbuf);
    cleanup_files();
}

/* 3. Validate Bit-Rot detection on silent data payload corruption */
static void test_bit_rot_detection(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DATA_IMG, 64ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    ASSERT_OK(bf_integrity_device_create(raw_dev, TEST_META_IMG, &intg_dev));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&rbuf, 4096, 4096), 0);

    memset(wbuf, 0x55, 4096);
    ASSERT_OK(bf_dev_write_blocks(intg_dev, 1ULL, 1U, wbuf));
    ASSERT_OK(bf_dev_flush(intg_dev));

    /* Inject silent bit rot into physical disk file behind integrity layer's back */
    int fd = open(TEST_DATA_IMG, O_RDWR);
    ASSERT_TRUE(fd >= 0);
    uint8_t corrupt_byte = 0xFF;
    ASSERT_EQ(pwrite(fd, &corrupt_byte, 1, 4096 + 50), 1);
    (void)close(fd);

    /* Read via integrity device: must detect bit rot and return BF_ERR_CORRUPT */
    ASSERT_EQ(bf_dev_read_blocks(intg_dev, 1ULL, 1U, rbuf), BF_ERR_CORRUPT);

    bf_integrity_stats_t stats;
    ASSERT_OK(bf_integrity_device_get_stats(intg_dev, &stats));
    ASSERT_EQ(stats.bit_rot_detected, 1ULL);
    ASSERT_EQ(stats.unrecoverable_reads, 1ULL);

    bf_dev_destroy(intg_dev);
    free(wbuf);
    free(rbuf);
    cleanup_files();
}

/* 4. Validate Misdirected Write protection */
static void test_misdirected_write_detection(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DATA_IMG, 64ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    ASSERT_OK(bf_integrity_device_create(raw_dev, TEST_META_IMG, &intg_dev));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&rbuf, 4096, 4096), 0);

    memset(wbuf, 0x33, 4096);
    ASSERT_OK(bf_dev_write_blocks(intg_dev, 2ULL, 1U, wbuf));
    ASSERT_OK(bf_dev_flush(intg_dev));

    /* Corrupt the tag's LBA in metadata store to simulate a misdirected write */
    int fd = open(TEST_META_IMG, O_RDWR);
    ASSERT_TRUE(fd >= 0);

    bf_integrity_tag_t tag;
    ASSERT_EQ(pread(fd, &tag, sizeof(tag), 2 * sizeof(tag)), (ssize_t)sizeof(tag));
    tag.lba = 999ULL; /* False LBA */
    tag.tag_crc32 = bf_integrity_compute_tag_crc(&tag);
    ASSERT_EQ(pwrite(fd, &tag, sizeof(tag), 2 * sizeof(tag)), (ssize_t)sizeof(tag));
    (void)close(fd);

    /* Read via integrity device: must detect misdirected write */
    ASSERT_EQ(bf_dev_read_blocks(intg_dev, 2ULL, 1U, rbuf), BF_ERR_CORRUPT);

    bf_integrity_stats_t stats;
    ASSERT_OK(bf_integrity_device_get_stats(intg_dev, &stats));
    ASSERT_EQ(stats.misdirected_writes, 1ULL);

    bf_dev_destroy(intg_dev);
    free(wbuf);
    free(rbuf);
    cleanup_files();
}

/* 5. Validate WAL-driven Self-Healing on bit rot */
static void test_wal_self_healing(void)
{
    cleanup_files();

    /* 1. Log transaction into WAL */
    bf_wal_t *wal = NULL;
    ASSERT_OK(bf_wal_open(TEST_WAL_IMG, BF_WAL_F_CREATE | BF_WAL_F_TRUNC, &wal));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, 4096, 4096), 0);
    ASSERT_EQ(posix_memalign(&rbuf, 4096, 4096), 0);
    memset(wbuf, 0x7E, 4096);

    uint64_t tx = 0ULL;
    ASSERT_OK(bf_wal_begin_tx(wal, &tx, NULL));
    ASSERT_OK(bf_wal_log_write(wal, tx, 3ULL, 1U, wbuf, NULL));
    ASSERT_OK(bf_wal_commit_tx(wal, tx, true, NULL));
    bf_wal_close(wal);

    /* 2. Open integrity device and write block */
    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DATA_IMG, 64ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    ASSERT_OK(bf_integrity_device_create(raw_dev, TEST_META_IMG, &intg_dev));
    ASSERT_OK(bf_dev_write_blocks(intg_dev, 3ULL, 1U, wbuf));
    ASSERT_OK(bf_dev_flush(intg_dev));

    /* 3. Corrupt raw block on disk to simulate bit rot */
    int fd = open(TEST_DATA_IMG, O_RDWR);
    ASSERT_TRUE(fd >= 0);
    uint8_t garbage[16] = "MEDIA_BIT_ROT!";
    ASSERT_EQ(pwrite(fd, garbage, sizeof(garbage), 3 * 4096 + 100), (ssize_t)sizeof(garbage));
    (void)close(fd);

    /* 4. Attach WAL Healer */
    bf_wal_healer_t *healer = NULL;
    ASSERT_OK(bf_wal_healer_create(TEST_WAL_IMG, &healer));
    ASSERT_OK(bf_integrity_device_set_healer(intg_dev, bf_wal_heal_lookup, healer));

    /* 5. Read block through integrity device: must detect bit rot, heal from WAL, and return clean data! */
    memset(rbuf, 0, 4096);
    ASSERT_OK(bf_dev_read_blocks(intg_dev, 3ULL, 1U, rbuf));
    ASSERT_EQ(memcmp(rbuf, wbuf, 4096), 0);

    bf_integrity_stats_t stats;
    ASSERT_OK(bf_integrity_device_get_stats(intg_dev, &stats));
    ASSERT_EQ(stats.bit_rot_detected, 1ULL);
    ASSERT_EQ(stats.blocks_healed, 1ULL);
    ASSERT_EQ(stats.unrecoverable_reads, 0ULL);

    /* 6. Verify that the physical block on disk was permanently repaired */
    fd = open(TEST_DATA_IMG, O_RDONLY);
    ASSERT_TRUE(fd >= 0);
    memset(rbuf, 0, 4096);
    ASSERT_EQ(pread(fd, rbuf, 4096, 3 * 4096), 4096);
    ASSERT_EQ(memcmp(rbuf, wbuf, 4096), 0);
    (void)close(fd);

    bf_wal_healer_destroy(healer);
    bf_dev_destroy(intg_dev);
    free(wbuf);
    free(rbuf);
    cleanup_files();
}

/* 6. Validate multi-block contiguous operations */
static void test_multi_block_integrity(void)
{
    cleanup_files();

    bf_block_device_t *raw_dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_DATA_IMG, 128ULL * 1024ULL, 4096U,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &raw_dev));

    bf_block_device_t *intg_dev = NULL;
    ASSERT_OK(bf_integrity_device_create(raw_dev, TEST_META_IMG, &intg_dev));

    const uint32_t num_blocks = 8U;
    size_t total_bytes = num_blocks * 4096U;

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, 4096, total_bytes), 0);
    ASSERT_EQ(posix_memalign(&rbuf, 4096, total_bytes), 0);

    for (uint32_t i = 0; i < num_blocks; ++i) {
        memset((uint8_t *)wbuf + i * 4096U, (int)(0x10U + i), 4096U);
    }

    ASSERT_OK(bf_dev_write_blocks(intg_dev, 0ULL, num_blocks, wbuf));
    ASSERT_OK(bf_dev_flush(intg_dev));

    memset(rbuf, 0, total_bytes);
    ASSERT_OK(bf_dev_read_blocks(intg_dev, 0ULL, num_blocks, rbuf));
    ASSERT_EQ(memcmp(wbuf, rbuf, total_bytes), 0);

    bf_integrity_stats_t stats;
    ASSERT_OK(bf_integrity_device_get_stats(intg_dev, &stats));
    ASSERT_EQ(stats.reads_verified, num_blocks);
    ASSERT_EQ(stats.checksum_passes, num_blocks);

    bf_dev_destroy(intg_dev);
    free(wbuf);
    free(rbuf);
    cleanup_files();
}

int main(void)
{
    TEST_SUITE_INIT("Checksums, Data Integrity & Self-Healing Tests");

    RUN_TEST(test_integrity_tag_format);
    RUN_TEST(test_integrity_device_read_write);
    RUN_TEST(test_bit_rot_detection);
    RUN_TEST(test_misdirected_write_detection);
    RUN_TEST(test_wal_self_healing);
    RUN_TEST(test_multi_block_integrity);

    TEST_SUITE_SUMMARY();
}
