/**
 * @file bf_kernel_inspect.c
 * @brief Interactive CLI tool for Linux storage internals inspection, tracing, and benchmarking.
 *
 * Commands:
 *   --layout     Print detailed kernel structure sizes, offsets, and cacheline alignments.
 *   --trace      Simulate and trace end-to-end I/O flow (VFS -> bio -> bio_split -> blk-mq -> NVMe SQE/CQE).
 *   --bench      Benchmark the CPU cycles and latency of bio construction and SQE translation.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"

/* Setup steps must succeed: later steps dereference what they create. */
#define TOOL_CHECK(expr)                                                        \
    do {                                                                        \
        bf_status_t tool_st_ = (expr);                                          \
        if (tool_st_ != BF_STATUS_OK) {                                         \
            fprintf(stderr, "error: %s failed: %s\n", #expr, bf_status_str(tool_st_)); \
            exit(EXIT_FAILURE);                                                 \
        }                                                                       \
    } while (0)

static inline uint64_t get_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void run_trace_simulation(void)
{
    printf("\n================================================================================\n");
    printf("     END-TO-END STORAGE PIPELINE TRACE (VFS -> bio -> blk-mq -> NVMe)          \n");
    printf("================================================================================\n\n");

    uint64_t t0 = get_monotonic_ns();

    printf("[T+0.000 us] [VFS Layer] Application issues write(fd, buf, 16384 bytes, offset=0x200000)\n");
    printf("             Target LBA: 4096 (Sector 4096, 512B units: sector=4096)\n");

    /* 1. Allocate struct bio */
    bf_kernel_bio_t *bio = NULL;
    TOOL_CHECK(bf_bio_create(4096ULL, BF_REQ_OP_WRITE | BF_REQ_SYNC, 8U, &bio));

    uint8_t simulated_pages[4][4096];
    for (int i = 0; i < 4; i++) {
        memset(&simulated_pages[i][0], 0xA0 + i, 4096U);
        BF_IGNORE_STATUS(bf_bio_add_page(bio, &simulated_pages[i][0], 4096U, 0U));
    }
    uint64_t t1 = get_monotonic_ns();
    printf("[T+%.3f us] [Block Layer] Created struct bio (%u bytes, %u bio_vec segments)\n",
           (double)(t1 - t0) / 1000.0, bio->bi_size, bio->bi_vcnt);
    printf("             bio_vec[0]: page=%p, len=4096, off=0\n", (void *)&simulated_pages[0][0]);
    printf("             bio_vec[1]: page=%p, len=4096, off=0\n", (void *)&simulated_pages[1][0]);
    printf("             bio_vec[2]: page=%p, len=4096, off=0\n", (void *)&simulated_pages[2][0]);
    printf("             bio_vec[3]: page=%p, len=4096, off=0\n", (void *)&simulated_pages[3][0]);

    /* 2. Hardware limit constraint & bio_split */
    printf("[T+%.3f us] [Block Layer] Controller max_sectors_kb=8 (Max 8192 bytes per transfer)\n",
           (double)(get_monotonic_ns() - t0) / 1000.0);
    printf("             Request size (%u B) > 8192 B -> Triggering bio_split()...\n", bio->bi_size);

    bf_kernel_bio_t *child = NULL;
    TOOL_CHECK(bf_bio_split(bio, 8192U, &child));
    uint64_t t2 = get_monotonic_ns();
    printf("[T+%.3f us] [Block Layer] bio_split() completed:\n", (double)(t2 - t0) / 1000.0);
    printf("             Child Bio : %u bytes, Sector %" PRIu64 ", Parent=%p\n",
           child->bi_size, child->bi_sector, (void *)child->bi_parent);
    printf("             Parent Bio: %u bytes, Sector %" PRIu64 " (Residual remainder)\n",
           bio->bi_size, bio->bi_sector);

    /* 3. blk-mq multi-queue software staging */
    bf_blk_mq_sim_t *sim = NULL;
    TOOL_CHECK(bf_blk_mq_sim_create(4U, 2U, 32U, &sim));

    uint32_t tag = 0U;
    BF_IGNORE_STATUS(bf_blk_mq_sim_submit(sim, 0U, child, &tag));
    uint64_t t3 = get_monotonic_ns();
    printf("[T+%.3f us] [blk-mq Layer] CPU 0 staged request into blk_mq_ctx (allocated Tag: %u)\n",
           (double)(t3 - t0) / 1000.0, tag);
    printf("             Mapped CPU 0 -> Hardware Dispatch Queue blk_mq_hw_ctx #0\n");

    /* 4. Hardware Dispatch & NVMe SQE Translation */
    bf_nvme_sqe_t sqe;
    memset(&sqe, 0, sizeof(sqe));
    BF_IGNORE_STATUS(bf_blk_mq_sim_dispatch(sim, 0U, &sqe));
    uint64_t t4 = get_monotonic_ns();
    printf("[T+%.3f us] [NVMe Driver] Dispatched request from HWQ 0 -> Generated 64B NVMe SQE:\n",
           (double)(t4 - t0) / 1000.0);
    printf("             Opcode: 0x%02x (NVMe Write), CID: %u, NSID: %u\n",
           sqe.opcode, sqe.command_id, sqe.nsid);
    printf("             SLBA: 0x%" PRIx64 ", Length: %u blocks (0-based: %u blocks total)\n",
           sqe.slba, sqe.length, sqe.length + 1U);
    printf("             PRP1 (DMA Page 0): 0x%016" PRIx64 "\n", sqe.prp1);
    printf("             PRP2 (DMA Page 1): 0x%016" PRIx64 "\n", sqe.prp2);
    printf("             Host rings Doorbell register at BAR0 + 0x1000: SQ Tail advanced\n");

    /* 5. Controller execution & CQE completion */
    bf_nvme_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    BF_IGNORE_STATUS(bf_nvme_sim_complete(sim, 0U, (uint16_t)tag, &cqe));
    uint64_t t5 = get_monotonic_ns();
    printf("[T+%.3f us] [NVMe Hardware] Controller executed flash write -> DMA wrote 16B CQE:\n",
           (double)(t5 - t0) / 1000.0);
    printf("             Result: 0x%08x, Status: 0x%04x (Phase Tag bit = %u)\n",
           cqe.result, cqe.status, cqe.status & 0x01U);

    /* 6. Host Zero-MMIO Completion Polling */
    bf_nvme_cqe_t polled;
    bool reaped = bf_nvme_sim_poll_cqe(sim, 0U, &polled);
    uint64_t t6 = get_monotonic_ns();
    printf("[T+%.3f us] [Host Poller] Polled CQE in host RAM without PCIe MMIO reads (reaped=%s)\n",
           (double)(t6 - t0) / 1000.0, reaped ? "YES" : "NO");
    printf("             Invoked bio_endio() bottom-half callback.\n\n");

    /* Cleanup */
    bf_blk_mq_sim_destroy(sim);
    bf_bio_destroy(bio);

    printf(">>> End-to-end simulated kernel stack transit completed in %.3f microseconds. <<<\n\n",
           (double)(t6 - t0) / 1000.0);
}

static void run_transformation_benchmark(void)
{
    printf("\n================================================================================\n");
    printf("          KERNEL STORAGE PRIMITIVES TRANSFORMATION MICROBENCHMARK               \n");
    printf("================================================================================\n");

    const uint32_t NUM_OPS = 100000U;
    bf_blk_mq_sim_t *sim = NULL;
    TOOL_CHECK(bf_blk_mq_sim_create(4U, 4U, 64U, &sim));

    uint8_t dummy_page[4096];

    uint64_t start_ns = get_monotonic_ns();

    for (uint32_t i = 0U; i < NUM_OPS; i++) {
        bf_kernel_bio_t *bio = NULL;
        TOOL_CHECK(bf_bio_create((uint64_t)i * 8ULL, BF_REQ_OP_WRITE, 2U, &bio));
        BF_IGNORE_STATUS(bf_bio_add_page(bio, dummy_page, 4096U, 0U));

        uint32_t tag = 0U;
        uint32_t cpu = i % 4U;
        BF_IGNORE_STATUS(bf_blk_mq_sim_submit(sim, cpu, bio, &tag));

        bf_nvme_sqe_t sqe;
        BF_IGNORE_STATUS(bf_blk_mq_sim_dispatch(sim, cpu, &sqe));

        bf_nvme_cqe_t cqe;
        BF_IGNORE_STATUS(bf_nvme_sim_complete(sim, cpu, (uint16_t)tag, &cqe));

        bf_nvme_cqe_t polled;
        BF_IGNORE_STATUS(bf_nvme_sim_poll_cqe(sim, cpu, &polled));

        bf_bio_destroy(bio);
    }

    uint64_t elapsed_ns = get_monotonic_ns() - start_ns;
    double ns_per_op = (double)elapsed_ns / (double)NUM_OPS;
    double ops_sec = ((double)NUM_OPS * 1e9) / (double)elapsed_ns;

    printf("  Operations Simulated : %u complete round-trips\n", NUM_OPS);
    printf("  Total Time           : %.3f ms\n", (double)elapsed_ns / 1e6);
    printf("  Latency per Cycle    : %.2f ns / full kernel storage transit\n", ns_per_op);
    printf("  Transformation Rate  : %.1f million transitions / sec\n", ops_sec / 1e6);
    printf("================================================================================\n\n");

    bf_blk_mq_sim_destroy(sim);
}

static void print_usage(const char *prog)
{
    printf("Usage: %s [option]\n", prog);
    printf("Options:\n");
    printf("  --layout    Inspect Linux kernel storage structure sizes, offsets, and alignments\n");
    printf("  --trace     Trace an end-to-end I/O submission from VFS through bio, blk-mq, and NVMe\n");
    printf("  --bench     Microbenchmark kernel storage primitives transformation overhead\n");
    printf("  --help      Display this help message\n");
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "--help") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    if (strcmp(argv[1], "--layout") == 0) {
        bf_linux_internals_inspect_layouts();
    } else if (strcmp(argv[1], "--trace") == 0) {
        run_trace_simulation();
    } else if (strcmp(argv[1], "--bench") == 0) {
        run_transformation_benchmark();
    } else {
        fprintf(stderr, "Unknown option: %s\n", argv[1]);
        print_usage(argv[0]);
        return 1;
    }

    return 0;
}
