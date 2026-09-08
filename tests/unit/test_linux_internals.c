/**
 * @file test_linux_internals.c
 * @brief Unit tests for Linux storage internals simulation (bio, blk-mq, NVMe SQE/CQE).
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/linux_internals.h"
#include "test_framework.h"

static void test_kernel_struct_sizes_and_alignments(void)
{
    ASSERT_EQ(sizeof(bf_nvme_sqe_t), 64ULL);
    ASSERT_EQ(sizeof(bf_nvme_cqe_t), 16ULL);

    ASSERT_TRUE(sizeof(bf_kernel_bvec_t) > 0ULL);
    ASSERT_TRUE(sizeof(bf_kernel_bio_t) > 0ULL);
    ASSERT_TRUE(sizeof(bf_kernel_request_t) > 0ULL);

    /* Verify layout inspector executes cleanly */
    bf_linux_internals_inspect_layouts();
}

static bool g_parent_completed = false;
static bf_status_t g_parent_status = BF_ERR_IO;

static void on_parent_bio_complete(bf_kernel_bio_t *bio, bf_status_t status)
{
    (void)bio;
    g_parent_completed = true;
    g_parent_status = status;
}

static void test_bio_scatter_gather_and_splitting(void)
{
    g_parent_completed = false;
    g_parent_status = BF_ERR_IO;

    bf_kernel_bio_t *bio = NULL;
    ASSERT_EQ(bf_bio_create(1000ULL, BF_REQ_OP_WRITE | BF_REQ_SYNC, 8U, &bio), BF_STATUS_OK);
    ASSERT_TRUE(bio != NULL);
    bio->bi_end_io = on_parent_bio_complete;

    uint8_t dummy_pages[4][4096];
    for (int i = 0; i < 4; i++) {
        ASSERT_EQ(bf_bio_add_page(bio, &dummy_pages[i][0], 4096U, 0U), BF_STATUS_OK);
    }

    ASSERT_EQ(bio->bi_vcnt, 4U);
    ASSERT_EQ(bio->bi_size, 16384U);
    ASSERT_EQ(bio->bi_sector, 1000ULL);

    /* Split bio at 8192 bytes (2 pages) */
    bf_kernel_bio_t *child = NULL;
    ASSERT_EQ(bf_bio_split(bio, 8192U, &child), BF_STATUS_OK);
    ASSERT_TRUE(child != NULL);

    ASSERT_EQ(child->bi_size, 8192U);
    ASSERT_EQ(child->bi_sector, 1000ULL);
    ASSERT_EQ(child->bi_parent, bio);

    /* Parent should have shrunk by 8192 bytes (16 sectors) and have 2 references (parent + child) */
    ASSERT_EQ(bio->bi_size, 8192U);
    ASSERT_EQ(bio->bi_sector, 1016ULL); /* 1000 + 8192/512 */
    ASSERT_EQ(bio->bi_split_cnt, 2U);

    /* Completing child alone should not complete parent */
    bf_bio_endio(child, BF_STATUS_OK);
    ASSERT_FALSE(g_parent_completed);
    ASSERT_EQ(bio->bi_split_cnt, 1U);

    /* Completing parent should invoke callback */
    bf_bio_endio(bio, BF_STATUS_OK);
    ASSERT_TRUE(g_parent_completed);
    ASSERT_EQ(g_parent_status, BF_STATUS_OK);

    bf_bio_destroy(bio);
}

static void test_blk_mq_multiqueue_submission_and_dispatch(void)
{
    bf_blk_mq_sim_t *sim = NULL;
    /* 4 CPUs mapped onto 2 Hardware Dispatch Queues (2 CPUs per HWQ) */
    ASSERT_EQ(bf_blk_mq_sim_create(4U, 2U, 16U, &sim), BF_STATUS_OK);
    ASSERT_TRUE(sim != NULL);

    bf_kernel_bio_t *bio0 = NULL;
    bf_kernel_bio_t *bio1 = NULL;
    uint8_t page0[4096];
    uint8_t page1[4096];

    ASSERT_EQ(bf_bio_create(2048ULL, BF_REQ_OP_READ, 2U, &bio0), BF_STATUS_OK);
    ASSERT_EQ(bf_bio_add_page(bio0, page0, 4096U, 0U), BF_STATUS_OK);

    ASSERT_EQ(bf_bio_create(4096ULL, BF_REQ_OP_WRITE | BF_REQ_FUA, 2U, &bio1), BF_STATUS_OK);
    ASSERT_EQ(bf_bio_add_page(bio1, page1, 4096U, 0U), BF_STATUS_OK);

    uint32_t tag0 = 0U;
    uint32_t tag1 = 0U;

    /* Submit bio0 on CPU 0 (mapped to HWQ 0) */
    ASSERT_EQ(bf_blk_mq_sim_submit(sim, 0U, bio0, &tag0), BF_STATUS_OK);
    ASSERT_TRUE(tag0 > 0U);

    /* Submit bio1 on CPU 1 (mapped to HWQ 1) */
    ASSERT_EQ(bf_blk_mq_sim_submit(sim, 1U, bio1, &tag1), BF_STATUS_OK);
    ASSERT_TRUE(tag1 > 0U);

    /* Dispatch from HWQ 0 -> translates to NVMe Read SQE */
    bf_nvme_sqe_t sqe0;
    memset(&sqe0, 0, sizeof(sqe0));
    ASSERT_EQ(bf_blk_mq_sim_dispatch(sim, 0U, &sqe0), BF_STATUS_OK);
    ASSERT_EQ(sqe0.opcode, 0x02U); /* NVMe Read */
    ASSERT_EQ(sqe0.command_id, (uint16_t)tag0);
    ASSERT_EQ(sqe0.prp1, (uint64_t)(uintptr_t)page0);

    /* Dispatch from HWQ 1 -> translates to NVMe Write SQE with FUA */
    bf_nvme_sqe_t sqe1;
    memset(&sqe1, 0, sizeof(sqe1));
    ASSERT_EQ(bf_blk_mq_sim_dispatch(sim, 1U, &sqe1), BF_STATUS_OK);
    ASSERT_EQ(sqe1.opcode, 0x01U); /* NVMe Write */
    ASSERT_EQ(sqe1.command_id, (uint16_t)tag1);
    ASSERT_EQ(sqe1.control, 0x4000U); /* FUA bit */
    ASSERT_EQ(sqe1.prp1, (uint64_t)(uintptr_t)page1);

    /* Complete commands on controller and poll */
    bf_nvme_cqe_t cqe0;
    ASSERT_EQ(bf_nvme_sim_complete(sim, 0U, (uint16_t)tag0, &cqe0), BF_STATUS_OK);
    ASSERT_EQ(cqe0.command_id, (uint16_t)tag0);
    ASSERT_EQ(cqe0.status & 0x01U, 1U); /* Phase tag = 1 */

    bf_nvme_cqe_t polled_cqe;
    ASSERT_TRUE(bf_nvme_sim_poll_cqe(sim, 0U, &polled_cqe));
    ASSERT_EQ(polled_cqe.command_id, (uint16_t)tag0);

    /* Second poll should return false (queue drained) */
    ASSERT_FALSE(bf_nvme_sim_poll_cqe(sim, 0U, &polled_cqe));

    bf_blk_mq_sim_destroy(sim);
    bf_bio_destroy(bio0);
    bf_bio_destroy(bio1);
}

static void test_nvme_phase_tag_completion_and_wrap(void)
{
    bf_blk_mq_sim_t *sim = NULL;
    uint32_t qd = 4U; /* Small queue depth to easily test wrap-around */
    ASSERT_EQ(bf_blk_mq_sim_create(1U, 1U, qd, &sim), BF_STATUS_OK);

    uint8_t page[4096];

    /* Perform 2 * qd completions to test Phase tag inversion on wrap */
    for (uint32_t cycle = 0U; cycle < qd * 2U; cycle++) {
        bf_kernel_bio_t *bio = NULL;
        ASSERT_EQ(bf_bio_create(cycle * 8ULL, BF_REQ_OP_READ, 1U, &bio), BF_STATUS_OK);
        ASSERT_EQ(bf_bio_add_page(bio, page, 4096U, 0U), BF_STATUS_OK);

        uint32_t tag = 0U;
        ASSERT_EQ(bf_blk_mq_sim_submit(sim, 0U, bio, &tag), BF_STATUS_OK);

        bf_nvme_sqe_t sqe;
        ASSERT_EQ(bf_blk_mq_sim_dispatch(sim, 0U, &sqe), BF_STATUS_OK);

        bf_nvme_cqe_t cqe;
        ASSERT_EQ(bf_nvme_sim_complete(sim, 0U, (uint16_t)tag, &cqe), BF_STATUS_OK);

        /* For first 4 (cycle 0..3): Phase tag should be 1.
           For next 4 (cycle 4..7): Phase tag should be 0 (inverted). */
        uint8_t expected_phase = (cycle < qd) ? 1U : 0U;
        ASSERT_EQ((uint8_t)(cqe.status & 0x01U), expected_phase);

        bf_nvme_cqe_t polled;
        ASSERT_TRUE(bf_nvme_sim_poll_cqe(sim, 0U, &polled));
        ASSERT_EQ(polled.command_id, (uint16_t)tag);

        bf_bio_destroy(bio);
    }

    bf_blk_mq_sim_destroy(sim);
}

int main(void)
{
    TEST_SUITE_INIT("Linux Storage Internals (bio, blk-mq, NVMe)");

    RUN_TEST(test_kernel_struct_sizes_and_alignments);
    RUN_TEST(test_bio_scatter_gather_and_splitting);
    RUN_TEST(test_blk_mq_multiqueue_submission_and_dispatch);
    RUN_TEST(test_nvme_phase_tag_completion_and_wrap);

    TEST_SUITE_SUMMARY();
}
