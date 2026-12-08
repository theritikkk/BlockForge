/**
 * @file bf_bdev.c
 * @brief BlockForge Virtual Block Device CLI Management & Benchmarking Tool.
 *
 * Commands:
 *   info                     Display block device geometry, sectors, and queue topology.
 *   read <sector> <count>    Read sectors and print formatted hex/ASCII dump.
 *   write <sector> <string>  Write string data to specified sector.
 *   discard <sector> <count> Issue TRIM/DISCARD command to zero-fill sectors.
 *   format                   Write an MBR partition table with 1 primary Linux partition.
 *   bench [options]          Run microbenchmark measuring IOPS, MB/s, and latency.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "blockforge/core.h"
#include "blockforge/virtual_bdev.h"

static void print_usage(const char *prog_name)
{
    printf("BlockForge Virtual Block Device Management Utility (bf_bdev)\n");
    printf("Usage: %s <command> [arguments]\n\n", prog_name);
    printf("Commands:\n");
    printf("  info                         Display block device geometry and queue topology\n");
    printf("  read <sector> <count>        Read sectors and display hex dump\n");
    printf("  write <sector> <text>        Write text string to sector\n");
    printf("  discard <sector> <count>     TRIM/discard sector range\n");
    printf("  format                       Write MBR partition table with Linux partition\n");
    printf("  bench [--ops N] [--rw TYPE]  Benchmark block I/O performance\n");
    printf("                               TYPE: seq_read, seq_write, rand_read, rand_write\n");
    printf("  help                         Show this help message\n\n");
}

static int cmd_info(bf_virtual_bdev_t *dev)
{
    bf_bdev_geometry_t geo;
    bf_status_t status = bf_virtual_bdev_get_geometry(dev, &geo);

    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to query device geometry (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("\n=== BlockForge Virtual Block Device Information ===\n");
    printf("Device Name       : %s\n", geo.device_name);
    printf("Execution Mode    : %s\n", bf_virtual_bdev_is_live(dev) ?
                                  "LIVE LINUX BLOCK DEVICE (/dev/blockforge0)" :
                                  "IN-MEMORY BLK-MQ EMULATION (Off-Linux / Dev Mode)");
    printf("Capacity          : %" PRIu64 " bytes (%.2f MiB)\n", geo.capacity_bytes,
           (double)geo.capacity_bytes / (1024.0 * 1024.0));
    printf("Total Sectors     : %" PRIu64 " (512-byte units)\n", geo.total_sectors);
    printf("Logical Block Size: %u bytes\n", geo.logical_block_size);
    printf("Phys. Block Size  : %u bytes (4 KiB page aligned)\n", geo.physical_block_size);
    printf("blk-mq Topology   : %u Hardware Queues, Queue Depth %u\n\n",
           geo.hw_queues, geo.queue_depth);

    return 0;
}

static int cmd_read(bf_virtual_bdev_t *dev, uint64_t sector, uint32_t count)
{
    size_t bytes = (size_t)count * (size_t)BF_VDEV_SECTOR_SIZE;
    uint8_t *buf = (uint8_t *)malloc(bytes);
    if (!buf) {
        fprintf(stderr, "Error: Memory allocation failure\n");
        return 1;
    }

    bf_status_t status = bf_virtual_bdev_read(dev, sector, count, buf);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to read sector %" PRIu64 " (%s)\n", sector, bf_status_str(status));
        free(buf);
        return 1;
    }

    printf("\n=== Read %u Sectors Starting at LBA %" PRIu64 " (%zu bytes) ===\n", count, sector, bytes);
    for (size_t i = 0; i < bytes && i < 256U; i += 16U) {
        printf("%04zx: ", i);
        for (size_t j = 0; j < 16U; j++) {
            if (i + j < bytes) {
                printf("%02x ", buf[i + j]);
            } else {
                printf("   ");
            }
        }
        printf(" |");
        for (size_t j = 0; j < 16U; j++) {
            if (i + j < bytes) {
                uint8_t c = buf[i + j];
                printf("%c", (c >= 32 && c <= 126) ? c : '.');
            }
        }
        printf("|\n");
    }
    if (bytes > 256U) {
        printf("... [truncated display: %zu bytes remaining] ...\n", bytes - 256U);
    }
    printf("\n");

    free(buf);
    return 0;
}

static int cmd_write(bf_virtual_bdev_t *dev, uint64_t sector, const char *text)
{
    uint8_t buf[BF_VDEV_SECTOR_SIZE];
    size_t len = strlen(text);
    memset(buf, 0, sizeof(buf));
    memcpy(buf, text, (len < sizeof(buf)) ? len : sizeof(buf));

    bf_status_t status = bf_virtual_bdev_write(dev, sector, 1U, buf);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to write sector %" PRIu64 " (%s)\n", sector, bf_status_str(status));
        return 1;
    }

    printf("Successfully wrote %zu bytes to Sector %" PRIu64 ".\n", len, sector);
    return 0;
}

static int cmd_discard(bf_virtual_bdev_t *dev, uint64_t sector, uint32_t count)
{
    bf_status_t status = bf_virtual_bdev_discard(dev, sector, count);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to discard sectors (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("Successfully issued TRIM/DISCARD for %u sectors starting at LBA %" PRIu64 ".\n",
           count, sector);
    return 0;
}

static int cmd_format(bf_virtual_bdev_t *dev)
{
    bf_bdev_geometry_t geo;
    BF_IGNORE_STATUS(bf_virtual_bdev_get_geometry(dev, &geo));

    uint32_t start_sector = 2048U; /* 1 MiB standard partition alignment */
    if (geo.total_sectors <= (uint64_t)start_sector) {
        fprintf(stderr, "Error: Device capacity too small for standard partition alignment\n");
        return 1;
    }

    uint32_t part_sectors = (uint32_t)(geo.total_sectors - (uint64_t)start_sector);
    bf_status_t status = bf_virtual_bdev_write_mbr(dev, start_sector, part_sectors,
                                                   BF_MBR_PARTITION_TYPE_LINUX);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Error: Failed to write MBR partition table (%s)\n", bf_status_str(status));
        return 1;
    }

    printf("\n=== MBR Partition Table Formatted Successfully ===\n");
    printf("Partition 1: Bootable (0x80), Type 0x83 (Linux Native)\n");
    printf("LBA Start  : %u (1 MiB boundary)\n", start_sector);
    printf("Length     : %u sectors (%.2f MiB)\n\n", part_sectors,
           (double)part_sectors * 512.0 / (1024.0 * 1024.0));
    return 0;
}

static int cmd_bench(bf_virtual_bdev_t *dev, uint32_t ops, const char *rw_type)
{
    bf_bdev_geometry_t geo;
    BF_IGNORE_STATUS(bf_virtual_bdev_get_geometry(dev, &geo));

    uint8_t buf[BF_VDEV_PHYS_BLOCK_SIZE];
    memset(buf, 0x5A, sizeof(buf));

    uint32_t sectors_per_io = 8U; /* 4 KiB */
    uint64_t max_lba = (geo.total_sectors > sectors_per_io) ?
                       (geo.total_sectors - sectors_per_io) : 0ULL;

    bool is_write = (strstr(rw_type, "write") != NULL);
    bool is_rand = (strstr(rw_type, "rand") != NULL);

    printf("\n=== Running BlockForge Block I/O Benchmark ===\n");
    printf("Workload       : %s\n", rw_type);
    printf("I/O Size       : 4096 bytes (8 sectors)\n");
    printf("Operations     : %u\n", ops);

    struct timespec ts_start, ts_end;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts_start);

    for (uint32_t i = 0; i < ops; i++) {
        uint64_t lba;
        if (is_rand) {
            lba = ((uint64_t)(unsigned int)rand() * 8U) % (max_lba > 0U ? max_lba : 1U);
        } else {
            lba = ((uint64_t)i * 8U) % (max_lba > 0U ? max_lba : 1U);
        }

        bf_status_t s;
        if (is_write) {
            s = bf_virtual_bdev_write(dev, lba, sectors_per_io, buf);
        } else {
            s = bf_virtual_bdev_read(dev, lba, sectors_per_io, buf);
        }

        if (s != BF_STATUS_OK) {
            fprintf(stderr, "Error during benchmark I/O at LBA %" PRIu64 " (%s)\n", lba, bf_status_str(s));
            return 1;
        }
    }

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_end);
    double elapsed_sec = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                         (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;

    double iops = (double)ops / elapsed_sec;
    double mb_sec = (double)(ops * 4096ULL) / (elapsed_sec * 1024.0 * 1024.0);
    double avg_lat_us = (elapsed_sec * 1e6) / (double)ops;

    printf("Elapsed Time   : %.4f seconds\n", elapsed_sec);
    printf("Throughput     : %.2f MB/s\n", mb_sec);
    printf("IOPS           : %.1f ops/sec\n", iops);
    printf("Mean Latency   : %.2f us\n\n", avg_lat_us);

    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    bf_virtual_bdev_t *dev = NULL;
    bf_status_t status = bf_virtual_bdev_open(NULL, 0U, &dev);
    if (status != BF_STATUS_OK) {
        fprintf(stderr, "Fatal: Unable to open virtual block device (%s)\n", bf_status_str(status));
        return 1;
    }

    int ret = 0;
    const char *cmd = argv[1];

    if (strcmp(cmd, "info") == 0) {
        ret = cmd_info(dev);
    } else if (strcmp(cmd, "read") == 0) {
        uint64_t sector = (argc >= 3) ? (uint64_t)strtoull(argv[2], NULL, 10) : 0ULL;
        uint32_t count = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 10) : 1U;
        ret = cmd_read(dev, sector, count);
    } else if (strcmp(cmd, "write") == 0) {
        uint64_t sector = (argc >= 3) ? (uint64_t)strtoull(argv[2], NULL, 10) : 0ULL;
        const char *text = (argc >= 4) ? argv[3] : "BlockForge Virtual Block Data";
        ret = cmd_write(dev, sector, text);
    } else if (strcmp(cmd, "discard") == 0) {
        uint64_t sector = (argc >= 3) ? (uint64_t)strtoull(argv[2], NULL, 10) : 0ULL;
        uint32_t count = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 10) : 1U;
        ret = cmd_discard(dev, sector, count);
    } else if (strcmp(cmd, "format") == 0) {
        ret = cmd_format(dev);
    } else if (strcmp(cmd, "bench") == 0) {
        uint32_t ops = 10000U;
        const char *rw = "seq_read";
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--ops") == 0 && i + 1 < argc) {
                ops = (uint32_t)strtoul(argv[++i], NULL, 10);
            } else if (strcmp(argv[i], "--rw") == 0 && i + 1 < argc) {
                rw = argv[++i];
            }
        }
        ret = cmd_bench(dev, ops, rw);
    } else {
        fprintf(stderr, "Unknown command '%s'. Run '%s help' for usage.\n", cmd, argv[0]);
        ret = 1;
    }

    (void)bf_virtual_bdev_close(dev);
    return ret;
}
