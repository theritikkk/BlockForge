/**
 * @file test_nvme_emulation.c
 * @brief Unit tests for NVMe Emulation, Multi-Namespace Routing, ZNS, and SMART Telemetry.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/nvme_emulation.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: Controller Lifecycle & Namespace Topology                          */
/* ========================================================================== */

static void test_emu_ctrl_lifecycle_and_topology(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);
    ASSERT_TRUE(ctrl != NULL);

    bf_nvme_ns_info_t info1;
    ASSERT_EQ(bf_nvme_emu_get_ns_info(ctrl, BF_NVME_NSID_CONV, &info1), BF_STATUS_OK);
    ASSERT_EQ(info1.nsid, BF_NVME_NSID_CONV);
    ASSERT_EQ(info1.type, BF_NVME_NS_TYPE_CONVENTIONAL);
    ASSERT_EQ(info1.lba_size, 4096U);
    ASSERT_EQ(info1.total_lbas, 8192ULL);
    ASSERT_EQ(info1.capacity_bytes, 8192ULL * 4096ULL);

    bf_nvme_ns_info_t info2;
    ASSERT_EQ(bf_nvme_emu_get_ns_info(ctrl, BF_NVME_NSID_ZNS, &info2), BF_STATUS_OK);
    ASSERT_EQ(info2.nsid, BF_NVME_NSID_ZNS);
    ASSERT_EQ(info2.type, BF_NVME_NS_TYPE_ZONED);
    ASSERT_EQ(info2.zone_count, 16U);
    ASSERT_EQ(info2.zone_size_lbas, 2048ULL);
    ASSERT_EQ(info2.zone_cap_lbas, 2048ULL);
    ASSERT_EQ(info2.max_open_zones, 4U);
    ASSERT_EQ(info2.max_active_zones, 8U);

    /* Query non-existent NSID */
    bf_nvme_ns_info_t info3;
    ASSERT_EQ(bf_nvme_emu_get_ns_info(ctrl, 99, &info3), BF_ERR_NOT_FOUND);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 2: Conventional Block Namespace I/O                                   */
/* ========================================================================== */

static void test_emu_conventional_ns_io(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    uint8_t write_buf[4096];
    uint8_t read_buf[4096];

    for (size_t i = 0; i < sizeof(write_buf); ++i) {
        write_buf[i] = (uint8_t)(i ^ 0x5C);
    }
    memset(read_buf, 0, sizeof(read_buf));

    /* Write to LBA 42 on conventional NSID 1 */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_CONV, 42, 1, write_buf), BF_STATUS_OK);

    /* Read back from LBA 42 */
    ASSERT_EQ(bf_nvme_emu_read(ctrl, BF_NVME_NSID_CONV, 42, 1, read_buf), BF_STATUS_OK);
    ASSERT_EQ(memcmp(write_buf, read_buf, sizeof(write_buf)), 0);

    /* Boundary checks */
    ASSERT_EQ(bf_nvme_emu_read(ctrl, BF_NVME_NSID_CONV, 8192, 1, read_buf), BF_ERR_OUT_OF_BOUNDS);
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_CONV, 8190, 5, write_buf), BF_ERR_OUT_OF_BOUNDS);

    /* Flush */
    ASSERT_EQ(bf_nvme_emu_flush(ctrl, BF_NVME_NSID_CONV), BF_STATUS_OK);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 3: SMART / Health Information Telemetry Log                           */
/* ========================================================================== */

static void test_emu_smart_log_telemetry(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_smart_log_t log;
    ASSERT_EQ(bf_nvme_emu_get_smart_log(ctrl, &log), BF_STATUS_OK);

    ASSERT_EQ(log.avail_spare, 100U);
    ASSERT_EQ(log.spare_thresh, 10U);
    ASSERT_EQ(log.percent_used, 0U);

    /* Perform writes and reads to verify command counting */
    uint8_t buf[4096];
    memset(buf, 0x11, sizeof(buf));

    for (int i = 0; i < 10; ++i) {
        ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_CONV, (uint64_t)i, 1, buf), BF_STATUS_OK);
    }
    for (int i = 0; i < 5; ++i) {
        ASSERT_EQ(bf_nvme_emu_read(ctrl, BF_NVME_NSID_CONV, (uint64_t)i, 1, buf), BF_STATUS_OK);
    }

    ASSERT_EQ(bf_nvme_emu_get_smart_log(ctrl, &log), BF_STATUS_OK);
    uint64_t host_writes = (uint64_t)log.host_writes[0];
    uint64_t host_reads = (uint64_t)log.host_reads[0];

    ASSERT_EQ(host_writes, 10ULL);
    ASSERT_EQ(host_reads, 5ULL);

    /* Test artificial telemetry injection */
    bf_nvme_emu_inject_telemetry(ctrl, 335, 45, 80, BF_NVME_SMART_CRIT_TEMP_ALERT);
    ASSERT_EQ(bf_nvme_emu_get_smart_log(ctrl, &log), BF_STATUS_OK);
    ASSERT_EQ(log.percent_used, 45U);
    ASSERT_EQ(log.avail_spare, 80U);
    ASSERT_EQ((log.critical_warning & BF_NVME_SMART_CRIT_TEMP_ALERT), BF_NVME_SMART_CRIT_TEMP_ALERT);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 4: ZNS Zone State Machine Transitions                                 */
/* ========================================================================== */

static void test_emu_zns_zone_state_machine(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    bf_nvme_zns_desc_t descs[4];
    size_t count = 0;

    /* 1. Zone 0 starts EMPTY */
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, descs, 4, &count), BF_STATUS_OK);
    ASSERT_TRUE(count > 0);
    ASSERT_EQ(descs[0].zs, (uint8_t)BF_ZONE_STATE_EMPTY);
    ASSERT_EQ(descs[0].wp, 0ULL);
    ASSERT_EQ(descs[0].zslba, 0ULL);

    /* 2. Write 1 block to WP (0) -> Transitions to IMP_OPEN */
    uint8_t buf[4096];
    memset(buf, 0xEE, sizeof(buf));
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 0, 1, buf), BF_STATUS_OK);

    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, descs, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(descs[0].zs, (uint8_t)BF_ZONE_STATE_IMP_OPEN);
    ASSERT_EQ(descs[0].wp, 1ULL);

    /* 3. Close Zone 0 */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 0,
                                         BF_NVME_ZONE_ACTION_CLOSE), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, descs, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(descs[0].zs, (uint8_t)BF_ZONE_STATE_CLOSED);
    ASSERT_EQ(descs[0].wp, 1ULL); /* WP preserved */

    /* 4. Finish Zone 0 -> Transitions to FULL */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 0,
                                         BF_NVME_ZONE_ACTION_FINISH), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, descs, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(descs[0].zs, (uint8_t)BF_ZONE_STATE_FULL);
    ASSERT_EQ(descs[0].wp, 2048ULL);

    /* 5. Cannot write to FULL zone (Zone 0 LBA 0 fails with BF_ERR_IO) */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 0, 1, buf), BF_ERR_IO);

    /* 6. Reset Zone 0 -> Returns to EMPTY and WP = 0 */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 0,
                                         BF_NVME_ZONE_ACTION_RESET), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, descs, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(descs[0].zs, (uint8_t)BF_ZONE_STATE_EMPTY);
    ASSERT_EQ(descs[0].wp, 0ULL);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 5: ZNS Sequential Write Enforcement                                   */
/* ========================================================================== */

static void test_emu_zns_sequential_write_enforcement(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    uint8_t buf[8192];
    memset(buf, 0xCC, sizeof(buf));

    /* Attempt out-of-order write to SLBA 10 while WP is 0 -> MUST FAIL */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 10, 1, buf), BF_ERR_IO);

    /* Sequential write to WP (0) -> MUST SUCCEED */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 0, 1, buf), BF_STATUS_OK);

    /* Attempt to overwrite LBA 0 again -> MUST FAIL (WP is now 1) */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 0, 1, buf), BF_ERR_IO);

    /* Sequential write to WP (1) -> MUST SUCCEED */
    ASSERT_EQ(bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, 1, 2, buf), BF_STATUS_OK);

    /* Verify WP is now 3 */
    bf_nvme_zns_desc_t desc;
    size_t count = 0;
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0,
                                       BF_NVME_ZONE_REPORT_ALL, &desc, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(desc.wp, 3ULL);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 6: ZNS Zone Management Send & Resource Limits                         */
/* ========================================================================== */

static void test_emu_zns_zone_mgmt_send(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    /* Explicitly open Zone 1 (ZSLBA = 2048) */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 2048,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_STATUS_OK);

    bf_nvme_zns_desc_t desc;
    size_t count = 0;
    ASSERT_EQ(bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 2048,
                                       BF_NVME_ZONE_REPORT_ALL, &desc, 1, &count), BF_STATUS_OK);
    ASSERT_EQ(desc.zs, (uint8_t)BF_ZONE_STATE_EXP_OPEN);

    /* Open zones 2, 3, 4 (reaches max_open = 4) */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 4096,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 6144,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_STATUS_OK);
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 8192,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_STATUS_OK);

    /* Attempting to open 5th zone must fail due to max_open_zones = 4 */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 10240,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_ERR_IO);

    /* Close Zone 1 to free an open resource */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 2048,
                                         BF_NVME_ZONE_ACTION_CLOSE), BF_STATUS_OK);

    /* Now opening 5th zone succeeds */
    ASSERT_EQ(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 10240,
                                         BF_NVME_ZONE_ACTION_OPEN), BF_STATUS_OK);

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test 7: Multi-Threaded Concurrency Across Namespaces                       */
/* ========================================================================== */

typedef struct thread_arg {
    bf_nvme_emu_ctrl_t *ctrl;
    uint32_t            nsid;
    uint64_t            base_lba;
    uint32_t            ops;
} thread_arg_t;

static void *worker_thread(void *arg)
{
    thread_arg_t *ta = (thread_arg_t *)arg;
    uint8_t buf[4096];
    memset(buf, 0x77, sizeof(buf));

    for (uint32_t i = 0; i < ta->ops; ++i) {
        uint64_t lba = ta->base_lba + i;
        bf_status_t st = bf_nvme_emu_write(ta->ctrl, ta->nsid, lba, 1, buf);
        if (st != BF_STATUS_OK) {
            return (void *)(intptr_t)st;
        }
        st = bf_nvme_emu_read(ta->ctrl, ta->nsid, lba, 1, buf);
        if (st != BF_STATUS_OK) {
            return (void *)(intptr_t)st;
        }
    }
    return (void *)(intptr_t)BF_STATUS_OK;
}

static void test_emu_multithreaded_concurrency(void)
{
    bf_nvme_emu_ctrl_t *ctrl = NULL;
    ASSERT_EQ(bf_nvme_emu_ctrl_create(&ctrl), BF_STATUS_OK);

    pthread_t threads[4];
    thread_arg_t args[4];

    /* 2 threads on Conventional NSID 1 */
    args[0] = (thread_arg_t){ .ctrl = ctrl, .nsid = BF_NVME_NSID_CONV, .base_lba = 0, .ops = 100 };
    args[1] = (thread_arg_t){ .ctrl = ctrl, .nsid = BF_NVME_NSID_CONV, .base_lba = 1000, .ops = 100 };

    /* 2 threads on ZNS NSID 2 (Zone 0 starting at 0, Zone 1 starting at 2048) */
    args[2] = (thread_arg_t){ .ctrl = ctrl, .nsid = BF_NVME_NSID_ZNS, .base_lba = 0, .ops = 100 };
    args[3] = (thread_arg_t){ .ctrl = ctrl, .nsid = BF_NVME_NSID_ZNS, .base_lba = 2048, .ops = 100 };

    for (int i = 0; i < 4; ++i) {
        ASSERT_EQ(pthread_create(&threads[i], NULL, worker_thread, &args[i]), 0);
    }

    for (int i = 0; i < 4; ++i) {
        void *ret = NULL;
        pthread_join(threads[i], &ret);
        ASSERT_EQ((int)(intptr_t)ret, BF_STATUS_OK);
    }

    bf_nvme_emu_ctrl_destroy(ctrl);
}

/* ========================================================================== */
/* Test Suite Entry Point                                                     */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("NVMe Virtual Controller, Multi-Namespace & ZNS Emulation");

    RUN_TEST(test_emu_ctrl_lifecycle_and_topology);
    RUN_TEST(test_emu_conventional_ns_io);
    RUN_TEST(test_emu_smart_log_telemetry);
    RUN_TEST(test_emu_zns_zone_state_machine);
    RUN_TEST(test_emu_zns_sequential_write_enforcement);
    RUN_TEST(test_emu_zns_zone_mgmt_send);
    RUN_TEST(test_emu_multithreaded_concurrency);

    TEST_SUITE_SUMMARY();
}
