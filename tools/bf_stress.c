/**
 * @file bf_stress.c
 * @brief BlockForge Hardened Concurrency & Workload Stress CLI Utility.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/argparse.h"
#include "blockforge/core.h"
#include "blockforge/log.h"
#include "blockforge/nvme_emulation.h"
#include "blockforge/virtual_bdev.h"

typedef struct stress_worker_arg {
    uint32_t           worker_id;
    bf_virtual_bdev_t *bdev;
    bf_nvme_emu_ctrl_t*nvme_ctrl;
    uint32_t           ops;
    _Atomic uint64_t  *total_ops_counter;
    const char        *workload;
} stress_worker_arg_t;

static void *stress_worker_thread(void *arg)
{
    stress_worker_arg_t *wa = (stress_worker_arg_t *)arg;
    uint8_t buf[4096];
    memset(buf, 0xA5, sizeof(buf));

    for (uint32_t i = 0; i < wa->ops; ++i) {
        if (strcmp(wa->workload, "nvme") == 0) {
            uint64_t lba = (uint64_t)((wa->worker_id * 1000 + i) % 8000);
            BF_IGNORE_STATUS(bf_nvme_emu_write(wa->nvme_ctrl, BF_NVME_NSID_CONV, lba, 1, buf));
            BF_IGNORE_STATUS(bf_nvme_emu_read(wa->nvme_ctrl, BF_NVME_NSID_CONV, lba, 1, buf));
        } else {
            /* Default: virtual block device */
            uint64_t sector = (uint64_t)(((wa->worker_id * 500 + i) % 10000) * 8);
            BF_IGNORE_STATUS(bf_virtual_bdev_write(wa->bdev, sector, 8, buf));
            BF_IGNORE_STATUS(bf_virtual_bdev_read(wa->bdev, sector, 8, buf));
            if ((i % 100) == 0) {
                BF_IGNORE_STATUS(bf_virtual_bdev_discard(wa->bdev, sector, 8));
            }
        }
        atomic_fetch_add(wa->total_ops_counter, 2);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int64_t workers = 4;
    int64_t ops = 2500;
    const char *workload = "bdev";

    bf_argparser_t parser;
    bf_argparse_init(&parser, "bf_stress", "BlockForge Concurrency Stress Harness", "2.0.0");
    (void)bf_argparse_add_int(&parser, 'w', "workers", "Number of concurrent worker threads (default: 4)", &workers, false);
    (void)bf_argparse_add_int(&parser, 'n', "ops", "Operations per worker thread (default: 2500)", &ops, false);
    (void)bf_argparse_add_string(&parser, 'm', "mode", "Target workload ('bdev' or 'nvme')", &workload, false);

    int sub_idx = -1;
    if (bf_argparse_parse(&parser, argc, argv, &sub_idx) != BF_STATUS_OK) {
        return 1;
    }
    if (parser.help_requested) {
        bf_argparse_print_help(&parser, stdout);
        return 0;
    }

    if (workers < 1) workers = 1;
    if (workers > 32) workers = 32;

    printf("================================================================================\n");
    printf("  BLOCKFORGE CONCURRENCY & STRESS TEST HARNESS\n");
    printf("================================================================================\n");
    printf("  Worker Threads : %lld\n", (long long)workers);
    printf("  Ops / Worker   : %lld (Total Ops Planned: %lld)\n", (long long)ops, (long long)(workers * ops * 2));
    printf("  Workload Mode  : %s\n", workload);
    printf("================================================================================\n\n");

    bf_virtual_bdev_t *bdev = NULL;
    bf_nvme_emu_ctrl_t *nvme = NULL;

    if (strcmp(workload, "nvme") == 0) {
        if (bf_nvme_emu_ctrl_create(&nvme) != BF_STATUS_OK) {
            fprintf(stderr, "Error: Failed to instantiate virtual NVMe controller\n");
            return 1;
        }
    } else {
        if (bf_virtual_bdev_open(NULL, 64, &bdev) != BF_STATUS_OK) {
            fprintf(stderr, "Error: Failed to instantiate virtual block device\n");
            return 1;
        }
    }

    pthread_t *threads = (pthread_t *)calloc((size_t)workers, sizeof(pthread_t));
    stress_worker_arg_t *args = (stress_worker_arg_t *)calloc((size_t)workers, sizeof(stress_worker_arg_t));
    _Atomic uint64_t total_ops;
    atomic_init(&total_ops, 0);

    struct timespec ts_start, ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    for (int i = 0; i < workers; ++i) {
        args[i].worker_id = (uint32_t)i;
        args[i].bdev = bdev;
        args[i].nvme_ctrl = nvme;
        args[i].ops = (uint32_t)ops;
        args[i].total_ops_counter = &total_ops;
        args[i].workload = workload;
        pthread_create(&threads[i], NULL, stress_worker_thread, &args[i]);
    }

    for (int i = 0; i < workers; ++i) {
        pthread_join(threads[i], NULL);
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    double elapsed = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                     (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    uint64_t final_ops = atomic_load(&total_ops);
    double iops = (double)final_ops / elapsed;
    double throughput_mb = (double)(final_ops * 4096) / (elapsed * 1024.0 * 1024.0);
    double latency_us = (elapsed * 1e6) / (double)final_ops;

    printf(">>> Stress Test Completed Successfully! <<<\n");
    printf("  Total Operations : %llu\n", (unsigned long long)final_ops);
    printf("  Elapsed Time     : %.4f seconds\n", elapsed);
    printf("  Throughput       : %.2f MB/s\n", throughput_mb);
    printf("  Aggregated IOPS  : %.1f IOPS\n", iops);
    printf("  Average Latency  : %.2f us / op\n", latency_us);
    printf("================================================================================\n");

    if (bdev != NULL) {
        BF_IGNORE_STATUS(bf_virtual_bdev_flush(bdev));
        (void)bf_virtual_bdev_close(bdev);
    }
    if (nvme != NULL) {
        bf_nvme_emu_ctrl_destroy(nvme);
    }
    free(threads);
    free(args);

    return 0;
}
