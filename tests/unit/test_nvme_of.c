/**
 * @file test_nvme_of.c
 * @brief Unit test suite for NVMe-over-Fabrics (NVMe-oF / TCP) Network Subsystem.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"
#include "blockforge/nvme_emulation.h"
#include "blockforge/nvme_of.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: PDU Structure Sizes, Header Layouts, and Static Assertions         */
/* ========================================================================== */

static void test_pdu_structures_and_sizes(void)
{
    ASSERT_EQ(sizeof(bf_nvme_of_pdu_hdr_t), 8U);
    ASSERT_EQ(sizeof(bf_nvme_of_ic_req_pdu_t), 128U);
    ASSERT_EQ(sizeof(bf_nvme_of_ic_resp_pdu_t), 128U);
    ASSERT_EQ(sizeof(bf_nvme_of_capsule_cmd_pdu_t), 72U);
    ASSERT_EQ(sizeof(bf_nvme_of_capsule_resp_pdu_t), 24U);
    ASSERT_EQ(sizeof(bf_nvme_of_c2h_data_pdu_t), 24U);

    bf_nvme_of_capsule_cmd_pdu_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_CAPSULE_CMD;
    cmd.hdr.hlen = sizeof(bf_nvme_of_capsule_cmd_pdu_t);
    cmd.hdr.pdo = sizeof(bf_nvme_of_capsule_cmd_pdu_t);
    cmd.hdr.plen = sizeof(bf_nvme_of_capsule_cmd_pdu_t) + 4096U;

    ASSERT_EQ(cmd.hdr.pdu_type, 0x04U);
    ASSERT_EQ(cmd.hdr.hlen, 72U);
    ASSERT_EQ(cmd.hdr.pdo, 72U);
    ASSERT_EQ(cmd.hdr.plen, 4168U);
}

/* ========================================================================== */
/* Test 2: Connection Lifecycle & ICReq / ICResp Handshake                     */
/* ========================================================================== */

static void test_connection_handshake(void)
{
    bf_nvme_of_target_t *target = NULL;
    ASSERT_EQ(bf_nvme_of_target_create(&target, "127.0.0.1", 0), BF_STATUS_OK);
    ASSERT_TRUE(target != NULL);

    bf_nvme_of_mock_channel_t *mock_chan = NULL;
    ASSERT_EQ(bf_nvme_of_mock_channel_create(&mock_chan), BF_STATUS_OK);
    ASSERT_TRUE(mock_chan != NULL);

    ASSERT_EQ(bf_nvme_of_target_attach_mock(target, mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_start(target), BF_STATUS_OK);

    bf_nvme_of_initiator_t *init = NULL;
    ASSERT_EQ(bf_nvme_of_initiator_connect_mock(&init, mock_chan), BF_STATUS_OK);
    ASSERT_TRUE(init != NULL);

    bf_nvme_of_stats_t stats;
    ASSERT_EQ(bf_nvme_of_initiator_get_stats(init, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.cmds_sent, 0ULL);
    ASSERT_EQ(stats.cpls_reaped, 0ULL);

    bf_nvme_of_initiator_disconnect(init);
    ASSERT_EQ(bf_nvme_of_target_stop(target), BF_STATUS_OK);
    bf_nvme_of_target_destroy(target);
    bf_nvme_of_mock_channel_destroy(mock_chan);
}

/* ========================================================================== */
/* Test 3: Remote In-Capsule Write over Fabric                                */
/* ========================================================================== */

static void test_remote_block_write_in_capsule(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_of_target_t *target = NULL;
    ASSERT_EQ(bf_nvme_of_target_create(&target, "127.0.0.1", 0), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_bind_ctrl(target, ctrl), BF_STATUS_OK);

    bf_nvme_of_mock_channel_t *mock_chan = NULL;
    ASSERT_EQ(bf_nvme_of_mock_channel_create(&mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_attach_mock(target, mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_start(target), BF_STATUS_OK);

    bf_nvme_of_initiator_t *init = NULL;
    ASSERT_EQ(bf_nvme_of_initiator_connect_mock(&init, mock_chan), BF_STATUS_OK);

    uint8_t write_pattern[4096];
    memset(write_pattern, 0xA5, sizeof(write_pattern));

    /* Write 1 block to NSID 1 at SLBA 0 */
    ASSERT_EQ(bf_nvme_of_initiator_write_blocks(init, 1, 0, 1, write_pattern), BF_STATUS_OK);

    /* Verify directly on controller */
    uint8_t read_verify[4096];
    memset(read_verify, 0, sizeof(read_verify));
    ASSERT_EQ(bf_nvme_emu_read(ctrl, 1, 0, 1, read_verify), BF_STATUS_OK);
    ASSERT_EQ(memcmp(write_pattern, read_verify, sizeof(write_pattern)), 0);

    bf_nvme_of_stats_t stats;
    ASSERT_EQ(bf_nvme_of_initiator_get_stats(init, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.cmds_sent, 1ULL);
    ASSERT_EQ(stats.cpls_reaped, 1ULL);
    ASSERT_EQ(stats.bytes_written, 4096ULL);

    bf_nvme_of_initiator_disconnect(init);
    ASSERT_EQ(bf_nvme_of_target_stop(target), BF_STATUS_OK);
    bf_nvme_of_target_destroy(target);
    bf_nvme_of_mock_channel_destroy(mock_chan);
    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 4: Remote Read with C2HData PDU over Fabric                           */
/* ========================================================================== */

static void test_remote_block_read_c2h(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    /* Pre-populate controller at SLBA 4 with 2 blocks (8192 bytes) */
    uint8_t raw_data[8192];
    for (size_t i = 0; i < sizeof(raw_data); i++) {
        raw_data[i] = (uint8_t)(i & 0xFF);
    }
    ASSERT_EQ(bf_nvme_emu_write(ctrl, 1, 4, 2, raw_data), BF_STATUS_OK);

    bf_nvme_of_target_t *target = NULL;
    ASSERT_EQ(bf_nvme_of_target_create(&target, "127.0.0.1", 0), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_bind_ctrl(target, ctrl), BF_STATUS_OK);

    bf_nvme_of_mock_channel_t *mock_chan = NULL;
    ASSERT_EQ(bf_nvme_of_mock_channel_create(&mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_attach_mock(target, mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_start(target), BF_STATUS_OK);

    bf_nvme_of_initiator_t *init = NULL;
    ASSERT_EQ(bf_nvme_of_initiator_connect_mock(&init, mock_chan), BF_STATUS_OK);

    uint8_t recv_buf[8192];
    memset(recv_buf, 0, sizeof(recv_buf));
    ASSERT_EQ(bf_nvme_of_initiator_read_blocks(init, 1, 4, 2, recv_buf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(raw_data, recv_buf, sizeof(raw_data)), 0);

    bf_nvme_of_stats_t stats;
    ASSERT_EQ(bf_nvme_of_initiator_get_stats(init, &stats), BF_STATUS_OK);
    ASSERT_EQ(stats.cmds_sent, 1ULL);
    ASSERT_EQ(stats.cpls_reaped, 1ULL);
    ASSERT_EQ(stats.bytes_read, 8192ULL);

    bf_nvme_of_initiator_disconnect(init);
    ASSERT_EQ(bf_nvme_of_target_stop(target), BF_STATUS_OK);
    bf_nvme_of_target_destroy(target);
    bf_nvme_of_mock_channel_destroy(mock_chan);
    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 5: Zoned Namespaces (ZNS) Sequential Write Pointer Enforcement        */
/* ========================================================================== */

static void test_zns_sequential_write_over_fabric(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_of_target_t *target = NULL;
    ASSERT_EQ(bf_nvme_of_target_create(&target, "127.0.0.1", 0), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_bind_ctrl(target, ctrl), BF_STATUS_OK);

    bf_nvme_of_mock_channel_t *mock_chan = NULL;
    ASSERT_EQ(bf_nvme_of_mock_channel_create(&mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_attach_mock(target, mock_chan), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_start(target), BF_STATUS_OK);

    bf_nvme_of_initiator_t *init = NULL;
    ASSERT_EQ(bf_nvme_of_initiator_connect_mock(&init, mock_chan), BF_STATUS_OK);

    uint8_t block[4096];
    memset(block, 0x3C, sizeof(block));

    /* Write 1: Valid sequential write to Zone 0 write pointer (SLBA 0) */
    ASSERT_EQ(bf_nvme_of_initiator_write_blocks(init, BF_NVME_NSID_ZNS, 0, 1, block), BF_STATUS_OK);

    /* Write 2: Valid sequential write to advanced write pointer (SLBA 1) */
    ASSERT_EQ(bf_nvme_of_initiator_write_blocks(init, BF_NVME_NSID_ZNS, 1, 1, block), BF_STATUS_OK);

    /* Write 3: Out-of-order write attempt at SLBA 10 -> MUST fail with BF_ERR_IO */
    ASSERT_EQ(bf_nvme_of_initiator_write_blocks(init, BF_NVME_NSID_ZNS, 10, 1, block), BF_ERR_IO);

    bf_nvme_of_initiator_disconnect(init);
    ASSERT_EQ(bf_nvme_of_target_stop(target), BF_STATUS_OK);
    bf_nvme_of_target_destroy(target);
    bf_nvme_of_mock_channel_destroy(mock_chan);
    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 6: Multi-Client Concurrency Under ThreadSanitizer                     */
/* ========================================================================== */

#define NUM_CONCURRENT_CLIENTS 4
#define OPS_PER_CLIENT         20

typedef struct client_thread_arg {
    bf_nvme_of_mock_channel_t *mock_chan;
    uint32_t                   client_id;
    bool                       success;
} client_thread_arg_t;

static void *client_worker_fn(void *arg)
{
    client_thread_arg_t *carg = (client_thread_arg_t *)arg;
    bf_nvme_of_initiator_t *init = NULL;

    if (bf_nvme_of_initiator_connect_mock(&init, carg->mock_chan) != BF_STATUS_OK) {
        carg->success = false;
        return NULL;
    }

    uint8_t buf[4096];
    uint8_t verify_buf[4096];

    for (uint32_t op = 0; op < OPS_PER_CLIENT; op++) {
        uint64_t slba = (uint64_t)(carg->client_id * OPS_PER_CLIENT + op);
        memset(buf, (int)(carg->client_id * 10 + op), sizeof(buf));

        if (bf_nvme_of_initiator_write_blocks(init, 1, slba, 1, buf) != BF_STATUS_OK) {
            carg->success = false;
            bf_nvme_of_initiator_disconnect(init);
            return NULL;
        }

        memset(verify_buf, 0, sizeof(verify_buf));
        if (bf_nvme_of_initiator_read_blocks(init, 1, slba, 1, verify_buf) != BF_STATUS_OK) {
            carg->success = false;
            bf_nvme_of_initiator_disconnect(init);
            return NULL;
        }

        if (memcmp(buf, verify_buf, sizeof(buf)) != 0) {
            carg->success = false;
            bf_nvme_of_initiator_disconnect(init);
            return NULL;
        }
    }

    bf_nvme_of_initiator_disconnect(init);
    carg->success = true;
    return NULL;
}

static void test_multi_client_concurrency_tsan(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_of_target_t *target = NULL;
    ASSERT_EQ(bf_nvme_of_target_create(&target, "127.0.0.1", 0), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_of_target_bind_ctrl(target, ctrl), BF_STATUS_OK);

    bf_nvme_of_mock_channel_t *channels[NUM_CONCURRENT_CLIENTS];
    client_thread_arg_t args[NUM_CONCURRENT_CLIENTS];
    pthread_t threads[NUM_CONCURRENT_CLIENTS];

    for (uint32_t i = 0; i < NUM_CONCURRENT_CLIENTS; i++) {
        ASSERT_EQ(bf_nvme_of_mock_channel_create(&channels[i]), BF_STATUS_OK);
        ASSERT_EQ(bf_nvme_of_target_attach_mock(target, channels[i]), BF_STATUS_OK);
        args[i].mock_chan = channels[i];
        args[i].client_id = i;
        args[i].success = false;
    }

    ASSERT_EQ(bf_nvme_of_target_start(target), BF_STATUS_OK);

    for (uint32_t i = 0; i < NUM_CONCURRENT_CLIENTS; i++) {
        pthread_create(&threads[i], NULL, client_worker_fn, &args[i]);
    }

    for (uint32_t i = 0; i < NUM_CONCURRENT_CLIENTS; i++) {
        pthread_join(threads[i], NULL);
        ASSERT_TRUE(args[i].success);
    }

    ASSERT_EQ(bf_nvme_of_target_stop(target), BF_STATUS_OK);
    bf_nvme_of_target_destroy(target);

    for (uint32_t i = 0; i < NUM_CONCURRENT_CLIENTS; i++) {
        bf_nvme_of_mock_channel_destroy(channels[i]);
    }

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Main Runner                                                                */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("NVMe-over-Fabrics (NVMe-oF / TCP) Network Storage Subsystem");

    RUN_TEST(test_pdu_structures_and_sizes);
    RUN_TEST(test_connection_handshake);
    RUN_TEST(test_remote_block_write_in_capsule);
    RUN_TEST(test_remote_block_read_c2h);
    RUN_TEST(test_zns_sequential_write_over_fabric);
    RUN_TEST(test_multi_client_concurrency_tsan);

    TEST_SUITE_SUMMARY();
}
