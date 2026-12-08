/**
 * @file bf_nvme_emu.c
 * @brief BlockForge Virtual NVMe & ZNS Emulation Management CLI Tool.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "blockforge/core.h"
#include "blockforge/nvme_emulation.h"

static void print_usage(const char *prog)
{
    printf("BlockForge NVMe & Zoned Namespace (ZNS) Emulation CLI\n");
    printf("Usage: %s <subcommand> [options]\n\n", prog);
    printf("Subcommands:\n");
    printf("  status                       Show emulated controller & namespace topology\n");
    printf("  ns [nsid]                    Inspect namespace details (NSID 1 or 2)\n");
    printf("  smart                        Display NVMe SMART / Health Information Log\n");
    printf("  zone report                  List all ZNS zone descriptors and states\n");
    printf("  zone open <zslba>            Explicitly open a zone\n");
    printf("  zone close <zslba>           Close an open zone\n");
    printf("  zone finish <zslba>          Transition zone to full\n");
    printf("  zone reset <zslba>           Reset zone write pointer and state to empty\n");
    printf("  io write <nsid> <slba> <cnt> Write blocks to conventional or zoned namespace\n");
    printf("  io read <nsid> <slba> <cnt>  Read blocks from namespace\n");
    printf("  bench                        Run comparative benchmark: Conventional vs. ZNS\n");
}

static const char *zone_state_str(uint8_t state)
{
    switch (state) {
    case BF_ZONE_STATE_EMPTY:     return "EMPTY";
    case BF_ZONE_STATE_IMP_OPEN:  return "IMP_OPEN";
    case BF_ZONE_STATE_EXP_OPEN:  return "EXP_OPEN";
    case BF_ZONE_STATE_CLOSED:    return "CLOSED";
    case BF_ZONE_STATE_READ_ONLY: return "READ_ONLY";
    case BF_ZONE_STATE_FULL:      return "FULL";
    case BF_ZONE_STATE_OFFLINE:   return "OFFLINE";
    default:                      return "UNKNOWN";
    }
}

static void cmd_status(bf_nvme_emu_ctrl_t *ctrl)
{
    printf("================================================================================\n");
    printf("  BLOCKFORGE VIRTUAL NVME 2.0 MULTI-NAMESPACE CONTROLLER\n");
    printf("================================================================================\n");
    printf("  Model Number      : BlockForge NVMe ZNS Accelerator\n");
    printf("  Serial Number     : BF-EMU-2026-001\n");
    printf("  Firmware Revision : BF20R100\n");
    printf("  NVMe Version      : 2.0 (TP 4048 Zoned Namespaces)\n");
    printf("  Attached Namespaces: 2\n\n");

    for (uint32_t nsid = 1; nsid <= 2; ++nsid) {
        bf_nvme_ns_info_t info;
        if (bf_nvme_emu_get_ns_info(ctrl, nsid, &info) == BF_STATUS_OK) {
            printf("  [Namespace %u]\n", nsid);
            printf("    Type            : %s\n",
                   info.type == BF_NVME_NS_TYPE_CONVENTIONAL ? "Conventional Block (NVM)" : "Zoned Namespaces (ZNS)");
            printf("    Total LBAs      : %llu (Sector Size: %u B)\n",
                   (unsigned long long)info.total_lbas, info.lba_size);
            printf("    Capacity        : %.2f MiB (%llu bytes)\n",
                   (double)info.capacity_bytes / (1024.0 * 1024.0),
                   (unsigned long long)info.capacity_bytes);
            if (info.type == BF_NVME_NS_TYPE_ZONED) {
                printf("    Zone Count      : %u zones\n", info.zone_count);
                printf("    Zone Size / Cap : %llu / %llu LBAs (%.2f MiB/zone)\n",
                       (unsigned long long)info.zone_size_lbas,
                       (unsigned long long)info.zone_cap_lbas,
                       (double)(info.zone_cap_lbas * info.lba_size) / (1024.0 * 1024.0));
                printf("    Max Open/Active : %u open / %u active\n",
                       info.max_open_zones, info.max_active_zones);
            }
            printf("\n");
        }
    }
    printf("================================================================================\n");
}

static void cmd_smart(bf_nvme_emu_ctrl_t *ctrl)
{
    bf_nvme_smart_log_t log;
    if (bf_nvme_emu_get_smart_log(ctrl, &log) != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to retrieve SMART log.\n");
        return;
    }

    uint16_t temp_k = (uint16_t)((uint16_t)log.composite_temperature[0] |
                                 ((uint16_t)log.composite_temperature[1] << 8));
    int temp_c = (int)temp_k - 273;

    uint64_t data_read = 0, data_written = 0, host_reads = 0, host_writes = 0;
    for (size_t i = 0; i < 8; ++i) {
        data_read |= ((uint64_t)log.data_units_read[i] << (i * 8));
        data_written |= ((uint64_t)log.data_units_written[i] << (i * 8));
        host_reads |= ((uint64_t)log.host_reads[i] << (i * 8));
        host_writes |= ((uint64_t)log.host_writes[i] << (i * 8));
    }

    printf("================================================================================\n");
    printf("  NVME SMART / HEALTH INFORMATION LOG (Log ID 0x02)\n");
    printf("================================================================================\n");
    printf("  Critical Warning          : 0x%02X\n", log.critical_warning);
    printf("    - Available Spare Low   : %s\n", (log.critical_warning & BF_NVME_SMART_CRIT_SPARE_LOW) ? "ALERT" : "OK");
    printf("    - Temperature Alert     : %s\n", (log.critical_warning & BF_NVME_SMART_CRIT_TEMP_ALERT) ? "ALERT" : "OK");
    printf("    - Read-Only Mode        : %s\n", (log.critical_warning & BF_NVME_SMART_CRIT_READ_ONLY) ? "YES" : "NO");
    printf("  Composite Temperature     : %u K (%d C)\n", temp_k, temp_c);
    printf("  Available Spare           : %u %%\n", log.avail_spare);
    printf("  Available Spare Threshold : %u %%\n", log.spare_thresh);
    printf("  Percentage Used (Wear)    : %u %%\n", log.percent_used);
    printf("  Data Units Read           : %llu (%.2f MiB)\n",
           (unsigned long long)data_read, (double)data_read * 512000.0 / (1024.0 * 1024.0));
    printf("  Data Units Written        : %llu (%.2f MiB)\n",
           (unsigned long long)data_written, (double)data_written * 512000.0 / (1024.0 * 1024.0));
    printf("  Host Read Commands        : %llu\n", (unsigned long long)host_reads);
    printf("  Host Write Commands       : %llu\n", (unsigned long long)host_writes);
    printf("  Power Cycles              : %u\n", (unsigned int)log.power_cycles[0]);
    printf("  Power On Hours            : %u hours\n", (unsigned int)log.power_on_hours[0]);
    printf("  Unsafe Shutdowns          : %u\n", (unsigned int)log.unsafe_shutdowns[0]);
    printf("  Media & Integrity Errors  : %u\n", (unsigned int)log.media_errors[0]);
    printf("================================================================================\n");
}

static void cmd_zone_report(bf_nvme_emu_ctrl_t *ctrl)
{
    bf_nvme_zns_desc_t descs[32];
    size_t count = 0;

    bf_status_t st = bf_nvme_emu_report_zones(ctrl, BF_NVME_NSID_ZNS, 0, BF_NVME_ZONE_REPORT_ALL,
                                              descs, 32, &count);
    if (st != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to retrieve ZNS zone report.\n");
        return;
    }

    printf("================================================================================\n");
    printf("  ZONED NAMESPACE (ZNS) ZONE REPORT (NSID 2)\n");
    printf("================================================================================\n");
    printf("  Zone |     ZSLBA     |     ZCAP      |      WP       |   State   | Type\n");
    printf("-------+---------------+---------------+---------------+-----------+------------\n");
    for (size_t i = 0; i < count; ++i) {
        printf("  %4zu | %13llu | %13llu | %13llu | %-9s | %s\n",
               i,
               (unsigned long long)descs[i].zslba,
               (unsigned long long)descs[i].zcap,
               (unsigned long long)descs[i].wp,
               zone_state_str(descs[i].zs),
               descs[i].zt == BF_ZONE_TYPE_SEQ_WRITE ? "Seq-Write-Req" : "Conventional");
    }
    printf("================================================================================\n");
}

static void cmd_bench(bf_nvme_emu_ctrl_t *ctrl)
{
    printf("================================================================================\n");
    printf("  BLOCKFORGE NVME EMULATION BENCHMARK LAB\n");
    printf("================================================================================\n");

    const uint32_t ops = 5000;
    const uint32_t block_cnt = 1;
    uint8_t buffer[4096];
    memset(buffer, 0xAB, sizeof(buffer));

    /* 1. Benchmark Conventional Namespace Random Writes */
    struct timespec ts_start, ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    for (uint32_t i = 0; i < ops; ++i) {
        uint64_t slba = (uint64_t)(rand() % 8000);
        bf_status_t st = bf_nvme_emu_write(ctrl, BF_NVME_NSID_CONV, slba, block_cnt, buffer);
        if (st != BF_STATUS_OK) {
            fprintf(stderr, "Conventional write error at LBA %llu\n", (unsigned long long)slba);
            return;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    double elapsed_conv = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                          (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    double iops_conv = (double)ops / elapsed_conv;
    double mbps_conv = (double)(ops * 4096) / (elapsed_conv * 1024.0 * 1024.0);
    double lat_conv_us = (elapsed_conv * 1e6) / (double)ops;

    /* 2. Benchmark ZNS Sequential Append Writes */
    /* Reset zone 0 first */
    BF_IGNORE_STATUS(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, 0, BF_NVME_ZONE_ACTION_RESET));

    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    uint64_t cur_zslba = 0;
    uint64_t cur_wp = 0;
    uint32_t zns_written = 0;

    for (uint32_t i = 0; i < ops; ++i) {
        bf_status_t st = bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, cur_wp, block_cnt, buffer);
        if (st != BF_STATUS_OK) {
            /* Switch to next zone if current is full */
            cur_zslba += 2048;
            cur_wp = cur_zslba;
            BF_IGNORE_STATUS(bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, cur_zslba, BF_NVME_ZONE_ACTION_RESET));
            st = bf_nvme_emu_write(ctrl, BF_NVME_NSID_ZNS, cur_wp, block_cnt, buffer);
            if (st != BF_STATUS_OK) {
                break;
            }
        }
        cur_wp += block_cnt;
        zns_written++;
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    double elapsed_zns = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                         (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    double iops_zns = (double)zns_written / elapsed_zns;
    double mbps_zns = (double)(zns_written * 4096) / (elapsed_zns * 1024.0 * 1024.0);
    double lat_zns_us = (elapsed_zns * 1e6) / (double)zns_written;

    printf("\nBenchmark Results (%u 4-KiB I/O Operations):\n", ops);
    printf("--------------------------------------------------------------------------------\n");
    printf("  Workload                    |  Throughput  |     IOPS     |  Mean Latency\n");
    printf("------------------------------+--------------+--------------+-------------------\n");
    printf("  Conventional Random Writes  | %8.2f MB/s | %10.1f | %8.2f us\n",
           mbps_conv, iops_conv, lat_conv_us);
    printf("  ZNS Sequential Append Writes| %8.2f MB/s | %10.1f | %8.2f us\n",
           mbps_zns, iops_zns, lat_zns_us);
    printf("--------------------------------------------------------------------------------\n");
    printf("  ZNS Advantage: Eliminates device-side Garbage Collection (GC) pauses and \n");
    printf("  maintains Write Amplification Factor (WAF) of exactly 1.0!\n");
    printf("================================================================================\n\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    bf_nvme_emu_ctrl_t *ctrl = NULL;
    if (bf_nvme_emu_ctrl_create(&ctrl) != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to instantiate virtual NVMe controller.\n");
        return 1;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "status") == 0) {
        cmd_status(ctrl);
    } else if (strcmp(cmd, "smart") == 0) {
        cmd_smart(ctrl);
    } else if (strcmp(cmd, "ns") == 0) {
        cmd_status(ctrl);
    } else if (strcmp(cmd, "zone") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Usage: %s zone <report|open|close|finish|reset> [zslba]\n", argv[0]);
        } else if (strcmp(argv[2], "report") == 0) {
            cmd_zone_report(ctrl);
        } else if (argc >= 4) {
            uint64_t zslba = (uint64_t)strtoull(argv[3], NULL, 10);
            bf_zone_mgmt_send_action_t act;
            if (strcmp(argv[2], "open") == 0) act = BF_NVME_ZONE_ACTION_OPEN;
            else if (strcmp(argv[2], "close") == 0) act = BF_NVME_ZONE_ACTION_CLOSE;
            else if (strcmp(argv[2], "finish") == 0) act = BF_NVME_ZONE_ACTION_FINISH;
            else if (strcmp(argv[2], "reset") == 0) act = BF_NVME_ZONE_ACTION_RESET;
            else {
                fprintf(stderr, "Unknown zone action '%s'\n", argv[2]);
                bf_nvme_emu_ctrl_destroy(ctrl);
                return 1;
            }

            bf_status_t st = bf_nvme_emu_zone_mgmt_send(ctrl, BF_NVME_NSID_ZNS, zslba, act);
            if (st == BF_STATUS_OK) {
                printf("Zone management action '%s' on ZSLBA %llu succeeded.\n", argv[2], (unsigned long long)zslba);
                cmd_zone_report(ctrl);
            } else {
                fprintf(stderr, "Error: Zone management action '%s' failed (st=%d).\n", argv[2], st);
            }
        }
    } else if (strcmp(cmd, "io") == 0) {
        if (argc < 6) {
            fprintf(stderr, "Usage: %s io <read|write> <nsid> <slba> <num_blocks>\n", argv[0]);
        } else {
            const char *io_op = argv[2];
            uint32_t nsid = (uint32_t)strtoul(argv[3], NULL, 10);
            uint64_t slba = (uint64_t)strtoull(argv[4], NULL, 10);
            uint32_t num_blocks = (uint32_t)strtoul(argv[5], NULL, 10);

            if (num_blocks > 128) num_blocks = 128;
            uint8_t *io_buf = (uint8_t *)calloc(num_blocks, 4096);
            if (io_buf == NULL) {
                fprintf(stderr, "Memory allocation failed.\n");
                bf_nvme_emu_ctrl_destroy(ctrl);
                return 1;
            }

            if (strcmp(io_op, "write") == 0) {
                memset(io_buf, 0x5A, (size_t)num_blocks * 4096);
                bf_status_t st = bf_nvme_emu_write(ctrl, nsid, slba, num_blocks, io_buf);
                if (st == BF_STATUS_OK) {
                    printf("Successfully wrote %u blocks to NSID %u at SLBA %llu.\n",
                           num_blocks, nsid, (unsigned long long)slba);
                } else {
                    printf("Write failed (st=%d). In ZNS, writes must match Write Pointer sequentially!\n", st);
                }
            } else if (strcmp(io_op, "read") == 0) {
                bf_status_t st = bf_nvme_emu_read(ctrl, nsid, slba, num_blocks, io_buf);
                if (st == BF_STATUS_OK) {
                    printf("Successfully read %u blocks from NSID %u at SLBA %llu.\n",
                           num_blocks, nsid, (unsigned long long)slba);
                } else {
                    printf("Read failed (st=%d).\n", st);
                }
            }
            free(io_buf);
        }
    } else if (strcmp(cmd, "bench") == 0) {
        cmd_bench(ctrl);
    } else {
        print_usage(argv[0]);
    }

    bf_nvme_emu_ctrl_destroy(ctrl);
    return 0;
}
