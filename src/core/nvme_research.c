/**
 * @file nvme_research.c
 * @brief Implementation of NVMe 2.0 research track and hardware simulation engine.
 */

#include "blockforge/nvme_research.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BF_NVME_MAX_QUEUES 16U

/* ========================================================================== */
/* Internal Queue Pair & Controller State                                     */
/* ========================================================================== */

typedef struct bf_nvme_io_queue {
    bool           active;
    uint16_t       qid;
    uint16_t       depth;
    uint16_t       sq_tail;
    uint16_t       sq_head;
    uint16_t       cq_head;
    uint16_t       cq_tail;
    uint8_t        ctrl_phase;      /**< Phase tag written by controller (1 initially) */
    uint8_t        host_phase;      /**< Expected phase tag polled by host (1 initially) */
    bf_nvme_sqe_t *sqes;
    bf_nvme_cqe_t *cqes;
    uint64_t       sq_doorbells;
    uint64_t       cq_doorbells;
} bf_nvme_io_queue_t;

struct bf_nvme_ctrl {
    bf_nvme_bar_t      bar;
    bf_nvme_id_ctrl_t  id_ctrl;
    bf_nvme_id_ns_t    id_ns;
    bf_nvme_io_queue_t queues[BF_NVME_MAX_QUEUES];
    pthread_mutex_t    lock;
    uint64_t           total_sq_dbs;
    uint64_t           total_cq_dbs;
    uint64_t           total_batched_ios;
};

/* ========================================================================== */
/* Controller Lifecycle & Initialization                                      */
/* ========================================================================== */

/**
 * Fills a fixed-width NVMe Identify ASCII field. Per the NVMe spec these fields
 * are space-padded and not NUL-terminated.
 */
static void nvme_ascii_field(char *dst, size_t width, const char *src)
{
    size_t len = strlen(src);
    if (len > width) {
        len = width;
    }
    (void)memcpy(dst, src, len);
    (void)memset(dst + len, ' ', width - len);
}

bf_status_t bf_nvme_ctrl_create(bf_nvme_ctrl_t **out_ctrl)
{
    bf_nvme_ctrl_t *ctrl;
    int ret;

    if (out_ctrl == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    ctrl = (bf_nvme_ctrl_t *)calloc(1U, sizeof(*ctrl));
    if (ctrl == NULL) {
        return BF_ERR_NO_MEM;
    }

    ret = pthread_mutex_init(&ctrl->lock, NULL);
    if (ret != 0) {
        free(ctrl);
        return BF_ERR_INTERNAL;
    }

    /* 1. Setup PCIe BAR0 Registers */
    ctrl->bar.cap = (64ULL << 0) |       /* MQES: 64 entries (0-based: 63+1) */
                    (1ULL << 16) |       /* CQS: Contiguous Queues Required */
                    (0ULL << 24) |       /* TO: 500ms Ready timeout */
                    (0ULL << 32) |       /* MPSMIN: 4 KiB host page size */
                    (0ULL << 48);        /* CSS: NVM command set supported */
    ctrl->bar.vs  = 0x00020000U;         /* Version 2.0.0 */
    ctrl->bar.cc  = (1U << 0) |          /* EN: Controller Enable */
                    (0U << 4) |          /* CSS: NVM command set */
                    (0U << 7);           /* MPS: 4 KiB memory page size */
    ctrl->bar.csts = (1U << 0);          /* RDY: Controller Ready */
    ctrl->bar.aqa  = (31U << 16) | 31U;  /* ACQS: 32 entries, ASQS: 32 entries */
    ctrl->bar.asq  = 0x00001000ULL;      /* Simulated Admin SQ base physical address */
    ctrl->bar.acq  = 0x00002000ULL;      /* Simulated Admin CQ base physical address */

    /* 2. Setup Identify Controller Structure */
    ctrl->id_ctrl.vid = 0x1B36U;         /* Red Hat / QEMU PCI Vendor */
    ctrl->id_ctrl.ssvid = 0x1B36U;
    nvme_ascii_field(ctrl->id_ctrl.sn, sizeof(ctrl->id_ctrl.sn), "BF-NVME-20260908");
    nvme_ascii_field(ctrl->id_ctrl.mn, sizeof(ctrl->id_ctrl.mn), "BlockForge NVMe 2.0 High-Perf SSD");
    nvme_ascii_field(ctrl->id_ctrl.fr, sizeof(ctrl->id_ctrl.fr), "BF200");
    ctrl->id_ctrl.rab   = 6U;            /* Arbitration Burst 64 */
    ctrl->id_ctrl.mdts  = 5U;            /* 2^5 * 4096 = 128 KiB Max Data Transfer */
    ctrl->id_ctrl.cntlid= 1U;
    ctrl->id_ctrl.ver   = 0x00020000U;   /* 2.0 */
    ctrl->id_ctrl.sqes  = (6U << 4) | 6U;/* Max 64B, Min 64B */
    ctrl->id_ctrl.cqes  = (4U << 4) | 4U;/* Max 16B, Min 16B */
    ctrl->id_ctrl.maxcmd= 1024U;
    ctrl->id_ctrl.nn    = 1U;            /* 1 Namespace */
    ctrl->id_ctrl.oncs  = 0x0007U;       /* Compare, Write Uncorrectable, DSM/TRIM */
    ctrl->id_ctrl.vwc   = 1U;            /* Volatile write cache present */
    ctrl->id_ctrl.awun  = 7U;            /* 8 blocks atomic write */

    /* 3. Setup Identify Namespace Structure */
    ctrl->id_ns.nsze    = 131072ULL;     /* 64 MiB in 512B sectors */
    ctrl->id_ns.ncap    = 131072ULL;
    ctrl->id_ns.nuse    = 131072ULL;
    ctrl->id_ns.nlbaf   = 1U;            /* 2 formats available (0, 1) */
    ctrl->id_ns.flbas   = 0U;            /* Format 0 selected */
    ctrl->id_ns.lbaf[0].ds = 9U;         /* 2^9 = 512 bytes */
    ctrl->id_ns.lbaf[1].ds = 12U;        /* 2^12 = 4096 bytes */

    *out_ctrl = ctrl;
    return BF_STATUS_OK;
}

void bf_nvme_ctrl_destroy(bf_nvme_ctrl_t *ctrl)
{
    if (ctrl == NULL) {
        return;
    }

    for (uint32_t i = 0; i < BF_NVME_MAX_QUEUES; i++) {
        if (ctrl->queues[i].active) {
            free(ctrl->queues[i].sqes);
            free(ctrl->queues[i].cqes);
            ctrl->queues[i].active = false;
        }
    }

    (void)pthread_mutex_destroy(&ctrl->lock);
    free(ctrl);
}

bf_status_t bf_nvme_ctrl_read_bar(const bf_nvme_ctrl_t *ctrl, bf_nvme_bar_t *out_bar)
{
    if (ctrl == NULL || out_bar == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock((pthread_mutex_t *)&ctrl->lock);
    *out_bar = ctrl->bar;
    (void)pthread_mutex_unlock((pthread_mutex_t *)&ctrl->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_ctrl_exec_identify_ctrl(bf_nvme_ctrl_t *ctrl, bf_nvme_id_ctrl_t *out_id)
{
    if (ctrl == NULL || out_id == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    *out_id = ctrl->id_ctrl;
    (void)pthread_mutex_unlock(&ctrl->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_ctrl_exec_identify_ns(bf_nvme_ctrl_t *ctrl, uint32_t nsid, bf_nvme_id_ns_t *out_id)
{
    if (ctrl == NULL || out_id == NULL || nsid != 1U) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    *out_id = ctrl->id_ns;
    (void)pthread_mutex_unlock(&ctrl->lock);

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* Queue Pair Management & Doorbell Processing                                */
/* ========================================================================== */

bf_status_t bf_nvme_ctrl_create_io_qp(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t q_depth)
{
    bf_nvme_io_queue_t *q;

    if (ctrl == NULL || qid == 0U || qid >= BF_NVME_MAX_QUEUES || q_depth == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    q = &ctrl->queues[qid];
    if (q->active) {
        (void)pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_BUSY;
    }

    q->sqes = (bf_nvme_sqe_t *)calloc(q_depth, sizeof(bf_nvme_sqe_t));
    q->cqes = (bf_nvme_cqe_t *)calloc(q_depth, sizeof(bf_nvme_cqe_t));
    if (q->sqes == NULL || q->cqes == NULL) {
        free(q->sqes);
        free(q->cqes);
        (void)pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_NO_MEM;
    }

    q->active = true;
    q->qid = qid;
    q->depth = q_depth;
    q->sq_tail = 0U;
    q->sq_head = 0U;
    q->cq_head = 0U;
    q->cq_tail = 0U;
    q->ctrl_phase = 1U;
    q->host_phase = 1U;
    q->sq_doorbells = 0ULL;
    q->cq_doorbells = 0ULL;

    (void)pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_ctrl_ring_sq_doorbell(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t tail)
{
    bf_nvme_io_queue_t *q;
    uint16_t count;

    if (ctrl == NULL || qid >= BF_NVME_MAX_QUEUES) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    q = &ctrl->queues[qid];
    if (!q->active || tail >= q->depth) {
        (void)pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_INVALID_ARG;
    }

    /* Update BAR0 doorbell offset (stride 4: SQ doorbell at 2*qid) */
    ctrl->bar.doorbells[2U * qid] = (uint32_t)tail;
    q->sq_doorbells++;
    ctrl->total_sq_dbs++;

    count = (tail >= q->sq_tail) ? (tail - q->sq_tail) : (q->depth - q->sq_tail + tail);
    ctrl->total_batched_ios += count;
    q->sq_tail = tail;

    (void)pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_ctrl_ring_cq_doorbell(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t head)
{
    bf_nvme_io_queue_t *q;

    if (ctrl == NULL || qid >= BF_NVME_MAX_QUEUES) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    q = &ctrl->queues[qid];
    if (!q->active || head >= q->depth) {
        (void)pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_INVALID_ARG;
    }

    /* Update BAR0 doorbell offset (stride 4: CQ doorbell at 2*qid + 1) */
    ctrl->bar.doorbells[(2U * qid) + 1U] = (uint32_t)head;
    q->cq_doorbells++;
    ctrl->total_cq_dbs++;
    q->cq_head = head;

    (void)pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

/* ========================================================================== */
/* DMA Mapping: Physical Region Page (PRP) & Scatter-Gather Lists (SGL)      */
/* ========================================================================== */

bf_status_t bf_nvme_build_prp(uint64_t base_paddr, size_t total_bytes,
                             uint64_t *out_prp1, uint64_t *out_prp2,
                             uint64_t *prp_list_buf, size_t prp_list_cap,
                             size_t *out_prp_count)
{
    uint64_t offset;
    size_t first_page_avail;
    size_t rem_bytes;
    size_t pages_needed;

    if (total_bytes == 0U || out_prp1 == NULL || out_prp2 == NULL || out_prp_count == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    offset = base_paddr & 0xFFFULL;
    first_page_avail = 4096U - (size_t)offset;
    *out_prp1 = base_paddr;

    /* Case 1: Transfer fits within the first host page */
    if (total_bytes <= first_page_avail) {
        *out_prp2 = 0ULL;
        *out_prp_count = 1U;
        return BF_STATUS_OK;
    }

    rem_bytes = total_bytes - first_page_avail;

    /* Case 2: Transfer fits across exactly two host pages (PRP1 + PRP2) */
    if (rem_bytes <= 4096U) {
        *out_prp2 = (base_paddr + first_page_avail);
        *out_prp_count = 2U;
        return BF_STATUS_OK;
    }

    /* Case 3: Transfer requires a chained PRP List (>8 KiB) */
    if (prp_list_buf == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pages_needed = (rem_bytes + 4095U) / 4096U;
    if (pages_needed > prp_list_cap) {
        return BF_ERR_NO_MEM;
    }

    for (size_t i = 0; i < pages_needed; i++) {
        prp_list_buf[i] = base_paddr + first_page_avail + (i * 4096ULL);
    }

    *out_prp2 = (uint64_t)(uintptr_t)prp_list_buf;
    *out_prp_count = 1U + pages_needed;
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_build_sgl(const uint64_t *paddrs, const size_t *lengths,
                             size_t num_segs, bf_nvme_sgl_desc_t *out_sgl,
                             size_t sgl_cap)
{
    if (paddrs == NULL || lengths == NULL || out_sgl == NULL || num_segs == 0U || num_segs > sgl_cap) {
        return BF_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < num_segs; i++) {
        out_sgl[i].addr = paddrs[i];
        out_sgl[i].length = (uint32_t)lengths[i];
        out_sgl[i].rsvd[0] = 0U;
        out_sgl[i].rsvd[1] = 0U;
        out_sgl[i].rsvd[2] = 0U;
        out_sgl[i].type = (uint8_t)(BF_NVME_SGL_TYPE_DATA_BLOCK << 4U);
    }

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* Command Submission & Phase-Tag Completion Polling                          */
/* ========================================================================== */

bf_status_t bf_nvme_ctrl_submit_io(bf_nvme_ctrl_t *ctrl, uint16_t qid,
                                   const bf_nvme_sqe_t *sqe)
{
    bf_nvme_io_queue_t *q;
    bf_nvme_cqe_t cqe;

    if (ctrl == NULL || sqe == NULL || qid >= BF_NVME_MAX_QUEUES) {
        return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    q = &ctrl->queues[qid];
    if (!q->active) {
        (void)pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_INVALID_ARG;
    }

    /* 1. Stage SQE into host submission queue */
    q->sqes[q->sq_tail] = *sqe;
    q->sq_tail = (uint16_t)((q->sq_tail + 1U) % q->depth);

    /* 2. Controller consumes SQE */
    q->sq_head = (uint16_t)((q->sq_head + 1U) % q->depth);

    /* 3. Controller synthesizes completion with current phase tag */
    memset(&cqe, 0, sizeof(cqe));
    cqe.result = 0U;
    cqe.sq_head = q->sq_head;
    cqe.sq_id = qid;
    cqe.command_id = sqe->command_id;
    /* Bit 0 is Phase Tag; bits 1-15 are status (0 = success) */
    cqe.status = (uint16_t)q->ctrl_phase;

    /* Write CQE to host completion ring */
    q->cqes[q->cq_tail] = cqe;
    q->cq_tail = (uint16_t)(q->cq_tail + 1U);

    /* Invert controller phase on circular ring wrap */
    if (q->cq_tail == q->depth) {
        q->cq_tail = 0U;
        q->ctrl_phase ^= 1U;
    }

    (void)pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bool bf_nvme_ctrl_poll_cq(bf_nvme_ctrl_t *ctrl, uint16_t qid, bf_nvme_cqe_t *out_cqe)
{
    bf_nvme_io_queue_t *q;
    bf_nvme_cqe_t *slot;
    uint8_t observed_phase;

    if (ctrl == NULL || out_cqe == NULL || qid >= BF_NVME_MAX_QUEUES) {
        return false;
    }

    (void)pthread_mutex_lock(&ctrl->lock);
    q = &ctrl->queues[qid];
    if (!q->active) {
        (void)pthread_mutex_unlock(&ctrl->lock);
        return false;
    }

    slot = &q->cqes[q->cq_head];
    observed_phase = (uint8_t)(slot->status & 0x01U);

    /* If observed phase matches expected host phase, completion is valid! */
    if (observed_phase == q->host_phase) {
        *out_cqe = *slot;
        q->cq_head = (uint16_t)(q->cq_head + 1U);

        /* Invert host expected phase on circular ring wrap */
        if (q->cq_head == q->depth) {
            q->cq_head = 0U;
            q->host_phase ^= 1U;
        }

        (void)pthread_mutex_unlock(&ctrl->lock);
        return true;
    }

    (void)pthread_mutex_unlock(&ctrl->lock);
    return false;
}

void bf_nvme_ctrl_get_doorbell_stats(const bf_nvme_ctrl_t *ctrl,
                                     uint64_t *out_sq_dbs,
                                     uint64_t *out_cq_dbs,
                                     uint64_t *out_batched_ios)
{
    if (ctrl == NULL) {
        return;
    }

    (void)pthread_mutex_lock((pthread_mutex_t *)&ctrl->lock);
    if (out_sq_dbs != NULL) *out_sq_dbs = ctrl->total_sq_dbs;
    if (out_cq_dbs != NULL) *out_cq_dbs = ctrl->total_cq_dbs;
    if (out_batched_ios != NULL) *out_batched_ios = ctrl->total_batched_ios;
    (void)pthread_mutex_unlock((pthread_mutex_t *)&ctrl->lock);
}
