/**
 * @file fuzz.c
 * @brief Implementation of Fuzzing and Mutation Subsystem.
 */

#include "blockforge/fuzz.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/argparse.h"
#include "blockforge/crc32.h"
#include "blockforge/nvme_research.h"

/* ========================================================================== */
/* PRNG & Mutation Engine Implementation                                      */
/* ========================================================================== */

void bf_fuzz_mutator_init(bf_fuzz_mutator_t *mut, uint64_t seed)
{
    if (mut == NULL)
        return;
    mut->state = (seed == 0) ? 0x853C49E6748FEA9BULL : seed;
    mut->total_mutations = 0;
}

uint64_t bf_fuzz_rand64(bf_fuzz_mutator_t *mut)
{
    uint64_t x = mut->state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    mut->state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

void bf_fuzz_mutate_buffer(bf_fuzz_mutator_t *mut, uint8_t *buf, size_t len)
{
    if (mut == NULL || buf == NULL || len == 0)
        return;

    mut->total_mutations++;
    uint64_t r = bf_fuzz_rand64(mut);
    bf_fuzz_mutation_strategy_t strat = (bf_fuzz_mutation_strategy_t)(r % 6);

    switch (strat) {
    case BF_FUZZ_MUT_BIT_FLIP: {
        size_t idx = (size_t)(bf_fuzz_rand64(mut) % len);
        uint8_t bit = (uint8_t)(1U << (bf_fuzz_rand64(mut) % 8));
        buf[idx] ^= bit;
        break;
    }
    case BF_FUZZ_MUT_BYTE_RANDOM: {
        size_t idx = (size_t)(bf_fuzz_rand64(mut) % len);
        buf[idx] = (uint8_t)(bf_fuzz_rand64(mut) & 0xFFU);
        break;
    }
    case BF_FUZZ_MUT_BYTE_BOUNDARY: {
        static const uint8_t boundaries[] = {0x00, 0xFF, 0x7F, 0x80, 0x01, 0xFE};
        size_t idx = (size_t)(bf_fuzz_rand64(mut) % len);
        size_t b_idx = (size_t)(bf_fuzz_rand64(mut) % (sizeof(boundaries) / sizeof(boundaries[0])));
        buf[idx] = boundaries[b_idx];
        break;
    }
    case BF_FUZZ_MUT_INT_BOUNDARY: {
        if (len >= sizeof(uint32_t)) {
            static const uint32_t int_boundaries[] = {0x00000000U, 0x00000001U, 0xFFFFFFFFU,
                                                      0x7FFFFFFFU, 0x80000000U, 0x0000FFFFU};
            size_t max_off = len - sizeof(uint32_t);
            size_t off = (size_t)(bf_fuzz_rand64(mut) % (max_off + 1));
            size_t b_idx = (size_t)(bf_fuzz_rand64(mut) %
                                    (sizeof(int_boundaries) / sizeof(int_boundaries[0])));
            uint32_t val = int_boundaries[b_idx];
            memcpy(buf + off, &val, sizeof(val));
        }
        break;
    }
    case BF_FUZZ_MUT_BYTE_SWAP: {
        size_t idx1 = (size_t)(bf_fuzz_rand64(mut) % len);
        size_t idx2 = (size_t)(bf_fuzz_rand64(mut) % len);
        uint8_t tmp = buf[idx1];
        buf[idx1] = buf[idx2];
        buf[idx2] = tmp;
        break;
    }
    case BF_FUZZ_MUT_TRUNCATE:
    default: {
        /* Zero out a multi-byte slice */
        size_t start = (size_t)(bf_fuzz_rand64(mut) % len);
        size_t slice = (size_t)(bf_fuzz_rand64(mut) % (len - start + 1));
        memset(buf + start, 0, slice);
        break;
    }
    }
}

/* ========================================================================== */
/* Fuzz Target: WAL Record Parsing                                            */
/* ========================================================================== */

void bf_fuzz_gen_wal_record(bf_fuzz_mutator_t *mut, uint8_t *out_buf, size_t buf_cap,
                            size_t *out_len)
{
    if (mut == NULL || out_buf == NULL || out_len == NULL ||
        buf_cap < sizeof(bf_wal_record_header_t)) {
        return;
    }

    /* Baseline valid record */
    bf_wal_record_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.lsn = 1000;
    hdr.prev_lsn = 999;
    hdr.tx_id = 42;
    hdr.type = BF_WAL_REC_DATA_WRITE;
    hdr.target_lba = 100;
    hdr.block_count = 1;
    hdr.payload_len = 512;
    hdr.payload_crc32 = 0x12345678;

    /* Compute baseline valid header CRC */
    hdr.header_crc32 = 0;
    hdr.header_crc32 = bf_crc32c((const uint8_t *)&hdr, sizeof(hdr));

    size_t total_size = sizeof(hdr) + hdr.payload_len;
    if (total_size > buf_cap)
        total_size = buf_cap;

    memcpy(out_buf, &hdr, sizeof(hdr));
    if (total_size > sizeof(hdr)) {
        memset(out_buf + sizeof(hdr), 0xAA, total_size - sizeof(hdr));
    }

    /* Apply 1 to 5 mutations */
    uint32_t num_muts = (uint32_t)((bf_fuzz_rand64(mut) % 5) + 1);
    for (uint32_t m = 0; m < num_muts; ++m) {
        bf_fuzz_mutate_buffer(mut, out_buf, total_size);
    }

    *out_len = total_size;
}

bf_status_t bf_fuzz_run_wal_target(bf_fuzz_mutator_t *mut, uint64_t iterations,
                                   bf_fuzz_stats_t *out_stats)
{
    if (mut == NULL || out_stats == NULL || iterations == 0) {
        return BF_ERR_INVALID_ARG;
    }

    memset(out_stats, 0, sizeof(*out_stats));
    struct timespec ts_start, ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    uint8_t rec_buf[sizeof(bf_wal_record_header_t) + 4096];

    for (uint64_t i = 0; i < iterations; ++i) {
        size_t rec_len = 0;
        bf_fuzz_gen_wal_record(mut, rec_buf, sizeof(rec_buf), &rec_len);

        out_stats->iterations++;

        if (rec_len < sizeof(bf_wal_record_header_t)) {
            out_stats->errors_handled++;
            continue;
        }

        bf_wal_record_header_t hdr;
        memcpy(&hdr, rec_buf, sizeof(hdr));

        /* Verify Header CRC check invariant */
        uint32_t saved_crc = hdr.header_crc32;
        hdr.header_crc32 = 0;
        uint32_t computed_crc = bf_crc32c((const uint8_t *)&hdr, sizeof(hdr));

        if (computed_crc != saved_crc) {
            /* Corrupted header successfully caught by integrity engine */
            out_stats->errors_handled++;
        } else if (hdr.type < BF_WAL_REC_TX_BEGIN || hdr.type > BF_WAL_REC_CHECKPOINT) {
            /* Invalid record type detected */
            out_stats->errors_handled++;
        } else {
            out_stats->inputs_valid++;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    out_stats->elapsed_sec = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                             (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    if (out_stats->elapsed_sec > 0.0) {
        out_stats->iterations_per_sec = (double)out_stats->iterations / out_stats->elapsed_sec;
    }

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* Fuzz Target: NVMe SQE Command Parsing                                      */
/* ========================================================================== */

void bf_fuzz_gen_nvme_sqe(bf_fuzz_mutator_t *mut, bf_nvme_sqe_t *out_sqe)
{
    if (mut == NULL || out_sqe == NULL)
        return;

    memset(out_sqe, 0, sizeof(*out_sqe));
    out_sqe->opcode = (uint8_t)(bf_fuzz_rand64(mut) & 0xFFU);
    out_sqe->command_id = (uint16_t)(bf_fuzz_rand64(mut) & 0xFFFFU);
    out_sqe->nsid = (uint32_t)(bf_fuzz_rand64(mut) % 5); /* NSID 0..4 */
    out_sqe->slba = bf_fuzz_rand64(mut);
    out_sqe->length = (uint16_t)(bf_fuzz_rand64(mut) & 0xFFU);
    out_sqe->prp1 = bf_fuzz_rand64(mut);
    out_sqe->prp2 = bf_fuzz_rand64(mut);

    /* Occasionally mutate raw 64 bytes */
    if ((bf_fuzz_rand64(mut) % 2) == 0) {
        bf_fuzz_mutate_buffer(mut, (uint8_t *)out_sqe, sizeof(*out_sqe));
    }
}

bf_status_t bf_fuzz_run_nvme_target(bf_fuzz_mutator_t *mut, uint64_t iterations,
                                    bf_fuzz_stats_t *out_stats)
{
    if (mut == NULL || out_stats == NULL || iterations == 0) {
        return BF_ERR_INVALID_ARG;
    }

    memset(out_stats, 0, sizeof(*out_stats));
    struct timespec ts_start, ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    bf_nvme_ctrl_t *ctrl = NULL;
    if (bf_nvme_ctrl_create(&ctrl) != BF_STATUS_OK) {
        return BF_ERR_INTERNAL;
    }

    /* Create IO queue pair 1 */
    if (bf_nvme_ctrl_create_io_qp(ctrl, 1, 64) != BF_STATUS_OK) {
        bf_nvme_ctrl_destroy(ctrl);
        return BF_ERR_INTERNAL;
    }

    for (uint64_t i = 0; i < iterations; ++i) {
        bf_nvme_sqe_t sqe;
        bf_fuzz_gen_nvme_sqe(mut, &sqe);

        out_stats->iterations++;

        /* Test submission across valid and invalid queues (0..3, where only 1 is active) */
        uint16_t qid = (uint16_t)(bf_fuzz_rand64(mut) % 4);
        bf_status_t st = bf_nvme_ctrl_submit_io(ctrl, qid, &sqe);
        if (st == BF_STATUS_OK) {
            out_stats->inputs_valid++;
            /* Drain completion */
            bf_nvme_cqe_t cqe;
            (void)bf_nvme_ctrl_poll_cq(ctrl, qid, &cqe);
        } else {
            /* Inactive queue or invalid QID caught gracefully */
            out_stats->errors_handled++;
        }
    }

    bf_nvme_ctrl_destroy(ctrl);

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    out_stats->elapsed_sec = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                             (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    if (out_stats->elapsed_sec > 0.0) {
        out_stats->iterations_per_sec = (double)out_stats->iterations / out_stats->elapsed_sec;
    }

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* Fuzz Target: CLI Argument Parser                                           */
/* ========================================================================== */

bf_status_t bf_fuzz_run_argparse_target(bf_fuzz_mutator_t *mut, uint64_t iterations,
                                        bf_fuzz_stats_t *out_stats)
{
    if (mut == NULL || out_stats == NULL || iterations == 0) {
        return BF_ERR_INVALID_ARG;
    }

    memset(out_stats, 0, sizeof(*out_stats));
    struct timespec ts_start, ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);

    /* Redirect stderr to /dev/null during fuzzing to avoid console flood */
    int null_fd = open("/dev/null", O_WRONLY);
    int saved_stderr = -1;
    if (null_fd >= 0) {
        saved_stderr = dup(STDERR_FILENO);
        (void)dup2(null_fd, STDERR_FILENO);
        (void)close(null_fd);
    }

    static const char *fuzz_tokens[] = {"--config",
                                        "-c",
                                        "test.conf",
                                        "--workers",
                                        "-w",
                                        "4",
                                        "invalid_num",
                                        "--json",
                                        "-j",
                                        "--verbose",
                                        "-v",
                                        "--help",
                                        "-h",
                                        "--version",
                                        "-V",
                                        "--",
                                        "-",
                                        "",
                                        "random_arg",
                                        "--long-unknown-option",
                                        "99999999999999999999",
                                        "-12345",
                                        "0",
                                        "1.2345",
                                        "--sub",
                                        "server",
                                        "bench"};
    size_t num_tokens = sizeof(fuzz_tokens) / sizeof(fuzz_tokens[0]);

    for (uint64_t i = 0; i < iterations; ++i) {
        out_stats->iterations++;

        bf_argparser_t parser;
        bf_argparse_init(&parser, "fuzz_app", "Fuzz Parser", "1.0");

        bool flag1 = false, flag2 = false;
        const char *str1 = NULL;
        int64_t int1 = 0;
        double dbl1 = 0.0;

        (void)bf_argparse_add_flag(&parser, 'j', "json", "JSON flag", &flag1);
        (void)bf_argparse_add_flag(&parser, 'v', "verbose", "Verbose flag", &flag2);
        (void)bf_argparse_add_string(&parser, 'c', "config", "Config path", &str1, false);
        (void)bf_argparse_add_int(&parser, 'w', "workers", "Worker count", &int1, false);
        (void)bf_argparse_add_double(&parser, 't', "thresh", "Threshold", &dbl1, false);

        /* Construct random argv with 1 to 5 tokens */
        int argc = (int)((bf_fuzz_rand64(mut) % 5) + 1);
        char *fuzz_argv[8];
        fuzz_argv[0] = (char *)"fuzz_app";
        for (int a = 1; a < argc; ++a) {
            size_t t_idx = (size_t)(bf_fuzz_rand64(mut) % num_tokens);
            fuzz_argv[a] = (char *)fuzz_tokens[t_idx];
        }

        int sub_idx = -1;
        bf_status_t st = bf_argparse_parse(&parser, argc, fuzz_argv, &sub_idx);
        if (st == BF_STATUS_OK) {
            out_stats->inputs_valid++;
        } else {
            out_stats->errors_handled++;
        }
    }

    if (saved_stderr >= 0) {
        (void)dup2(saved_stderr, STDERR_FILENO);
        (void)close(saved_stderr);
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    out_stats->elapsed_sec = (double)(ts_end.tv_sec - ts_start.tv_sec) +
                             (double)(ts_end.tv_nsec - ts_start.tv_nsec) / 1e9;
    if (out_stats->elapsed_sec > 0.0) {
        out_stats->iterations_per_sec = (double)out_stats->iterations / out_stats->elapsed_sec;
    }

    return BF_STATUS_OK;
}
