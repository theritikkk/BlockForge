/**
 * @file test_kernel_client.c
 * @brief Unit tests for BlockForge kernel ABI, client interface, and emulation engine.
 */

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/kernel_abi.h"
#include "blockforge/kernel_client.h"
#include "test_framework.h"

static void test_kernel_abi_sizes_and_layout(void)
{
    /* Enforce strict struct sizing for cross-compiler ABI parity */
    ASSERT_EQ(sizeof(bf_ioctl_version_t), 56ULL);
    ASSERT_EQ(sizeof(bf_ioctl_status_t), 48ULL);
    ASSERT_EQ(sizeof(bf_ioctl_cmd_t), 48ULL);
    ASSERT_EQ(sizeof(bf_ioctl_ring_cfg_t), 24ULL);

    /* Enforce exact struct field alignment offsets */
    ASSERT_EQ(offsetof(bf_ioctl_version_t, major), 0ULL);
    ASSERT_EQ(offsetof(bf_ioctl_version_t, minor), 4ULL);
    ASSERT_EQ(offsetof(bf_ioctl_version_t, patch), 8ULL);
    ASSERT_EQ(offsetof(bf_ioctl_version_t, abi_revision), 12ULL);
    ASSERT_EQ(offsetof(bf_ioctl_version_t, capabilities), 16ULL);
    ASSERT_EQ(offsetof(bf_ioctl_version_t, driver_name), 24ULL);

    ASSERT_EQ(offsetof(bf_ioctl_status_t, state), 0ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, active_clients), 4ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, total_commands), 8ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, total_bytes), 16ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, uptime_seconds), 24ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, kernel_mem_bytes), 32ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, debug_level), 40ULL);
    ASSERT_EQ(offsetof(bf_ioctl_status_t, reserved), 44ULL);

    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, cmd_type), 0ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, flags), 4ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, lba), 8ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, num_blocks), 16ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, block_size), 20ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, user_buffer), 24ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, status), 32ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, reserved), 36ULL);
    ASSERT_EQ(offsetof(bf_ioctl_cmd_t, latency_ns), 40ULL);

    ASSERT_EQ(offsetof(bf_ioctl_ring_cfg_t, ring_entries), 0ULL);
    ASSERT_EQ(offsetof(bf_ioctl_ring_cfg_t, flags), 4ULL);
    ASSERT_EQ(offsetof(bf_ioctl_ring_cfg_t, sq_ring_addr), 8ULL);
    ASSERT_EQ(offsetof(bf_ioctl_ring_cfg_t, cq_ring_addr), 16ULL);
}

static void test_kernel_client_lifecycle_and_version(void)
{
    /* Null argument validation */
    ASSERT_EQ(bf_kernel_client_open(NULL), BF_ERR_INVALID_ARG);

    bf_kernel_client_t *client = NULL;
    ASSERT_EQ(bf_kernel_client_open(&client), BF_STATUS_OK);
    ASSERT_TRUE(client != NULL);

    /* Test version query */
    ASSERT_EQ(bf_kernel_client_get_version(NULL, NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_kernel_client_get_version(client, NULL), BF_ERR_INVALID_ARG);

    bf_ioctl_version_t ver;
    ASSERT_EQ(bf_kernel_client_get_version(client, &ver), BF_STATUS_OK);
    ASSERT_EQ(ver.major, BF_KMOD_VERSION_MAJOR);
    ASSERT_EQ(ver.minor, BF_KMOD_VERSION_MINOR);
    ASSERT_EQ(ver.patch, BF_KMOD_VERSION_PATCH);
    ASSERT_EQ(ver.abi_revision, BF_KMOD_ABI_REVISION);
    ASSERT_TRUE((ver.capabilities & BF_CAP_DIRECT_IO) != 0ULL);
    ASSERT_TRUE((ver.capabilities & BF_CAP_BLK_MQ) != 0ULL);
    ASSERT_TRUE((ver.capabilities & BF_CAP_NVME_PRP) != 0ULL);
    ASSERT_TRUE((ver.capabilities & BF_CAP_RING_BUFFER) != 0ULL);
    ASSERT_TRUE(strlen(ver.driver_name) > 0U);

    ASSERT_EQ(bf_kernel_client_close(client), BF_STATUS_OK);
    ASSERT_EQ(bf_kernel_client_close(NULL), BF_STATUS_OK);
}

static void test_kernel_client_status_and_reset(void)
{
    bf_kernel_client_t *client = NULL;
    ASSERT_EQ(bf_kernel_client_open(&client), BF_STATUS_OK);

    ASSERT_EQ(bf_kernel_client_reset_stats(client), BF_STATUS_OK);

    bf_ioctl_status_t st;
    ASSERT_EQ(bf_kernel_client_get_status(client, &st), BF_STATUS_OK);
    ASSERT_EQ(st.total_commands, 0ULL);
    ASSERT_EQ(st.total_bytes, 0ULL);
    ASSERT_TRUE(st.active_clients >= 1U);
    ASSERT_TRUE(st.kernel_mem_bytes > 0ULL);

    ASSERT_EQ(bf_kernel_client_close(client), BF_STATUS_OK);
}

static void test_kernel_client_submit_commands(void)
{
    bf_kernel_client_t *client = NULL;
    ASSERT_EQ(bf_kernel_client_open(&client), BF_STATUS_OK);
    ASSERT_EQ(bf_kernel_client_reset_stats(client), BF_STATUS_OK);

    /* 1. Ping command */
    bf_ioctl_cmd_t ping_cmd;
    memset(&ping_cmd, 0, sizeof(ping_cmd));
    ping_cmd.cmd_type = BF_CMD_TYPE_PING;
    ping_cmd.num_blocks = 1U;
    ping_cmd.block_size = 4096U;

    ASSERT_EQ(bf_kernel_client_submit_cmd(client, &ping_cmd), BF_STATUS_OK);
    ASSERT_EQ(ping_cmd.status, 0);
    ASSERT_TRUE(ping_cmd.latency_ns > 0ULL);

    /* 2. Sync command */
    bf_ioctl_cmd_t sync_cmd;
    memset(&sync_cmd, 0, sizeof(sync_cmd));
    sync_cmd.cmd_type = BF_CMD_TYPE_SYNC;
    sync_cmd.num_blocks = 4U;
    sync_cmd.block_size = 4096U;

    ASSERT_EQ(bf_kernel_client_submit_cmd(client, &sync_cmd), BF_STATUS_OK);
    ASSERT_EQ(sync_cmd.status, 0);

    /* 3. Barrier command */
    bf_ioctl_cmd_t bar_cmd;
    memset(&bar_cmd, 0, sizeof(bar_cmd));
    bar_cmd.cmd_type = BF_CMD_TYPE_BARRIER;
    bar_cmd.num_blocks = 2U;
    bar_cmd.block_size = 4096U;

    ASSERT_EQ(bf_kernel_client_submit_cmd(client, &bar_cmd), BF_STATUS_OK);
    ASSERT_EQ(bar_cmd.status, 0);

    /* 4. Invalid opcode */
    bf_ioctl_cmd_t bad_cmd;
    memset(&bad_cmd, 0, sizeof(bad_cmd));
    bad_cmd.cmd_type = 9999U;
    ASSERT_EQ(bf_kernel_client_submit_cmd(client, &bad_cmd), BF_ERR_INVALID_ARG);

    /* Verify telemetry counters incremented correctly */
    bf_ioctl_status_t st;
    ASSERT_EQ(bf_kernel_client_get_status(client, &st), BF_STATUS_OK);
    ASSERT_EQ(st.total_commands, 3ULL);
    ASSERT_EQ(st.total_bytes, (1ULL * 4096ULL) + (4ULL * 4096ULL) + (2ULL * 4096ULL));

    /* Reset and verify zeroed */
    ASSERT_EQ(bf_kernel_client_reset_stats(client), BF_STATUS_OK);
    ASSERT_EQ(bf_kernel_client_get_status(client, &st), BF_STATUS_OK);
    ASSERT_EQ(st.total_commands, 0ULL);
    ASSERT_EQ(st.total_bytes, 0ULL);

    ASSERT_EQ(bf_kernel_client_close(client), BF_STATUS_OK);
}

static void test_kernel_client_sysfs_read_write(void)
{
    bf_kernel_client_t *client = NULL;
    ASSERT_EQ(bf_kernel_client_open(&client), BF_STATUS_OK);

    char buf[128];

    /* Test read version */
    ASSERT_EQ(bf_kernel_client_read_sysfs(client, "version", buf, sizeof(buf)), BF_STATUS_OK);
    ASSERT_TRUE(strstr(buf, "1.0.0") != NULL);

    /* Test read status */
    ASSERT_EQ(bf_kernel_client_read_sysfs(client, "status", buf, sizeof(buf)), BF_STATUS_OK);
    ASSERT_TRUE(strstr(buf, "active") != NULL || strstr(buf, "idle") != NULL);

    /* Test read commands_total */
    ASSERT_EQ(bf_kernel_client_read_sysfs(client, "commands_total", buf, sizeof(buf)),
              BF_STATUS_OK);
    ASSERT_TRUE(strlen(buf) > 0U);

    /* Test read unknown attribute */
    ASSERT_EQ(bf_kernel_client_read_sysfs(client, "invalid_nonexistent", buf, sizeof(buf)),
              BF_ERR_NOT_FOUND);

    /* Test write debug_level */
    ASSERT_EQ(bf_kernel_client_write_sysfs(client, "debug_level", "5"), BF_STATUS_OK);
    ASSERT_EQ(bf_kernel_client_read_sysfs(client, "debug_level", buf, sizeof(buf)), BF_STATUS_OK);
    ASSERT_TRUE(strstr(buf, "5") != NULL);

    /* Test write invalid value to debug_level */
    ASSERT_EQ(bf_kernel_client_write_sysfs(client, "debug_level", "invalid_non_numeric"),
              BF_ERR_INVALID_ARG);

    /* Test write to read-only attribute */
    ASSERT_EQ(bf_kernel_client_write_sysfs(client, "version", "2.0.0"), BF_ERR_UNSUPPORTED);

    ASSERT_EQ(bf_kernel_client_close(client), BF_STATUS_OK);
}

static void test_kernel_client_register_ring(void)
{
    bf_kernel_client_t *client = NULL;
    ASSERT_EQ(bf_kernel_client_open(&client), BF_STATUS_OK);

    /* Valid power-of-two ring config */
    bf_ioctl_ring_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ring_entries = 128U;
    cfg.flags = 0U;
    cfg.sq_ring_addr = 0x7fff1000ULL;
    cfg.cq_ring_addr = 0x7fff2000ULL;

    ASSERT_EQ(bf_kernel_client_register_ring(client, &cfg), BF_STATUS_OK);

    /* Invalid non-power-of-two entries */
    cfg.ring_entries = 100U;
    ASSERT_EQ(bf_kernel_client_register_ring(client, &cfg), BF_ERR_INVALID_ARG);

    /* Invalid zero address */
    cfg.ring_entries = 128U;
    cfg.sq_ring_addr = 0ULL;
    ASSERT_EQ(bf_kernel_client_register_ring(client, &cfg), BF_ERR_INVALID_ARG);

    ASSERT_EQ(bf_kernel_client_close(client), BF_STATUS_OK);
}

int main(void)
{
    TEST_SUITE_INIT("Kernel Module Client & User/Kernel Communication");

    RUN_TEST(test_kernel_abi_sizes_and_layout);
    RUN_TEST(test_kernel_client_lifecycle_and_version);
    RUN_TEST(test_kernel_client_status_and_reset);
    RUN_TEST(test_kernel_client_submit_commands);
    RUN_TEST(test_kernel_client_sysfs_read_write);
    RUN_TEST(test_kernel_client_register_ring);

    TEST_SUITE_SUMMARY();
}
