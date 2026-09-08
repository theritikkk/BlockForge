/**
 * @file linux_internals.h
 * @brief ISO C17 in-memory models and simulation of Linux kernel storage primitives.
 *
 * Models:
 *   - struct bio & bio_vec (Scatter-gather I/O descriptors & bio splitting)
 *   - blk-mq two-tier queues (Per-CPU software staging ctx & hardware dispatch hctx)
 *   - NVMe Protocol (Strict 64-byte SQE, 16-byte CQE, Phase Tag polling, PRP addressing)
 */

#ifndef BLOCKFORGE_LINUX_INTERNALS_H
#define BLOCKFORGE_LINUX_INTERNALS_H

#include <stdbool.h>
#include <stdint.h>
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Block Layer Constants & Operation Flags (Mirroring Linux linux/blk_types.h) */
/* ========================================================================== */

#define BF_REQ_OP_READ         (1U << 0)
#define BF_REQ_OP_WRITE        (1U << 1)
#define BF_REQ_OP_FLUSH        (1U << 2)
#define BF_REQ_SYNC            (1U << 3)
#define BF_REQ_FUA             (1U << 4)

#ifndef BF_PAGE_SIZE
#define BF_PAGE_SIZE           4096U
#endif
#define BF_MAX_BVECS           64U

/* ========================================================================== */
/* 1. Scatter-Gather Vector: struct bio_vec                                    */
/* ========================================================================== */

/**
 * @brief Scatter-gather segment pointing into a physical page frame.
 */
typedef struct bf_kernel_bvec {
    void    *bv_page;     /**< Pointer to physical / simulated page frame */
    uint32_t bv_len;      /**< Length of segment in bytes */
    uint32_t bv_offset;   /**< Byte offset within page frame */
} bf_kernel_bvec_t;

/* ========================================================================== */
/* 2. Block I/O Descriptor: struct bio                                        */
/* ========================================================================== */

struct bf_kernel_bio;
typedef void (*bf_bio_end_io_fn)(struct bf_kernel_bio *bio, bf_status_t status);

/**
 * @brief Block I/O descriptor representing an active I/O transfer.
 */
typedef struct bf_kernel_bio {
    uint64_t               bi_sector;     /**< Target logical sector (512-byte units) */
    uint32_t               bi_size;       /**< Total I/O size remaining in bytes */
    uint32_t               bi_opf;        /**< Operation & flags (BF_REQ_OP_*) */
    bf_status_t            bi_status;     /**< Completion status */
    uint16_t               bi_vcnt;       /**< Number of active bio_vec elements */
    uint16_t               bi_max_vecs;   /**< Maximum allocated vector capacity */
    bf_kernel_bvec_t      *bi_io_vec;     /**< Pointer to array of scatter-gather segments */
    bf_bio_end_io_fn       bi_end_io;     /**< Bottom-half completion callback */
    void                  *bi_private;    /**< Context pointer passed to callback */
    struct bf_kernel_bio  *bi_parent;     /**< Parent bio if this was created via bio_split */
    uint32_t               bi_split_cnt;  /**< Child bio completion counter */
    struct bf_kernel_bio  *bi_next;       /**< Chaining pointer for request lists */
} bf_kernel_bio_t;

/* ========================================================================== */
/* 3. Staged Block Request: struct request                                    */
/* ========================================================================== */

/**
 * @brief High-level elevator request containing one or more merged bios.
 */
typedef struct bf_kernel_request {
    uint32_t           tag;           /**< Hardware command tag */
    uint32_t           hctx_idx;      /**< Hardware dispatch queue index */
    uint32_t           cpu_origin;    /**< Originating CPU core ID */
    uint64_t           sector;        /**< Starting sector */
    uint32_t           nr_sectors;    /**< Total contiguous sectors */
    uint32_t           bi_opf;        /**< Operation flags */
    bf_kernel_bio_t   *bio_head;      /**< Head of chained bio list */
    bf_kernel_bio_t   *bio_tail;      /**< Tail of chained bio list */
    uint32_t           nr_bios;       /**< Count of merged bios */
} bf_kernel_request_t;

/* ========================================================================== */
/* 4. NVMe Protocol Descriptors: 64B SQE & 16B CQE                            */
/* ========================================================================== */

/**
 * @brief NVMe Submission Queue Entry (SQE).
 * Must be strictly 64 bytes to fit exactly in one CPU cache line.
 */
typedef struct __attribute__((packed)) bf_nvme_sqe {
    uint8_t   opcode;             /**< Command Opcode (0x01=Write, 0x02=Read, 0x09=Flush) */
    uint8_t   flags;              /**< Fused operation & flags */
    uint16_t  command_id;         /**< Host command ID / Tag */
    uint32_t  nsid;               /**< Namespace ID (typically 1) */
    uint64_t  rsvd2;              /**< Reserved */
    uint64_t  mptr;               /**< Metadata pointer */
    uint64_t  prp1;               /**< Physical Region Page 1 address */
    uint64_t  prp2;               /**< Physical Region Page 2 address or PRP List pointer */
    uint64_t  slba;               /**< Starting LBA (64-bit) */
    uint16_t  length;             /**< Number of logical blocks (0-based) */
    uint16_t  control;            /**< Control flags (FUA, etc.) */
    uint32_t  dsmgmt;             /**< Dataset management */
    uint32_t  reftag;             /**< Reference tag */
    uint16_t  apptag;             /**< Application tag */
    uint16_t  appmask;            /**< Application tag mask */
} bf_nvme_sqe_t;

_Static_assert(sizeof(bf_nvme_sqe_t) == 64, "NVMe SQE must be exactly 64 bytes");

/**
 * @brief NVMe Completion Queue Entry (CQE).
 * Must be strictly 16 bytes.
 */
typedef struct __attribute__((packed)) bf_nvme_cqe {
    uint32_t  result;             /**< Command-specific result */
    uint32_t  rsvd;               /**< Reserved */
    uint16_t  sq_head;            /**< Submission Queue Head pointer */
    uint16_t  sq_id;              /**< Submission Queue ID */
    uint16_t  command_id;         /**< Matches SQE command_id */
    uint16_t  status;             /**< Status Code & Phase Tag (bit 0) */
} bf_nvme_cqe_t;

_Static_assert(sizeof(bf_nvme_cqe_t) == 16, "NVMe CQE must be exactly 16 bytes");

/* ========================================================================== */
/* 5. Simulation Engine Types & APIs                                          */
/* ========================================================================== */

typedef struct bf_blk_mq_sim bf_blk_mq_sim_t;

/**
 * @brief Allocates and initializes a new struct bio.
 */
BF_WARN_UNUSED
bf_status_t bf_bio_create(uint64_t sector,
                          uint32_t opf,
                          uint16_t max_vecs,
                          bf_kernel_bio_t **out_bio);

/**
 * @brief Appends a page segment to a bio.
 */
BF_WARN_UNUSED
bf_status_t bf_bio_add_page(bf_kernel_bio_t *bio,
                            void *page_addr,
                            uint32_t len,
                            uint32_t offset);

/**
 * @brief Splits a bio into two bios when exceeding controller max sector bounds.
 */
BF_WARN_UNUSED
bf_status_t bf_bio_split(bf_kernel_bio_t *bio,
                         uint32_t split_bytes,
                         bf_kernel_bio_t **out_split);

/**
 * @brief Invokes the bio completion callback and frees child resources.
 */
void bf_bio_endio(bf_kernel_bio_t *bio, bf_status_t status);

/**
 * @brief Destroys an unsubmitted bio and its vectors.
 */
void bf_bio_destroy(bf_kernel_bio_t *bio);

/**
 * @brief Allocates and initializes a Multi-Queue (blk-mq) simulation engine.
 */
BF_WARN_UNUSED
bf_status_t bf_blk_mq_sim_create(uint32_t nr_cpus,
                                 uint32_t nr_hw_queues,
                                 uint32_t queue_depth,
                                 bf_blk_mq_sim_t **out_sim);

/**
 * @brief Submits a bio to the calling CPU's blk_mq_ctx software staging queue.
 */
BF_WARN_UNUSED
bf_status_t bf_blk_mq_sim_submit(bf_blk_mq_sim_t *sim,
                                 uint32_t cpu_id,
                                 bf_kernel_bio_t *bio,
                                 uint32_t *out_tag);

/**
 * @brief Dispatches queued requests from hardware queue to a 64B NVMe SQE.
 */
BF_WARN_UNUSED
bf_status_t bf_blk_mq_sim_dispatch(bf_blk_mq_sim_t *sim,
                                   uint32_t hctx_idx,
                                   bf_nvme_sqe_t *out_sqe);

/**
 * @brief Completes a command in the controller and writes a 16B CQE with Phase tag.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_sim_complete(bf_blk_mq_sim_t *sim,
                                 uint32_t hctx_idx,
                                 uint16_t command_id,
                                 bf_nvme_cqe_t *out_cqe);

/**
 * @brief Polls a completion queue entry using the Phase Tag inversion algorithm.
 */
BF_WARN_UNUSED
bool bf_nvme_sim_poll_cqe(bf_blk_mq_sim_t *sim,
                          uint32_t hctx_idx,
                          bf_nvme_cqe_t *out_cqe);

/**
 * @brief Destroys the blk-mq simulation engine.
 */
void bf_blk_mq_sim_destroy(bf_blk_mq_sim_t *sim);

/**
 * @brief Prints an exhaustive layout inspection report for all Linux storage structures.
 */
void bf_linux_internals_inspect_layouts(void);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_LINUX_INTERNALS_H */
