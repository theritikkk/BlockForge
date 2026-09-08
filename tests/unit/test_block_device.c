/**
 * @file test_block_device.c
 * @brief Unit tests for BlockForge Virtual Block Device and POSIX file backend.
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "test_framework.h"

#define TEST_IMG_PATH "test_device.img"

static void cleanup_test_file(void)
{
    (void)unlink(TEST_IMG_PATH);
}

static void test_device_lifecycle(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL; /* 64 KiB = 16 blocks */
    const uint32_t block_size = 4096U;

    bf_status_t st = bf_file_device_open(TEST_IMG_PATH,
                                         size_bytes,
                                         block_size,
                                         BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                         &dev);
    ASSERT_OK(st);
    ASSERT_NOT_NULL(dev);

    ASSERT_TRUE(bf_dev_is_open(dev));
    ASSERT_EQ(bf_dev_get_total_blocks(dev), 16ULL);
    ASSERT_EQ(bf_dev_get_block_size(dev), 4096U);
    ASSERT_EQ(bf_dev_get_capacity_bytes(dev), 65536ULL);

    ASSERT_OK(bf_dev_close(dev));
    ASSERT_FALSE(bf_dev_is_open(dev));

    bf_dev_destroy(dev);
    cleanup_test_file();
}

static void test_read_write_persistence(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, block_size, block_size), 0);
    ASSERT_EQ(posix_memalign(&rbuf, block_size, block_size), 0);

    /* Write pattern to block 0 */
    memset(wbuf, 0xAB, block_size);
    ASSERT_OK(bf_dev_write_blocks(dev, 0ULL, 1U, wbuf));

    /* Write pattern to block 3 */
    memset(wbuf, 0xCD, block_size);
    ASSERT_OK(bf_dev_write_blocks(dev, 3ULL, 1U, wbuf));

    ASSERT_OK(bf_dev_flush(dev));
    ASSERT_OK(bf_dev_close(dev));
    bf_dev_destroy(dev);
    dev = NULL;

    /* Re-open existing device without CREATE flag */
    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH, 0ULL, block_size, 0U, &dev));
    ASSERT_EQ(bf_dev_get_total_blocks(dev), 16ULL);

    /* Verify block 0 */
    memset(rbuf, 0, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, rbuf));
    memset(wbuf, 0xAB, block_size);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    /* Verify block 3 */
    memset(rbuf, 0, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 3ULL, 1U, rbuf));
    memset(wbuf, 0xCD, block_size);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    /* Verify untouched block 1 (zeros) */
    memset(rbuf, 0xFF, block_size);
    ASSERT_OK(bf_dev_read_blocks(dev, 1ULL, 1U, rbuf));
    memset(wbuf, 0, block_size);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size), 0);

    bf_dev_destroy(dev);
    free(wbuf);
    free(rbuf);
    cleanup_test_file();
}

static void test_multi_block_io(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 128ULL * 1024ULL; /* 32 blocks */
    const uint32_t block_size = 4096U;
    const uint32_t num_blocks = 4U;
    const size_t total_io_bytes = (size_t)num_blocks * block_size;

    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, block_size, total_io_bytes), 0);
    ASSERT_EQ(posix_memalign(&rbuf, block_size, total_io_bytes), 0);

    uint8_t *byte_ptr = (uint8_t *)wbuf;
    for (size_t i = 0; i < total_io_bytes; ++i) {
        byte_ptr[i] = (uint8_t)(i & 0xFFU);
    }

    /* Write 4 contiguous blocks starting at LBA 8 */
    ASSERT_OK(bf_dev_write_blocks(dev, 8ULL, num_blocks, wbuf));
    ASSERT_OK(bf_dev_flush(dev));

    /* Read back 4 blocks starting at LBA 8 */
    memset(rbuf, 0, total_io_bytes);
    ASSERT_OK(bf_dev_read_blocks(dev, 8ULL, num_blocks, rbuf));
    ASSERT_EQ(memcmp(rbuf, wbuf, total_io_bytes), 0);

    bf_dev_destroy(dev);
    free(wbuf);
    free(rbuf);
    cleanup_test_file();
}

static void test_boundary_and_overflow(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL; /* 16 blocks */
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Zero blocks requested is a valid no-op */
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 0U, buf));
    ASSERT_OK(bf_dev_write_blocks(dev, 0ULL, 0U, buf));

    /* Valid last block: LBA 15, length 1 */
    ASSERT_OK(bf_dev_read_blocks(dev, 15ULL, 1U, buf));

    /* Out of bounds: LBA 16, length 1 */
    ASSERT_EQ(bf_dev_read_blocks(dev, 16ULL, 1U, buf), BF_ERR_OUT_OF_BOUNDS);

    /* Out of bounds: LBA 15, length 2 (spills past 16) */
    ASSERT_EQ(bf_dev_write_blocks(dev, 15ULL, 2U, buf), BF_ERR_OUT_OF_BOUNDS);

    /* Integer overflow: UINT64_MAX */
    ASSERT_EQ(bf_dev_read_blocks(dev, UINT64_MAX, 1U, buf), BF_ERR_OUT_OF_BOUNDS);
    ASSERT_EQ(bf_dev_write_blocks(dev, UINT64_MAX - 1ULL, 5U, buf), BF_ERR_OUT_OF_BOUNDS);

    bf_dev_destroy(dev);
    free(buf);
    cleanup_test_file();
}

static void test_alignment_enforcement(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    /* Allocate buffer with extra byte to create misaligned pointer */
    uint8_t *raw_buf = (uint8_t *)malloc(block_size * 2U);
    ASSERT_NOT_NULL(raw_buf);

    /* Find a misaligned pointer */
    uint8_t *unaligned_buf = raw_buf;
    if (BF_IS_ALIGNED(unaligned_buf, block_size)) {
        unaligned_buf += 1;
    }

    ASSERT_FALSE(BF_IS_ALIGNED(unaligned_buf, block_size));
    ASSERT_EQ(bf_dev_read_blocks(dev, 0ULL, 1U, unaligned_buf), BF_ERR_ALIGNMENT);
    ASSERT_EQ(bf_dev_write_blocks(dev, 0ULL, 1U, unaligned_buf), BF_ERR_ALIGNMENT);

    free(raw_buf);
    bf_dev_destroy(dev);
    cleanup_test_file();
}

static void test_readonly_mode(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    /* Create device first */
    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));
    ASSERT_OK(bf_dev_close(dev));
    bf_dev_destroy(dev);
    dev = NULL;

    /* Reopen as READONLY */
    ASSERT_OK(bf_file_device_open(TEST_IMG_PATH,
                                  0ULL,
                                  block_size,
                                  BF_DEV_F_READONLY,
                                  &dev));

    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, block_size, block_size), 0);

    /* Reads should succeed */
    ASSERT_OK(bf_dev_read_blocks(dev, 0ULL, 1U, buf));

    /* Writes must be rejected */
    ASSERT_EQ(bf_dev_write_blocks(dev, 0ULL, 1U, buf), BF_ERR_UNSUPPORTED);

    bf_dev_destroy(dev);
    free(buf);
    cleanup_test_file();
}

static void test_invalid_parameters(void)
{
    cleanup_test_file();

    bf_block_device_t *dev = NULL;
    void *buf = NULL;
    ASSERT_EQ(posix_memalign(&buf, 4096, 4096), 0);

    /* NULL device checks */
    ASSERT_EQ(bf_dev_read_blocks(NULL, 0ULL, 1U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_dev_write_blocks(NULL, 0ULL, 1U, buf), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_dev_flush(NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_dev_close(NULL), BF_ERR_INVALID_ARG);

    /* Invalid block size (not power of two) */
    ASSERT_EQ(bf_file_device_open(TEST_IMG_PATH, 65536ULL, 3000U, BF_DEV_F_CREATE, &dev), BF_ERR_INVALID_ARG);

    /* Block size < 512 */
    ASSERT_EQ(bf_file_device_open(TEST_IMG_PATH, 65536ULL, 256U, BF_DEV_F_CREATE, &dev), BF_ERR_INVALID_ARG);

    /* Non-existent file without create flag */
    ASSERT_EQ(bf_file_device_open("non_existent_file.img", 0ULL, 4096U, 0U, &dev), BF_ERR_NOT_FOUND);

    free(buf);
}

int main(void)
{
    TEST_SUITE_INIT("Block Device Simulator Tests");

    RUN_TEST(test_device_lifecycle);
    RUN_TEST(test_read_write_persistence);
    RUN_TEST(test_multi_block_io);
    RUN_TEST(test_boundary_and_overflow);
    RUN_TEST(test_alignment_enforcement);
    RUN_TEST(test_readonly_mode);
    RUN_TEST(test_invalid_parameters);

    TEST_SUITE_SUMMARY();
}
