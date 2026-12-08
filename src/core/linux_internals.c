/**
 * @file linux_internals.c
 * @brief Implementation of Linux storage internals simulation and layout engine.
 */

#include "blockforge/linux_internals.h"

#include <inttypes.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== */
/* 1. struct bio & bio_vec Operations                                         */
/* ========================================================================== */

bf_status_t bf_bio_create(uint64_t sector,
                          uint32_t opf,
                          uint16_t max_vecs,
                          bf_kernel_bio_t **out_bio)
{
    if (out_bio == NULL || max_vecs == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    bf_kernel_bio_t *bio = (bf_kernel_bio_t *)calloc(1U, sizeof(bf_kernel_bio_t));
    if (bio == NULL) {
        return BF_ERR_NO_MEM;
    }

    bio->bi_io_vec = (bf_kernel_bvec_t *)calloc(max_vecs, sizeof(bf_kernel_bvec_t));
    if (bio->bi_io_vec == NULL) {
        free(bio);
        return BF_ERR_NO_MEM;
    }

    bio->bi_sector = sector;
    bio->bi_opf = opf;
    bio->bi_max_vecs = max_vecs;
    bio->bi_vcnt = 0U;
    bio->bi_size = 0U;
    bio->bi_status = BF_STATUS_OK;
    bio->bi_split_cnt = 1U; /* 1 reference for itself */

    *out_bio = bio;
    return BF_STATUS_OK;
}

bf_status_t bf_bio_add_page(bf_kernel_bio_t *bio,
                            void *page_addr,
                            uint32_t len,
                            uint32_t offset)
{
    if (bio == NULL || page_addr == NULL || len == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if (bio->bi_vcnt >= bio->bi_max_vecs) {
        return BF_ERR_BUSY;
    }

    bf_kernel_bvec_t *bvec = &bio->bi_io_vec[bio->bi_vcnt];
    bvec->bv_page = page_addr;
    bvec->bv_len = len;
    bvec->bv_offset = offset;

    bio->bi_vcnt++;
    bio->bi_size += len;

    return BF_STATUS_OK;
}

bf_status_t bf_bio_split(bf_kernel_bio_t *bio,
                         uint32_t split_bytes,
                         bf_kernel_bio_t **out_split)
{
    if (bio == NULL || out_split == NULL || split_bytes == 0U || split_bytes >= bio->bi_size) {
        return BF_ERR_INVALID_ARG;
    }

    bf_kernel_bio_t *child = NULL;
    bf_status_t status = bf_bio_create(bio->bi_sector, bio->bi_opf, bio->bi_max_vecs, &child);
    if (status != BF_STATUS_OK) {
        return status;
    }

    uint32_t accumulated = 0U;
    uint16_t child_vecs = 0U;

    for (uint16_t i = 0U; i < bio->bi_vcnt; i++) {
        bf_kernel_bvec_t *bv = &bio->bi_io_vec[i];
        if (accumulated + bv->bv_len <= split_bytes) {
            child->bi_io_vec[child_vecs++] = *bv;
            accumulated += bv->bv_len;
        } else {
            uint32_t take = split_bytes - accumulated;
            child->bi_io_vec[child_vecs].bv_page = bv->bv_page;
            child->bi_io_vec[child_vecs].bv_len = take;
            child->bi_io_vec[child_vecs].bv_offset = bv->bv_offset;
            child_vecs++;

            /* Adjust remainder in parent */
            bv->bv_page = (void *)((uintptr_t)bv->bv_page + take);
            bv->bv_len -= take;
            bv->bv_offset += take;
            accumulated += take;
            break;
        }
    }

    child->bi_vcnt = child_vecs;
    child->bi_size = split_bytes;
    child->bi_parent = bio;

    /* Advance parent sector offset, reduce size, and increment remaining count */
    uint64_t sectors_transferred = split_bytes / BF_SECTOR_SIZE;
    bio->bi_sector += sectors_transferred;
    bio->bi_size -= split_bytes;
    bio->bi_split_cnt++; /* Extra reference for the child */

    *out_split = child;
    return BF_STATUS_OK;
}

void bf_bio_endio(bf_kernel_bio_t *bio, bf_status_t status)
{
    if (bio == NULL) {
        return;
    }

    bio->bi_status = status;

    if (bio->bi_parent != NULL) {
        bf_kernel_bio_t *parent = bio->bi_parent;
        if (status != BF_STATUS_OK) {
            parent->bi_status = status;
        }

        /* Destroy child bio */
        bf_bio_destroy(bio);

        /* Decrement reference on parent */
        if (parent->bi_split_cnt > 0U) {
            parent->bi_split_cnt--;
        }

        if (parent->bi_split_cnt == 0U && parent->bi_end_io != NULL) {
            parent->bi_end_io(parent, parent->bi_status);
        }
    } else {
        if (bio->bi_split_cnt > 0U) {
            bio->bi_split_cnt--;
        }
        if (bio->bi_split_cnt == 0U && bio->bi_end_io != NULL) {
            bio->bi_end_io(bio, status);
        }
    }
}

void bf_bio_destroy(bf_kernel_bio_t *bio)
{
    if (bio == NULL) {
        return;
    }
    if (bio->bi_io_vec != NULL) {
        free(bio->bi_io_vec);
        bio->bi_io_vec = NULL;
    }
    free(bio);
}

/* ========================================================================== */
/* 2. blk-mq Multi-Queue Simulation Structure                                 */
/* ========================================================================== */

typedef struct bf_blk_mq_ctx {
    uint32_t             cpu_id;
    uint32_t             hctx_idx;
    uint32_t             queued_count;
    bf_kernel_request_t *staged_rq;
} bf_blk_mq_ctx_t;

typedef struct bf_blk_mq_hw_ctx {
    uint32_t             hctx_idx;
    uint32_t             queue_depth;
    uint32_t             dispatched_count;
    uint32_t             sq_head;
    uint32_t             sq_tail;
    uint32_t             cq_head;
    uint32_t             cq_tail;
    uint8_t              controller_phase;
    uint8_t              host_expected_phase;
    bf_nvme_sqe_t       *sq_ring;
    bf_nvme_cqe_t       *cq_ring;
    bf_kernel_request_t *pending_reqs;
} bf_blk_mq_hw_ctx_t;

struct bf_blk_mq_sim {
    uint32_t             nr_cpus;
    uint32_t             nr_hw_queues;
    uint32_t             queue_depth;
    uint32_t             next_tag;
    bf_blk_mq_ctx_t     *ctx_array;
    bf_blk_mq_hw_ctx_t  *hctx_array;
    bf_kernel_request_t *requests_by_tag;
};

bf_status_t bf_blk_mq_sim_create(uint32_t nr_cpus,
                                 uint32_t nr_hw_queues,
                                 uint32_t queue_depth,
                                 bf_blk_mq_sim_t **out_sim)
{
    if (out_sim == NULL || nr_cpus == 0U || nr_hw_queues == 0U || queue_depth == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    bf_blk_mq_sim_t *sim = (bf_blk_mq_sim_t *)calloc(1U, sizeof(bf_blk_mq_sim_t));
    if (sim == NULL) {
        return BF_ERR_NO_MEM;
    }

    sim->nr_cpus = nr_cpus;
    sim->nr_hw_queues = nr_hw_queues;
    sim->queue_depth = queue_depth;
    sim->next_tag = 1U;

    sim->ctx_array = (bf_blk_mq_ctx_t *)calloc(nr_cpus, sizeof(bf_blk_mq_ctx_t));
    sim->hctx_array = (bf_blk_mq_hw_ctx_t *)calloc(nr_hw_queues, sizeof(bf_blk_mq_hw_ctx_t));
    sim->requests_by_tag = (bf_kernel_request_t *)calloc(queue_depth * nr_hw_queues + 1U,
                                                         sizeof(bf_kernel_request_t));

    if (sim->ctx_array == NULL || sim->hctx_array == NULL || sim->requests_by_tag == NULL) {
        bf_blk_mq_sim_destroy(sim);
        return BF_ERR_NO_MEM;
    }

    /* Initialize per-CPU software staging queues */
    for (uint32_t c = 0U; c < nr_cpus; c++) {
        sim->ctx_array[c].cpu_id = c;
        sim->ctx_array[c].hctx_idx = c % nr_hw_queues; /* Round-robin NUMA mapping */
    }

    /* Initialize hardware dispatch queues and NVMe rings */
    for (uint32_t h = 0U; h < nr_hw_queues; h++) {
        bf_blk_mq_hw_ctx_t *hctx = &sim->hctx_array[h];
        hctx->hctx_idx = h;
        hctx->queue_depth = queue_depth;
        hctx->controller_phase = 1U;
        hctx->host_expected_phase = 1U;

        hctx->sq_ring = (bf_nvme_sqe_t *)calloc(queue_depth, sizeof(bf_nvme_sqe_t));
        hctx->cq_ring = (bf_nvme_cqe_t *)calloc(queue_depth, sizeof(bf_nvme_cqe_t));
        hctx->pending_reqs = (bf_kernel_request_t *)calloc(queue_depth, sizeof(bf_kernel_request_t));

        if (hctx->sq_ring == NULL || hctx->cq_ring == NULL || hctx->pending_reqs == NULL) {
            bf_blk_mq_sim_destroy(sim);
            return BF_ERR_NO_MEM;
        }
    }

    *out_sim = sim;
    return BF_STATUS_OK;
}

bf_status_t bf_blk_mq_sim_submit(bf_blk_mq_sim_t *sim,
                                 uint32_t cpu_id,
                                 bf_kernel_bio_t *bio,
                                 uint32_t *out_tag)
{
    if (sim == NULL || bio == NULL || cpu_id >= sim->nr_cpus) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t tag = sim->next_tag++;
    if (sim->next_tag >= sim->queue_depth * sim->nr_hw_queues) {
        sim->next_tag = 1U;
    }

    bf_blk_mq_ctx_t *ctx = &sim->ctx_array[cpu_id];
    uint32_t hctx_idx = ctx->hctx_idx;

    bf_kernel_request_t *req = &sim->requests_by_tag[tag];
    memset(req, 0, sizeof(bf_kernel_request_t));
    req->tag = tag;
    req->hctx_idx = hctx_idx;
    req->cpu_origin = cpu_id;
    req->bio_head = bio;
    req->bio_tail = bio;
    req->nr_bios = 1U;
    req->sector = bio->bi_sector;
    req->nr_sectors = bio->bi_size / BF_SECTOR_SIZE;
    req->bi_opf = bio->bi_opf;

    ctx->staged_rq = req;
    ctx->queued_count++;

    if (out_tag != NULL) {
        *out_tag = tag;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_blk_mq_sim_dispatch(bf_blk_mq_sim_t *sim,
                                   uint32_t hctx_idx,
                                   bf_nvme_sqe_t *out_sqe)
{
    if (sim == NULL || hctx_idx >= sim->nr_hw_queues) {
        return BF_ERR_INVALID_ARG;
    }

    bf_blk_mq_hw_ctx_t *hctx = &sim->hctx_array[hctx_idx];

    /* Look for staged requests from CPUs mapped to this hardware queue */
    bf_kernel_request_t *req = NULL;
    for (uint32_t c = 0U; c < sim->nr_cpus; c++) {
        if (sim->ctx_array[c].hctx_idx == hctx_idx && sim->ctx_array[c].staged_rq != NULL) {
            req = sim->ctx_array[c].staged_rq;
            sim->ctx_array[c].staged_rq = NULL;
            break;
        }
    }

    if (req == NULL) {
        return BF_ERR_NOT_FOUND;
    }

    /* Translate struct request into 64-byte NVMe Submission Queue Entry */
    uint32_t slot = hctx->sq_tail % hctx->queue_depth;
    bf_nvme_sqe_t *sqe = &hctx->sq_ring[slot];
    memset(sqe, 0, sizeof(bf_nvme_sqe_t));

    sqe->opcode = (uint8_t)((req->bi_opf & BF_REQ_OP_WRITE) ? 0x01U : 0x02U);
    sqe->command_id = (uint16_t)req->tag;
    sqe->nsid = 1U;
    sqe->slba = req->sector / (BF_PAGE_SIZE / BF_SECTOR_SIZE); /* Convert 512B sectors to 4KB blocks */
    uint32_t num_blocks = (uint32_t)(((uint64_t)req->nr_sectors * BF_SECTOR_SIZE) / BF_PAGE_SIZE);
    sqe->length = (uint16_t)((num_blocks > 0U) ? (num_blocks - 1U) : 0U);

    if (req->bi_opf & BF_REQ_FUA) {
        sqe->control = 0x4000U; /* FUA bit */
    }

    /* Setup PRP addresses from scatter-gather bio_vec */
    if (req->bio_head != NULL && req->bio_head->bi_vcnt > 0U) {
        sqe->prp1 = (uint64_t)(uintptr_t)req->bio_head->bi_io_vec[0].bv_page;
        if (req->bio_head->bi_vcnt > 1U) {
            sqe->prp2 = (uint64_t)(uintptr_t)req->bio_head->bi_io_vec[1].bv_page;
        }
    }

    /* Store in hardware queue slot */
    hctx->pending_reqs[slot] = *req;
    hctx->sq_tail = (hctx->sq_tail + 1U) % hctx->queue_depth;
    hctx->dispatched_count++;

    if (out_sqe != NULL) {
        *out_sqe = *sqe;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_sim_complete(bf_blk_mq_sim_t *sim,
                                 uint32_t hctx_idx,
                                 uint16_t command_id,
                                 bf_nvme_cqe_t *out_cqe)
{
    if (sim == NULL || hctx_idx >= sim->nr_hw_queues) {
        return BF_ERR_INVALID_ARG;
    }

    bf_blk_mq_hw_ctx_t *hctx = &sim->hctx_array[hctx_idx];
    uint32_t slot = hctx->cq_tail;

    bf_nvme_cqe_t *cqe = &hctx->cq_ring[slot];
    memset(cqe, 0, sizeof(bf_nvme_cqe_t));

    cqe->result = 0U;
    cqe->sq_head = (uint16_t)hctx->sq_head;
    cqe->sq_id = (uint16_t)hctx_idx;
    cqe->command_id = command_id;

    /* Set Phase Tag bit (bit 0) matching current controller phase */
    cqe->status = (uint16_t)(hctx->controller_phase & 0x01U);

    /* Advance CQ tail and toggle controller phase on wrap-around */
    hctx->cq_tail++;
    if (hctx->cq_tail >= hctx->queue_depth) {
        hctx->cq_tail = 0U;
        hctx->controller_phase ^= 1U; /* Invert Phase Tag bit on ring wrap */
    }

    /* Retrieve and complete original bio */
    if (command_id < sim->queue_depth * sim->nr_hw_queues + 1U) {
        bf_kernel_request_t *req = &sim->requests_by_tag[command_id];
        if (req->bio_head != NULL) {
            bf_bio_endio(req->bio_head, BF_STATUS_OK);
            req->bio_head = NULL;
        }
    }

    if (out_cqe != NULL) {
        *out_cqe = *cqe;
    }

    return BF_STATUS_OK;
}

bool bf_nvme_sim_poll_cqe(bf_blk_mq_sim_t *sim,
                          uint32_t hctx_idx,
                          bf_nvme_cqe_t *out_cqe)
{
    if (sim == NULL || hctx_idx >= sim->nr_hw_queues) {
        return false;
    }

    bf_blk_mq_hw_ctx_t *hctx = &sim->hctx_array[hctx_idx];
    uint32_t slot = hctx->cq_head;
    bf_nvme_cqe_t *cqe = &hctx->cq_ring[slot];

    /* Zero-MMIO Phase Tag check */
    uint8_t phase_bit = (uint8_t)(cqe->status & 0x01U);
    if (phase_bit != hctx->host_expected_phase) {
        return false; /* No new completion has arrived yet */
    }

    if (out_cqe != NULL) {
        *out_cqe = *cqe;
    }

    /* Advance host CQ head pointer */
    hctx->cq_head++;
    if (hctx->cq_head >= hctx->queue_depth) {
        hctx->cq_head = 0U;
        hctx->host_expected_phase ^= 1U; /* Invert host expected phase on wrap */
    }

    return true;
}

void bf_blk_mq_sim_destroy(bf_blk_mq_sim_t *sim)
{
    if (sim == NULL) {
        return;
    }

    if (sim->hctx_array != NULL) {
        for (uint32_t h = 0U; h < sim->nr_hw_queues; h++) {
            free(sim->hctx_array[h].sq_ring);
            free(sim->hctx_array[h].cq_ring);
            free(sim->hctx_array[h].pending_reqs);
        }
        free(sim->hctx_array);
    }

    free(sim->ctx_array);
    free(sim->requests_by_tag);
    free(sim);
}

/* ========================================================================== */
/* 3. Structural Layout & Cacheline Analysis Diagnostics                      */
/* ========================================================================== */

void bf_linux_internals_inspect_layouts(void)
{
    printf("\n================================================================================\n");
    printf("        LINUX STORAGE INTERNALS: DATA STRUCTURE MEMORY LAYOUT & SIZES           \n");
    printf("================================================================================\n");

    printf("| %-28s | %10s | %10s | %18s |\n",
           "Kernel Structure", "Size (B)", "Align (B)", "Cachelines (64B)");
    printf("|------------------------------|------------|------------|--------------------|\n");

    printf("| %-28s | %10zu | %10zu | %18.2f |\n",
           "struct bio_vec (bf_bvec_t)",
           sizeof(bf_kernel_bvec_t),
           alignof(bf_kernel_bvec_t),
           (double)sizeof(bf_kernel_bvec_t) / 64.0);

    printf("| %-28s | %10zu | %10zu | %18.2f |\n",
           "struct bio (bf_kernel_bio_t)",
           sizeof(bf_kernel_bio_t),
           alignof(bf_kernel_bio_t),
           (double)sizeof(bf_kernel_bio_t) / 64.0);

    printf("| %-28s | %10zu | %10zu | %18.2f |\n",
           "struct request (bf_request_t)",
           sizeof(bf_kernel_request_t),
           alignof(bf_kernel_request_t),
           (double)sizeof(bf_kernel_request_t) / 64.0);

    printf("| %-28s | %10zu | %10zu | %18.2f |\n",
           "NVMe SQE (bf_nvme_sqe_t)",
           sizeof(bf_nvme_sqe_t),
           alignof(bf_nvme_sqe_t),
           (double)sizeof(bf_nvme_sqe_t) / 64.0);

    printf("| %-28s | %10zu | %10zu | %18.2f |\n",
           "NVMe CQE (bf_nvme_cqe_t)",
           sizeof(bf_nvme_cqe_t),
           alignof(bf_nvme_cqe_t),
           (double)sizeof(bf_nvme_cqe_t) / 64.0);

    printf("================================================================================\n\n");

    printf("Detailed NVMe Submission Queue Entry (64 Bytes) Field Offsets:\n");
    printf("  [0x%02zx] opcode      (1 Byte)\n", offsetof(bf_nvme_sqe_t, opcode));
    printf("  [0x%02zx] flags       (1 Byte)\n", offsetof(bf_nvme_sqe_t, flags));
    printf("  [0x%02zx] command_id  (2 Bytes)\n", offsetof(bf_nvme_sqe_t, command_id));
    printf("  [0x%02zx] nsid        (4 Bytes)\n", offsetof(bf_nvme_sqe_t, nsid));
    printf("  [0x%02zx] rsvd2       (8 Bytes)\n", offsetof(bf_nvme_sqe_t, rsvd2));
    printf("  [0x%02zx] mptr        (8 Bytes)\n", offsetof(bf_nvme_sqe_t, mptr));
    printf("  [0x%02zx] prp1        (8 Bytes)\n", offsetof(bf_nvme_sqe_t, prp1));
    printf("  [0x%02zx] prp2        (8 Bytes)\n", offsetof(bf_nvme_sqe_t, prp2));
    printf("  [0x%02zx] slba        (8 Bytes)\n", offsetof(bf_nvme_sqe_t, slba));
    printf("  [0x%02zx] length      (2 Bytes)\n", offsetof(bf_nvme_sqe_t, length));
    printf("  [0x%02zx] control     (2 Bytes)\n", offsetof(bf_nvme_sqe_t, control));
    printf("  [0x%02zx] dsmgmt      (4 Bytes)\n", offsetof(bf_nvme_sqe_t, dsmgmt));
    printf("  [0x%02zx] reftag      (4 Bytes)\n", offsetof(bf_nvme_sqe_t, reftag));
    printf("  [0x%02zx] apptag      (2 Bytes)\n", offsetof(bf_nvme_sqe_t, apptag));
    printf("  [0x%02zx] appmask     (2 Bytes)\n", offsetof(bf_nvme_sqe_t, appmask));
    printf("  Total Size: %zu Bytes (Exactly 1 CPU Cacheline)\n\n", sizeof(bf_nvme_sqe_t));

    printf("Detailed NVMe Completion Queue Entry (16 Bytes) Field Offsets:\n");
    printf("  [0x%02zx] result      (4 Bytes)\n", offsetof(bf_nvme_cqe_t, result));
    printf("  [0x%02zx] rsvd        (4 Bytes)\n", offsetof(bf_nvme_cqe_t, rsvd));
    printf("  [0x%02zx] sq_head     (2 Bytes)\n", offsetof(bf_nvme_cqe_t, sq_head));
    printf("  [0x%02zx] sq_id       (2 Bytes)\n", offsetof(bf_nvme_cqe_t, sq_id));
    printf("  [0x%02zx] command_id  (2 Bytes)\n", offsetof(bf_nvme_cqe_t, command_id));
    printf("  [0x%02zx] status      (2 Bytes, bit 0 = Phase Tag)\n", offsetof(bf_nvme_cqe_t, status));
    printf("  Total Size: %zu Bytes (Exactly 1/4th CPU Cacheline, 4 CQEs per Cacheline)\n\n", sizeof(bf_nvme_cqe_t));
}
