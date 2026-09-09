/**
 * @file fuzz.h
 * @brief Fuzzing and Mutation Subsystem for BlockForge Storage Engine.
 *
 * Provides high-speed pseudo-random mutation strategies (bit flips, byte overwrites,
 * boundary value injections, integer boundary cases, truncation) and test harness
 * runners for fuzzing WAL records, NVMe SQEs, CLI arguments, and block I/O requests.
 */

#ifndef BLOCKFORGE_FUZZ_H
#define BLOCKFORGE_FUZZ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"
#include "blockforge/nvme_emulation.h"
#include "blockforge/wal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum bf_fuzz_mutation_strategy {
    BF_FUZZ_MUT_BIT_FLIP       = 0, /**< Flip 1-4 bits in buffer */
    BF_FUZZ_MUT_BYTE_RANDOM    = 1, /**< Replace byte with random value */
    BF_FUZZ_MUT_BYTE_BOUNDARY  = 2, /**< Replace with 0x00, 0xFF, 0x7F, 0x80 */
    BF_FUZZ_MUT_INT_BOUNDARY   = 3, /**< Inject 0, 1, -1, INT32_MAX, UINT64_MAX */
    BF_FUZZ_MUT_BYTE_SWAP      = 4, /**< Swap two adjacent or random bytes */
    BF_FUZZ_MUT_TRUNCATE       = 5  /**< Truncate or shrink buffer */
} bf_fuzz_mutation_strategy_t;

typedef struct bf_fuzz_mutator {
    uint64_t state;         /**< PRNG state (xorshift64star) */
    uint64_t total_mutations;
} bf_fuzz_mutator_t;

typedef struct bf_fuzz_stats {
    uint64_t iterations;
    uint64_t crashes_detected;
    uint64_t errors_handled;
    uint64_t inputs_valid;
    double   elapsed_sec;
    double   iterations_per_sec;
} bf_fuzz_stats_t;

/**
 * @brief Initializes a deterministic pseudo-random mutator with a seed.
 */
void bf_fuzz_mutator_init(bf_fuzz_mutator_t *mut, uint64_t seed);

/**
 * @brief Generates next 64-bit pseudo-random number using xorshift64star.
 */
uint64_t bf_fuzz_rand64(bf_fuzz_mutator_t *mut);

/**
 * @brief Mutates a raw byte buffer in-place using random or specified strategy.
 *
 * @param mut Mutator instance.
 * @param buf Target byte buffer.
 * @param len Buffer length in bytes.
 */
void bf_fuzz_mutate_buffer(bf_fuzz_mutator_t *mut, uint8_t *buf, size_t len);

/**
 * @brief Generates a mutated WAL record in the destination buffer.
 */
void bf_fuzz_gen_wal_record(bf_fuzz_mutator_t *mut,
                            uint8_t *out_buf,
                            size_t buf_cap,
                            size_t *out_len);

/**
 * @brief Generates a mutated 64-byte NVMe SQE command descriptor.
 */
void bf_fuzz_gen_nvme_sqe(bf_fuzz_mutator_t *mut, bf_nvme_sqe_t *out_sqe);

/**
 * @brief Runs fuzz test against WAL binary decoding engine.
 *
 * @param mut Mutator instance.
 * @param iterations Number of mutated WAL records to test.
 * @param out_stats Pointer to receive execution statistics.
 * @return BF_STATUS_OK if no unexpected crashes occurred.
 */
BF_WARN_UNUSED
bf_status_t bf_fuzz_run_wal_target(bf_fuzz_mutator_t *mut,
                                   uint64_t iterations,
                                   bf_fuzz_stats_t *out_stats);

/**
 * @brief Runs fuzz test against NVMe controller submission engine.
 *
 * @param mut Mutator instance.
 * @param iterations Number of mutated SQEs to test.
 * @param out_stats Pointer to receive execution statistics.
 * @return BF_STATUS_OK if no unexpected crashes occurred.
 */
BF_WARN_UNUSED
bf_status_t bf_fuzz_run_nvme_target(bf_fuzz_mutator_t *mut,
                                    uint64_t iterations,
                                    bf_fuzz_stats_t *out_stats);

/**
 * @brief Runs fuzz test against CLI argument parser with random option strings.
 *
 * @param mut Mutator instance.
 * @param iterations Number of mutated command line inputs to test.
 * @param out_stats Pointer to receive execution statistics.
 * @return BF_STATUS_OK if no unexpected crashes occurred.
 */
BF_WARN_UNUSED
bf_status_t bf_fuzz_run_argparse_target(bf_fuzz_mutator_t *mut,
                                        uint64_t iterations,
                                        bf_fuzz_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_FUZZ_H */
