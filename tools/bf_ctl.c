/**
 * @file bf_ctl.c
 * @brief BlockForge Kernel Module Control & Telemetry Utility.
 *
 * Commands:
 *   version              Query kernel module version, ABI revision, and capabilities.
 *   status               Query driver operational status, uptime, and I/O counters.
 *   reset                Reset driver operational counters to zero.
 *   ping                 Submit a kernel-space ping probe and measure round-trip latency.
 *   sysfs [read|set]     Read all sysfs attributes or update a writable attribute.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/kernel_abi.h"
#include "blockforge/kernel_client.h"

static void print_usage(const char *prog_name)
{
    printf("BlockForge Kernel Module Control Utility (bf_ctl)\n");
    printf("Usage: %s <command> [arguments]\n\n", prog_name);
    printf("Commands:\n");
    printf("  version                  Display kernel driver version, ABI level, and features\n");
    printf("  status                   Display real-time driver state and telemetry metrics\n");
    printf("  reset                    Reset driver performance and byte counters\n");
    printf("  ping                     Issue a kernel ping command and display latency\n");
    printf("  sysfs                    Dump all /sys/class/blockforge/ attributes\n");
    printf("  sysfs set <attr> <val>   Write a value to a writable sysfs attribute\n");
    printf("  help                     Show this help message\n\n");
}

static int cmd_version(bf_kernel_client_t *client)
{
    bf_ioctl_version_t ver;
    bf_status_t status = bf_kernel_client_get_version(client, &ver);

    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to query driver version (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("\n=== BlockForge Kernel Module Version ===\n");
    printf("Driver Name   : %s\n", ver.driver_name);
    printf("Version       : %u.%u.%u\n", ver.major, ver.minor, ver.patch);
    printf("ABI Revision  : %u\n", ver.abi_revision);
    printf("Execution Mode: %s\n", bf_kernel_client_is_live_kernel(client) ?
                                  "LIVE LINUX KERNEL (/dev/blockforge_ctrl)" :
                                  "IN-MEMORY KERNEL EMULATION (Off-Linux/Dev Mode)");
    printf("Capabilities  : 0x%016" PRIx64 "\n", ver.capabilities);
    printf("  - Direct I/O (Bypass Cache)   : %s\n", (ver.capabilities & BF_CAP_DIRECT_IO) ? "SUPPORTED" : "NO");
    printf("  - Blk-MQ Multi-Queue Dispatch : %s\n", (ver.capabilities & BF_CAP_BLK_MQ) ? "SUPPORTED" : "NO");
    printf("  - NVMe PRP/SGL Translation    : %s\n", (ver.capabilities & BF_CAP_NVME_PRP) ? "SUPPORTED" : "NO");
    printf("  - Shared Memory Ring Buffer   : %s\n\n", (ver.capabilities & BF_CAP_RING_BUFFER) ? "SUPPORTED" : "NO");

    return 0;
}

static int cmd_status(bf_kernel_client_t *client)
{
    bf_ioctl_status_t st;
    bf_status_t status = bf_kernel_client_get_status(client, &st);

    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to query driver status (%s)\n", bf_status_str(status));
        return 1;
    }

    const char *state_str = "UNKNOWN";
    switch (st.state) {
        case BF_DRIVER_STATE_IDLE:   state_str = "IDLE"; break;
        case BF_DRIVER_STATE_ACTIVE: state_str = "ACTIVE"; break;
        case BF_DRIVER_STATE_ERROR:  state_str = "ERROR"; break;
        default:                     state_str = "UNINITIALIZED"; break;
    }

    printf("\n=== BlockForge Driver Runtime Telemetry ===\n");
    printf("Operational State : %s\n", state_str);
    printf("Execution Mode    : %s\n", bf_kernel_client_is_live_kernel(client) ? "LIVE KERNEL" : "EMULATION");
    printf("Active Clients    : %u\n", st.active_clients);
    printf("Total Commands    : %" PRIu64 "\n", st.total_commands);
    printf("Total Throughput  : %" PRIu64 " bytes (%.2f MiB)\n", st.total_bytes,
           (double)st.total_bytes / (1024.0 * 1024.0));
    printf("Driver Uptime     : %" PRIu64 " seconds (%02" PRIu64 "h %02" PRIu64 "m %02" PRIu64 "s)\n",
           st.uptime_seconds,
           st.uptime_seconds / 3600ULL,
           (st.uptime_seconds % 3600ULL) / 60ULL,
           st.uptime_seconds % 60ULL);
    printf("Kernel Memory     : %" PRIu64 " bytes\n", st.kernel_mem_bytes);
    printf("Debug Verbosity   : %u\n\n", st.debug_level);

    return 0;
}

static int cmd_reset(bf_kernel_client_t *client)
{
    bf_status_t status = bf_kernel_client_reset_stats(client);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to reset driver counters (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("Driver performance and byte counters successfully reset to 0.\n");
    return 0;
}

static int cmd_ping(bf_kernel_client_t *client)
{
    bf_ioctl_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cmd_type = BF_CMD_TYPE_PING;
    cmd.num_blocks = 1U;
    cmd.block_size = 4096U;

    bf_status_t status = bf_kernel_client_submit_cmd(client, &cmd);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to submit ping command (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("\n=== BlockForge Kernel Ping Probe ===\n");
    printf("Command Type      : BF_CMD_TYPE_PING (1)\n");
    printf("Execution Status  : %d (SUCCESS)\n", cmd.status);
    printf("Round-Trip Latency: %" PRIu64 " ns (%.3f us)\n\n", cmd.latency_ns,
           (double)cmd.latency_ns / 1000.0);

    return 0;
}

static int cmd_sysfs(bf_kernel_client_t *client, int argc, char **argv)
{
    if (argc >= 4 && strcmp(argv[2], "set") == 0) {
        const char *attr = argv[3];
        const char *val = (argc >= 5) ? argv[4] : "0";
        bf_status_t status = bf_kernel_client_write_sysfs(client, attr, val);
        if (status != BF_STATUS_OK) {
            fprintf(stderr, "Error: Failed to write sysfs attribute '%s' (%s)\n", attr, bf_status_str(status));
            return 1;
        }
        printf("Successfully updated sysfs attribute '%s' to '%s'.\n", attr, val);
        return 0;
    }

    const char *attrs[] = {"version", "status", "commands_total", "debug_level"};
    char val_buf[128];

    printf("\n=== BlockForge Sysfs Attributes (/sys/class/blockforge/blockforge_ctrl/) ===\n");
    for (size_t i = 0; i < sizeof(attrs) / sizeof(attrs[0]); i++) {
        bf_status_t status = bf_kernel_client_read_sysfs(client, attrs[i], val_buf, sizeof(val_buf));
        if (status == BF_STATUS_OK) {
            /* Trim trailing newline for pretty display */
            size_t len = strlen(val_buf);
            if (len > 0 && val_buf[len - 1] == '\n') {
                val_buf[len - 1] = '\0';
            }
            printf("%-16s : %s\n", attrs[i], val_buf);
        } else {
            printf("%-16s : <read error: %s>\n", attrs[i], bf_status_str(status));
        }
    }
    printf("\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    bf_kernel_client_t *client = NULL;
    bf_status_t status = bf_kernel_client_open(&client);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Fatal: Unable to open BlockForge kernel client (%s)\n", bf_status_str(status));
        return 1;
    }

    int ret = 0;
    const char *cmd = argv[1];

    if (strcmp(cmd, "version") == 0) {
        ret = cmd_version(client);
    } else if (strcmp(cmd, "status") == 0) {
        ret = cmd_status(client);
    } else if (strcmp(cmd, "reset") == 0) {
        ret = cmd_reset(client);
    } else if (strcmp(cmd, "ping") == 0) {
        ret = cmd_ping(client);
    } else if (strcmp(cmd, "sysfs") == 0) {
        ret = cmd_sysfs(client, argc, argv);
    } else {
        fprintf(stderr, "Unknown command '%s'. Run '%s help' for available options.\n", cmd, argv[0]);
        ret = 1;
    }

    (void)bf_kernel_client_close(client);
    return ret;
}
