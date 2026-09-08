/**
 * @file test_async_io.c
 * @brief Unit tests for BlockForge Asynchronous I/O subsystem.
 */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/async_io.h"
#include "blockforge/core.h"
#include "blockforge/io_uring_types.h"
#include "test_framework.h"

#define TEST_FILE_PATH "test_async_io_tmp.img"
#define BLOCK_SIZE     4096U

static void cleanup_test_file(void)
{
    (void)unlink(TEST_FILE_PATH);
}

static int create_test_file(size_t size_bytes)
{
    cleanup_test_file();
    int fd = open(TEST_FILE_PATH, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }
    if (ftruncate(fd, (off_t)size_bytes) != 0) {
        (void)close(fd);
        cleanup_test_file();
        return -1;
    }
    return fd;
}

static void test_io_uring_abi_layout(void)
{
    ASSERT_EQ(sizeof(struct io_uring_sqe), 64U);
    ASSERT_EQ(sizeof(struct io_uring_cqe), 16U);

    ASSERT_EQ(offsetof(struct io_uring_sqe, opcode), 0U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, flags), 1U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, ioprio), 2U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, fd), 4U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, off), 8U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, addr), 16U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, len), 24U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, rw_flags), 28U);
    ASSERT_EQ(offsetof(struct io_uring_sqe, user_data), 32U);

    ASSERT_EQ(offsetof(struct io_uring_cqe, user_data), 0U);
    ASSERT_EQ(offsetof(struct io_uring_cqe, res), 8U);
    ASSERT_EQ(offsetof(struct io_uring_cqe, flags), 12U);

    ASSERT_EQ(IORING_OP_NOP, 0);
    ASSERT_EQ(IORING_OP_READ, 22);
    ASSERT_EQ(IORING_OP_WRITE, 23);
}

static void test_async_create_and_destroy(void)
{
    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 16U;
    cfg.backend = BF_ASYNC_BACKEND_SYNC;

    bf_async_t *async = NULL;
    bf_status_t status = bf_async_create(&cfg, &async);
    ASSERT_EQ(status, BF_STATUS_OK);
    ASSERT_TRUE(async != NULL);
    ASSERT_EQ(bf_async_get_backend(async), BF_ASYNC_BACKEND_SYNC);
    ASSERT_TRUE(strlen(bf_async_backend_name(bf_async_get_backend(async))) > 0U);

    ASSERT_EQ(bf_async_sq_ready(async), 0U);
    ASSERT_EQ(bf_async_sq_space(async), 16U);
    ASSERT_EQ(bf_async_cq_ready(async), 0U);

    bf_async_destroy(async);

    /* Test ThreadPool backend */
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 2U;
    status = bf_async_create(&cfg, &async);
    ASSERT_EQ(status, BF_STATUS_OK);
    ASSERT_TRUE(async != NULL);
    ASSERT_EQ(bf_async_get_backend(async), BF_ASYNC_BACKEND_THREADPOOL);
    bf_async_destroy(async);

    /* Test AUTO backend */
    cfg.backend = BF_ASYNC_BACKEND_AUTO;
    status = bf_async_create(&cfg, &async);
    ASSERT_EQ(status, BF_STATUS_OK);
    ASSERT_TRUE(async != NULL);
    bf_async_destroy(async);

    /* Test invalid arguments */
    ASSERT_EQ(bf_async_create(NULL, &async), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_async_create(&cfg, NULL), BF_ERR_INVALID_ARG);

    /* Test non-power-of-two queue depth */
    cfg.entries = 15U;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_ERR_INVALID_ARG);

    cfg.entries = 0U;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_ERR_INVALID_ARG);
}

static void test_async_single_io_sync(void)
{
    int fd = create_test_file(BLOCK_SIZE * 4U);
    ASSERT_TRUE(fd >= 0);

    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 8U;
    cfg.backend = BF_ASYNC_BACKEND_SYNC;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    /* Prepare write */
    uint8_t write_buf[BLOCK_SIZE];
    memset(write_buf, 0xAB, sizeof(write_buf));

    bf_async_sqe_t *sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe != NULL);
    bf_async_prep_write(sqe, fd, write_buf, BLOCK_SIZE, 0ULL, 0x1001ULL);

    ASSERT_EQ(bf_async_sq_ready(async), 1U);
    ASSERT_EQ(bf_async_sq_space(async), 7U);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit(async, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 1U);
    ASSERT_EQ(bf_async_sq_ready(async), 0U);
    ASSERT_EQ(bf_async_cq_ready(async), 1U);

    /* Peek and consume CQE */
    bf_async_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    ASSERT_EQ(bf_async_peek_cqe(async, &cqe), BF_STATUS_OK);
    ASSERT_EQ(cqe.user_data, 0x1001ULL);
    ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);
    ASSERT_EQ(cqe.flags, 0U);

    bf_async_cqe_seen(async);
    ASSERT_EQ(bf_async_cq_ready(async), 0U);
    ASSERT_EQ(bf_async_peek_cqe(async, &cqe), BF_ERR_NOT_FOUND);

    /* Prepare read */
    uint8_t read_buf[BLOCK_SIZE];
    memset(read_buf, 0, sizeof(read_buf));

    sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe != NULL);
    bf_async_prep_read(sqe, fd, read_buf, BLOCK_SIZE, 0ULL, 0x2002ULL);

    ASSERT_EQ(bf_async_submit(async, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 1U);

    /* Reap CQE in one step */
    memset(&cqe, 0, sizeof(cqe));
    ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
    ASSERT_EQ(cqe.user_data, 0x2002ULL);
    ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);

    ASSERT_EQ(memcmp(write_buf, read_buf, BLOCK_SIZE), 0);

    bf_async_destroy(async);
    (void)close(fd);
    cleanup_test_file();
}

static void test_async_single_io_threadpool(void)
{
    int fd = create_test_file(BLOCK_SIZE * 4U);
    ASSERT_TRUE(fd >= 0);

    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 16U;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 2U;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    uint8_t write_buf[BLOCK_SIZE];
    for (size_t i = 0; i < BLOCK_SIZE; i++) {
        write_buf[i] = (uint8_t)(i & 0xFFU);
    }

    bf_async_sqe_t *sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe != NULL);
    bf_async_prep_write(sqe, fd, write_buf, BLOCK_SIZE, (uint64_t)BLOCK_SIZE, 0x3003ULL);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit(async, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 1U);

    /* Wait for completion */
    bf_async_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    ASSERT_EQ(bf_async_wait_cqe(async, &cqe), BF_STATUS_OK);
    ASSERT_EQ(cqe.user_data, 0x3003ULL);
    ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);
    bf_async_cqe_seen(async);

    /* Read back with wait_cqe_timeout */
    uint8_t read_buf[BLOCK_SIZE];
    memset(read_buf, 0, sizeof(read_buf));

    sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe != NULL);
    bf_async_prep_read(sqe, fd, read_buf, BLOCK_SIZE, (uint64_t)BLOCK_SIZE, 0x4004ULL);

    ASSERT_EQ(bf_async_submit(async, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 1U);

    memset(&cqe, 0, sizeof(cqe));
    ASSERT_EQ(bf_async_wait_cqe_timeout(async, &cqe, 5000U), BF_STATUS_OK);
    ASSERT_EQ(cqe.user_data, 0x4004ULL);
    ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);
    bf_async_cqe_seen(async);

    ASSERT_EQ(memcmp(write_buf, read_buf, BLOCK_SIZE), 0);

    bf_async_destroy(async);
    (void)close(fd);
    cleanup_test_file();
}

static void test_async_batched_submissions(void)
{
    const uint32_t count = 32U;
    int fd = create_test_file((size_t)count * BLOCK_SIZE);
    ASSERT_TRUE(fd >= 0);

    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 64U;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 4U;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    uint8_t *write_payloads = (uint8_t *)malloc((size_t)count * BLOCK_SIZE);
    ASSERT_TRUE(write_payloads != NULL);

    for (uint32_t i = 0U; i < count; i++) {
        uint8_t *block = write_payloads + (size_t)i * BLOCK_SIZE;
        memset(block, (int)(i + 1U), BLOCK_SIZE);

        bf_async_sqe_t *sqe = bf_async_get_sqe(async);
        ASSERT_TRUE(sqe != NULL);
        uint64_t offset = (uint64_t)i * (uint64_t)BLOCK_SIZE;
        uint64_t user_cookie = 10000ULL + (uint64_t)i;
        bf_async_prep_write(sqe, fd, block, BLOCK_SIZE, offset, user_cookie);
    }

    ASSERT_EQ(bf_async_sq_ready(async), count);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit_and_wait(async, count, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, count);

    /* Reap all write completions */
    bool reaped_writes[32];
    memset(reaped_writes, 0, sizeof(reaped_writes));

    for (uint32_t i = 0U; i < count; i++) {
        bf_async_cqe_t cqe;
        memset(&cqe, 0, sizeof(cqe));
        ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
        ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);
        uint64_t idx = cqe.user_data - 10000ULL;
        ASSERT_TRUE(idx < count);
        ASSERT_FALSE(reaped_writes[idx]);
        reaped_writes[idx] = true;
    }

    for (uint32_t i = 0U; i < count; i++) {
        ASSERT_TRUE(reaped_writes[i]);
    }

    /* Batched reads */
    uint8_t *read_payloads = (uint8_t *)malloc((size_t)count * BLOCK_SIZE);
    ASSERT_TRUE(read_payloads != NULL);
    memset(read_payloads, 0, (size_t)count * BLOCK_SIZE);

    for (uint32_t i = 0U; i < count; i++) {
        uint8_t *block = read_payloads + (size_t)i * BLOCK_SIZE;
        bf_async_sqe_t *sqe = bf_async_get_sqe(async);
        ASSERT_TRUE(sqe != NULL);
        uint64_t offset = (uint64_t)i * (uint64_t)BLOCK_SIZE;
        uint64_t user_cookie = 20000ULL + (uint64_t)i;
        bf_async_prep_read(sqe, fd, block, BLOCK_SIZE, offset, user_cookie);
    }

    ASSERT_EQ(bf_async_submit_and_wait(async, count, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, count);

    bool reaped_reads[32];
    memset(reaped_reads, 0, sizeof(reaped_reads));

    for (uint32_t i = 0U; i < count; i++) {
        bf_async_cqe_t cqe;
        memset(&cqe, 0, sizeof(cqe));
        ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
        ASSERT_EQ(cqe.res, (int32_t)BLOCK_SIZE);
        uint64_t idx = cqe.user_data - 20000ULL;
        ASSERT_TRUE(idx < count);
        ASSERT_FALSE(reaped_reads[idx]);
        reaped_reads[idx] = true;
    }

    for (uint32_t i = 0U; i < count; i++) {
        ASSERT_TRUE(reaped_reads[i]);
        const uint8_t *expected = write_payloads + (size_t)i * BLOCK_SIZE;
        const uint8_t *actual = read_payloads + (size_t)i * BLOCK_SIZE;
        ASSERT_EQ(memcmp(expected, actual, BLOCK_SIZE), 0);
    }

    free(read_payloads);
    free(write_payloads);
    bf_async_destroy(async);
    (void)close(fd);
    cleanup_test_file();
}

static void test_async_fsync_and_nop(void)
{
    int fd = create_test_file(BLOCK_SIZE);
    ASSERT_TRUE(fd >= 0);

    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 8U;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 2U;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    bf_async_sqe_t *sqe_nop = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe_nop != NULL);
    bf_async_prep_nop(sqe_nop, 0x999ULL);

    bf_async_sqe_t *sqe_fsync = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe_fsync != NULL);
    bf_async_prep_fsync(sqe_fsync, fd, 0x888ULL);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit_and_wait(async, 2U, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 2U);

    bool seen_nop = false;
    bool seen_fsync = false;

    for (int i = 0; i < 2; i++) {
        bf_async_cqe_t cqe;
        memset(&cqe, 0, sizeof(cqe));
        ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
        ASSERT_EQ(cqe.res, 0);
        if (cqe.user_data == 0x999ULL) {
            seen_nop = true;
        } else if (cqe.user_data == 0x888ULL) {
            seen_fsync = true;
        }
    }

    ASSERT_TRUE(seen_nop);
    ASSERT_TRUE(seen_fsync);

    bf_async_destroy(async);
    (void)close(fd);
    cleanup_test_file();
}

static void test_async_error_handling(void)
{
    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 4U;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 1U;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    /* Submit operation with invalid file descriptor -1 */
    uint8_t dummy[64];
    bf_async_sqe_t *sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(sqe != NULL);
    bf_async_prep_read(sqe, -1, dummy, sizeof(dummy), 0ULL, 0xBAD1ULL);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit_and_wait(async, 1U, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 1U);

    bf_async_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
    ASSERT_EQ(cqe.user_data, 0xBAD1ULL);
    /* Should return negative errno (-EBADF) */
    ASSERT_TRUE(cqe.res < 0);
    ASSERT_EQ(cqe.res, -EBADF);

    bf_async_destroy(async);
}

static void test_async_queue_boundaries(void)
{
    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 4U;
    cfg.backend = BF_ASYNC_BACKEND_SYNC;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    ASSERT_EQ(bf_async_sq_space(async), 4U);

    for (uint32_t i = 0U; i < 4U; i++) {
        bf_async_sqe_t *sqe = bf_async_get_sqe(async);
        ASSERT_TRUE(sqe != NULL);
        bf_async_prep_nop(sqe, (uint64_t)i);
    }

    ASSERT_EQ(bf_async_sq_space(async), 0U);
    /* 5th SQE should fail due to full queue */
    bf_async_sqe_t *overflow_sqe = bf_async_get_sqe(async);
    ASSERT_TRUE(overflow_sqe == NULL);

    uint32_t submitted = 0U;
    ASSERT_EQ(bf_async_submit(async, &submitted), BF_STATUS_OK);
    ASSERT_EQ(submitted, 4U);

    ASSERT_EQ(bf_async_sq_space(async), 4U);

    for (uint32_t i = 0U; i < 4U; i++) {
        bf_async_cqe_t cqe;
        ASSERT_EQ(bf_async_reap_cqe(async, &cqe), BF_STATUS_OK);
        ASSERT_EQ(cqe.user_data, (uint64_t)i);
    }

    bf_async_destroy(async);
}

static void test_async_wait_timeout(void)
{
    bf_async_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.entries = 4U;
    cfg.backend = BF_ASYNC_BACKEND_THREADPOOL;
    cfg.num_workers = 1U;

    bf_async_t *async = NULL;
    ASSERT_EQ(bf_async_create(&cfg, &async), BF_STATUS_OK);

    /* Nothing submitted; wait_cqe_timeout should return BF_ERR_TIMEOUT */
    bf_async_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    bf_status_t status = bf_async_wait_cqe_timeout(async, &cqe, 50U);
    ASSERT_EQ(status, BF_ERR_TIMEOUT);

    bf_async_destroy(async);
}

int main(void)
{
    TEST_SUITE_INIT("Asynchronous I/O Subsystem (io_uring vs Sync)");

    RUN_TEST(test_io_uring_abi_layout);
    RUN_TEST(test_async_create_and_destroy);
    RUN_TEST(test_async_single_io_sync);
    RUN_TEST(test_async_single_io_threadpool);
    RUN_TEST(test_async_batched_submissions);
    RUN_TEST(test_async_fsync_and_nop);
    RUN_TEST(test_async_error_handling);
    RUN_TEST(test_async_queue_boundaries);
    RUN_TEST(test_async_wait_timeout);

    TEST_SUITE_SUMMARY();
}
