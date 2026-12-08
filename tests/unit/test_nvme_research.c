/**
 * @file test_nvme_research.c
 * @brief Unit tests for NVMe 2.0 research track, BAR0 registers, PRP/SGL DMA, and driver emulation.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/nvme_research.h"
#include "test_framework.h"

static void test_nvme_bar0_and_capabilities(void)
{
    bf_nvme_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_ctrl_create(&ctrl), BF_STATUS_OK);
    ASSERT_TRUE(ctrl != NULL);

    bf_nvme_bar_t bar;
    ASSERT_EQ(bf_nvme_ctrl_read_bar(ctrl, &bar), BF_STATUS_OK);

    /* Verify Controller Capabilities */
    ASSERT_EQ((uint32_t)(bar.cap & 0xFFFFU), 64U);      /* MQES: 64 entries */
    ASSERT_EQ((uint32_t)((bar.cap >> 16U) & 1U), 1U);   /* CQS: Contiguous required */
    ASSERT_EQ((uint32_t)((bar.cap >> 32U) & 0xFU), 0U); /* MPSMIN: 4KB page size */

    /* Verify Version 2.0 */
    ASSERT_EQ(bar.vs, 0x00020000U);

    /* Verify Enable & Ready Status */
    ASSERT_EQ((bar.cc & 1U), 1U);
    ASSERT_EQ((bar.csts & 1U), 1U);

    /* Verify Admin Queue Attributes */
    ASSERT_EQ(bar.aqa & 0xFFFU, 31U);
    ASSERT_EQ((bar.aqa >> 16U) & 0xFFFU, 31U);

    bf_nvme_ctrl_destroy(ctrl);
    bf_nvme_ctrl_destroy(NULL);
}

static void test_nvme_admin_identify(void)
{
    bf_nvme_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_id_ctrl_t id_c;
    ASSERT_EQ(bf_nvme_ctrl_exec_identify_ctrl(ctrl, &id_c), BF_STATUS_OK);
    ASSERT_EQ(id_c.vid, 0x1B36U);
    /* Identify ASCII fields are space-padded and not NUL-terminated */
    ASSERT_TRUE(strnlen(id_c.mn, sizeof(id_c.mn)) > 0U);
    ASSERT_TRUE(strnlen(id_c.sn, sizeof(id_c.sn)) > 0U);
    ASSERT_EQ(id_c.mdts, 5U);
    ASSERT_EQ(id_c.nn, 1U);
    ASSERT_EQ((id_c.sqes & 0xFU), 6U); /* 2^6 = 64 bytes */
    ASSERT_EQ((id_c.cqes & 0xFU), 4U); /* 2^4 = 16 bytes */

    bf_nvme_id_ns_t id_ns;
    ASSERT_EQ(bf_nvme_ctrl_exec_identify_ns(ctrl, 1U, &id_ns), BF_STATUS_OK);
    ASSERT_EQ(id_ns.nsze, 131072ULL);
    ASSERT_EQ(id_ns.ncap, 131072ULL);
    ASSERT_EQ(id_ns.lbaf[0].ds, 9U);  /* 512 bytes */
    ASSERT_EQ(id_ns.lbaf[1].ds, 12U); /* 4096 bytes */

    /* Non-existent namespace */
    ASSERT_EQ(bf_nvme_ctrl_exec_identify_ns(ctrl, 2U, &id_ns), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_ctrl_exec_identify_ns(ctrl, 1U, NULL), BF_ERR_INVALID_ARG);

    bf_nvme_ctrl_destroy(ctrl);
}

static void test_nvme_io_queue_pair_lifecycle(void)
{
    bf_nvme_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_ctrl_create(&ctrl), BF_STATUS_OK);

    /* Valid I/O queue creation */
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 1U, 64U), BF_STATUS_OK);

    /* Duplicate queue */
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 1U, 64U), BF_ERR_BUSY);

    /* Invalid QID 0 (Admin queue reserved) or out of bounds */
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 0U, 64U), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 99U, 64U), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 2U, 0U), BF_ERR_INVALID_ARG);

    bf_nvme_ctrl_destroy(ctrl);
}

static void test_nvme_prp_translation_and_chains(void)
{
    uint64_t prp_list[64];
    uint64_t prp1 = 0ULL;
    uint64_t prp2 = 0ULL;
    size_t count = 0U;

    /* 1. Single Page (<= 4 KiB) */
    ASSERT_EQ(bf_nvme_build_prp(0x10000000ULL, 2048U, &prp1, &prp2, prp_list, 64U, &count),
              BF_STATUS_OK);
    ASSERT_EQ(prp1, 0x10000000ULL);
    ASSERT_EQ(prp2, 0ULL);
    ASSERT_EQ(count, 1U);

    /* 2. Dual Page (<= 8 KiB) */
    ASSERT_EQ(bf_nvme_build_prp(0x10000000ULL, 8192U, &prp1, &prp2, prp_list, 64U, &count),
              BF_STATUS_OK);
    ASSERT_EQ(prp1, 0x10000000ULL);
    ASSERT_EQ(prp2, 0x10001000ULL);
    ASSERT_EQ(count, 2U);

    /* 3. Multi-Page Chained List (> 8 KiB, e.g. 64 KiB = 16 pages) */
    ASSERT_EQ(bf_nvme_build_prp(0x10000000ULL, 65536U, &prp1, &prp2, prp_list, 64U, &count),
              BF_STATUS_OK);
    ASSERT_EQ(prp1, 0x10000000ULL);
    ASSERT_TRUE(prp2 != 0ULL);
    ASSERT_EQ(count, 16U);

    /* Verify all 15 chained entries in PRP list are consecutive 4KB physical pages */
    for (size_t i = 0; i < 15U; i++) {
        ASSERT_EQ(prp_list[i], 0x10001000ULL + (uint64_t)(i * 4096ULL));
    }

    /* Invalid arguments */
    ASSERT_EQ(bf_nvme_build_prp(0x10000000ULL, 0U, &prp1, &prp2, prp_list, 64U, &count),
              BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_build_prp(0x10000000ULL, 65536U, &prp1, &prp2, NULL, 64U, &count),
              BF_ERR_INVALID_ARG);
}

static void test_nvme_sgl_descriptor_chains(void)
{
    const uint64_t paddrs[4] = {0x20000000ULL, 0x30000000ULL, 0x40000000ULL, 0x50000000ULL};
    const size_t lengths[4] = {4096U, 8192U, 16384U, 32768U};
    bf_nvme_sgl_desc_t sgl[8];

    ASSERT_EQ(bf_nvme_build_sgl(paddrs, lengths, 4U, sgl, 8U), BF_STATUS_OK);

    for (size_t i = 0; i < 4U; i++) {
        ASSERT_EQ(sgl[i].addr, paddrs[i]);
        ASSERT_EQ(sgl[i].length, (uint32_t)lengths[i]);
        ASSERT_EQ((uint8_t)(sgl[i].type >> 4U), BF_NVME_SGL_TYPE_DATA_BLOCK);
    }

    /* Invalid arguments */
    ASSERT_EQ(bf_nvme_build_sgl(NULL, lengths, 4U, sgl, 8U), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_build_sgl(paddrs, NULL, 4U, sgl, 8U), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_build_sgl(paddrs, lengths, 0U, sgl, 8U), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_nvme_build_sgl(paddrs, lengths, 4U, sgl, 2U), BF_ERR_INVALID_ARG);
}

static void test_nvme_doorbell_batching(void)
{
    bf_nvme_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_ctrl_create(&ctrl), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 1U, 64U), BF_STATUS_OK);

    /* Ring SQ doorbell with a batch of 16 commands */
    ASSERT_EQ(bf_nvme_ctrl_ring_sq_doorbell(ctrl, 1U, 16U), BF_STATUS_OK);

    bf_nvme_bar_t bar;
    ASSERT_EQ(bf_nvme_ctrl_read_bar(ctrl, &bar), BF_STATUS_OK);
    /* SQ 1 Doorbell is at index 2*1 = 2 */
    ASSERT_EQ(bar.doorbells[2], 16U);

    /* Ring CQ doorbell acknowledging 16 commands */
    ASSERT_EQ(bf_nvme_ctrl_ring_cq_doorbell(ctrl, 1U, 16U), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_ctrl_read_bar(ctrl, &bar), BF_STATUS_OK);
    /* CQ 1 Doorbell is at index 2*1 + 1 = 3 */
    ASSERT_EQ(bar.doorbells[3], 16U);

    uint64_t sq_dbs = 0ULL;
    uint64_t cq_dbs = 0ULL;
    uint64_t batched_ios = 0ULL;
    bf_nvme_ctrl_get_doorbell_stats(ctrl, &sq_dbs, &cq_dbs, &batched_ios);
    ASSERT_EQ(sq_dbs, 1ULL);
    ASSERT_EQ(cq_dbs, 1ULL);
    ASSERT_EQ(batched_ios, 16ULL);

    bf_nvme_ctrl_destroy(ctrl);
}

static void test_nvme_phase_tag_polling_wrap(void)
{
    bf_nvme_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_ctrl_create(&ctrl), BF_STATUS_OK);

    /* Small queue depth of 8 to easily test wrap-around */
    uint16_t depth = 8U;
    ASSERT_EQ(bf_nvme_ctrl_create_io_qp(ctrl, 1U, depth), BF_STATUS_OK);

    /* Submit and poll 16 commands (2 full wraps) */
    for (uint16_t i = 0; i < depth * 2U; i++) {
        bf_nvme_sqe_t sqe;
        memset(&sqe, 0, sizeof(sqe));
        sqe.opcode = BF_NVME_NVM_CMD_WRITE;
        sqe.command_id = (uint16_t)(100U + i);
        sqe.nsid = 1U;
        sqe.slba = (uint64_t)(i * 8U);
        sqe.length = 7U; /* 8 blocks */

        ASSERT_EQ(bf_nvme_ctrl_submit_io(ctrl, 1U, &sqe), BF_STATUS_OK);

        bf_nvme_cqe_t cqe;
        ASSERT_TRUE(bf_nvme_ctrl_poll_cq(ctrl, 1U, &cqe));
        ASSERT_EQ(cqe.command_id, (uint16_t)(100U + i));

        /* Cycle 0..7: Phase tag = 1; Cycle 8..15: Phase tag = 0 (inverted) */
        uint8_t expected_phase = (i < depth) ? 1U : 0U;
        ASSERT_EQ((uint8_t)(cqe.status & 0x01U), expected_phase);
    }

    /* Polling an empty queue returns false */
    bf_nvme_cqe_t empty_cqe;
    ASSERT_FALSE(bf_nvme_ctrl_poll_cq(ctrl, 1U, &empty_cqe));

    bf_nvme_ctrl_destroy(ctrl);
}

int main(void)
{
    TEST_SUITE_INIT("NVMe 2.0 Research Track & Driver Emulation");

    RUN_TEST(test_nvme_bar0_and_capabilities);
    RUN_TEST(test_nvme_admin_identify);
    RUN_TEST(test_nvme_io_queue_pair_lifecycle);
    RUN_TEST(test_nvme_prp_translation_and_chains);
    RUN_TEST(test_nvme_sgl_descriptor_chains);
    RUN_TEST(test_nvme_doorbell_batching);
    RUN_TEST(test_nvme_phase_tag_polling_wrap);

    TEST_SUITE_SUMMARY();
}
