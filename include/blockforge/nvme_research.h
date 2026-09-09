/**
 * @file nvme_research.h
 * @brief NVMe 2.0 Research Track: Register Layouts, DMA Mappings & Driver Emulation.
 */

#ifndef BLOCKFORGE_NVME_RESEARCH_H
#define BLOCKFORGE_NVME_RESEARCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* NVMe Admin & NVM Command Opcodes                                           */
/* ========================================================================== */

#define BF_NVME_ADM_CMD_DELETE_SQ     0x00U
#define BF_NVME_ADM_CMD_CREATE_SQ     0x01U
#define BF_NVME_ADM_CMD_GET_LOG_PAGE  0x02U
#define BF_NVME_ADM_CMD_DELETE_CQ     0x04U
#define BF_NVME_ADM_CMD_CREATE_CQ     0x05U
#define BF_NVME_ADM_CMD_IDENTIFY      0x06U
#define BF_NVME_ADM_CMD_SET_FEATURES  0x09U
#define BF_NVME_ADM_CMD_GET_FEATURES  0x0AU

#define BF_NVME_NVM_CMD_FLUSH         0x00U
#define BF_NVME_NVM_CMD_WRITE         0x01U
#define BF_NVME_NVM_CMD_READ          0x02U
#define BF_NVME_NVM_CMD_DSM           0x09U

/* SGL Descriptor Types */
#define BF_NVME_SGL_TYPE_DATA_BLOCK   0x00U
#define BF_NVME_SGL_TYPE_BIT_BUCKET   0x01U
#define BF_NVME_SGL_TYPE_SEGMENT      0x02U
#define BF_NVME_SGL_TYPE_LAST_SEGMENT 0x03U

/* ========================================================================== */
/* NVMe PCIe Memory-Mapped Register Space (BAR0)                              */
/* ========================================================================== */

typedef struct bf_nvme_bar {
    uint64_t cap;               /**< Offset 0x00: Controller Capabilities */
    uint32_t vs;                /**< Offset 0x08: Version (e.g. 0x00020000 = 2.0) */
    uint32_t intms;             /**< Offset 0x0C: Interrupt Mask Set */
    uint32_t intmc;             /**< Offset 0x10: Interrupt Mask Clear */
    uint32_t cc;                /**< Offset 0x14: Controller Configuration (Enable, MPS, CSS) */
    uint32_t rsvd1;             /**< Offset 0x18: Reserved */
    uint32_t csts;              /**< Offset 0x1C: Controller Status (Ready bit RDY) */
    uint32_t nssr;              /**< Offset 0x20: NVM Subsystem Reset */
    uint32_t aqa;               /**< Offset 0x24: Admin Queue Attributes (ASQS, ACQS) */
    uint64_t asq;               /**< Offset 0x28: Admin Submission Queue Base Physical Address */
    uint64_t acq;               /**< Offset 0x30: Admin Completion Queue Base Physical Address */
    uint32_t cmbloc;            /**< Offset 0x38: Controller Memory Buffer Location */
    uint32_t cmbsz;             /**< Offset 0x3C: Controller Memory Buffer Size */
    uint32_t bpinfo;            /**< Offset 0x40: Boot Partition Info */
    uint32_t bprsel;            /**< Offset 0x44: Boot Partition Read Select */
    uint64_t bpmbl;             /**< Offset 0x48: Boot Partition Memory Buffer Location */
    uint64_t cmbmsc;            /**< Offset 0x50: Controller Memory Buffer Memory Space Control */
    uint32_t cmbsts;            /**< Offset 0x58: Controller Memory Buffer Status */
    uint32_t rsvd2[969];        /**< Explicit padding up to Doorbell Array offset 0x1000 */
    uint32_t doorbells[64];     /**< Offset 0x1000+: SQ/CQ Doorbell Array (Stride 4 or 8) */
} bf_nvme_bar_t;

/* ========================================================================== */
/* NVMe Identify Data Structures (Exactly 4096 Bytes Each)                    */
/* ========================================================================== */

/**
 * @brief NVMe Identify Controller Data Structure (Figure 275 in NVMe 2.0 Spec).
 */
typedef struct bf_nvme_id_ctrl {
    uint16_t vid;               /**< PCI Vendor ID */
    uint16_t ssvid;             /**< PCI Subsystem Vendor ID */
    char     sn[20];            /**< Serial Number (ASCII) */
    char     mn[40];            /**< Model Number (ASCII) */
    char     fr[8];             /**< Firmware Revision (ASCII) */
    uint8_t  rab;               /**< Recommended Arbitration Burst */
    uint8_t  ieee[3];           /**< IEEE OUI Identifier */
    uint8_t  cmic;              /**< Controller Multi-Path I/O and Namespace Sharing */
    uint8_t  mdts;              /**< Maximum Data Transfer Size (2^MDTS * CAP.MPSMIN) */
    uint16_t cntlid;            /**< Controller ID */
    uint32_t ver;               /**< Version */
    uint32_t rtd3r;             /**< RTD3 Resume Latency */
    uint32_t rtd3e;             /**< RTD3 Entry Latency */
    uint32_t oaes;              /**< Optional Asynchronous Events Supported */
    uint32_t ctratt;            /**< Controller Attributes */
    uint16_t rsvd100[12];       /**< Reserved bytes 100-123 */
    uint8_t  fguid[16];         /**< FRU Globally Unique Identifier */
    uint16_t crdt1;             /**< Controller Ready Deadlines */
    uint16_t crdt2;
    uint16_t crdt3;
    uint8_t  rsvd134[122];      /**< Reserved bytes 134-255 */
    uint16_t oacs;              /**< Optional Admin Command Support */
    uint8_t  acl;               /**< Abort Command Limit */
    uint8_t  aerl;              /**< Asynchronous Event Request Limit */
    uint8_t  frmw;              /**< Firmware Updates */
    uint8_t  lpa;               /**< Log Page Attributes */
    uint8_t  elpe;              /**< Error Log Page Entries */
    uint8_t  npss;              /**< Number of Power States Support */
    uint8_t  avscc;             /**< Admin Vendor Specific Command Configuration */
    uint8_t  apsta;             /**< Autonomous Power State Transition Attributes */
    uint16_t wctemp;            /**< Warning Composite Temperature Threshold */
    uint16_t cctemp;            /**< Critical Composite Temperature Threshold */
    uint8_t  rsvd270[242];      /**< Reserved bytes 270-511 */
    uint8_t  sqes;              /**< Submission Queue Entry Size (high 4 bits max, low 4 bits min) */
    uint8_t  cqes;              /**< Completion Queue Entry Size (high 4 bits max, low 4 bits min) */
    uint16_t maxcmd;            /**< Maximum Outstanding Commands */
    uint32_t nn;                /**< Number of Namespaces */
    uint16_t oncs;              /**< Optional NVM Command Support (Compare, Write Uncorr, DSM) */
    uint16_t fuses;             /**< Fused Operation Support */
    uint8_t  fna;               /**< Format NVM Attributes */
    uint8_t  vwc;               /**< Volatile Write Cache */
    uint16_t awun;              /**< Atomic Write Unit Normal */
    uint16_t awupf;             /**< Atomic Write Unit Power Fail */
    uint8_t  rsvd530[3554];     /**< Explicit padding out to exactly 4096 bytes */
} bf_nvme_id_ctrl_t;

_Static_assert(sizeof(bf_nvme_id_ctrl_t) == 4096, "bf_nvme_id_ctrl_t must be exactly 4096 bytes");

/**
 * @brief LBA Format Descriptor (16 entries in Identify Namespace).
 */
typedef struct bf_nvme_lbaf {
    uint16_t ms;                /**< Metadata Size */
    uint8_t  ds;                /**< LBA Data Size (2^ds, e.g. 9 for 512B, 12 for 4096B) */
    uint8_t  rp;                /**< Relative Performance */
} bf_nvme_lbaf_t;

/**
 * @brief NVMe Identify Namespace Data Structure (4096 Bytes).
 */
typedef struct bf_nvme_id_ns {
    uint64_t       nsze;        /**< Namespace Size (total addressable LBAs) */
    uint64_t       ncap;        /**< Namespace Capacity (maximum allocated LBAs) */
    uint64_t       nuse;        /**< Namespace Utilization */
    uint8_t        nsfeat;      /**< Namespace Features */
    uint8_t        nlbaf;       /**< Number of LBA Formats (0-based) */
    uint8_t        flbas;       /**< Formatted LBA Size */
    uint8_t        mc;          /**< Metadata Capabilities */
    uint8_t        dpc;         /**< End-to-end Data Protection Capabilities */
    uint8_t        dps;         /**< End-to-end Data Protection Type Settings */
    uint8_t        nmic;        /**< Namespace Multi-path I/O and Sharing */
    uint8_t        rescap;      /**< Reservation Capabilities */
    uint8_t        fpi;         /**< Format Progress Indicator */
    uint8_t        dlfeat;      /**< Deallocate Logical Block Features */
    uint16_t       nawun;       /**< Namespace Atomic Write Unit Normal */
    uint16_t       nawupf;      /**< Namespace Atomic Write Unit Power Fail */
    uint16_t       nacwu;       /**< Namespace Atomic Compare & Write Unit */
    uint16_t       nabsn;       /**< Namespace Atomic Boundary Size Normal */
    uint16_t       nabo;        /**< Namespace Atomic Boundary Offset */
    uint16_t       nabspf;      /**< Namespace Atomic Boundary Size Power Fail */
    uint16_t       noiob;       /**< Namespace Optimal I/O Boundary */
    uint64_t       nvmcap[2];   /**< NVM Capacity */
    uint8_t        rsvd64[40];  /**< Reserved bytes 64-103 */
    uint8_t        nguid[16];   /**< Namespace GUID */
    uint8_t        eui64[8];    /**< IEEE Extended Unique Identifier */
    bf_nvme_lbaf_t lbaf[16];    /**< LBA Format List */
    uint8_t        rsvd192[3904];/**< Explicit padding out to exactly 4096 bytes */
} bf_nvme_id_ns_t;

_Static_assert(sizeof(bf_nvme_id_ns_t) == 4096, "bf_nvme_id_ns_t must be exactly 4096 bytes");

/**
 * @brief NVMe Scatter-Gather List (SGL) Descriptor (16 Bytes).
 */
typedef struct bf_nvme_sgl_desc {
    uint64_t addr;              /**< Physical 64-bit memory address */
    uint32_t length;            /**< Length in bytes */
    uint8_t  rsvd[3];           /**< Reserved */
    uint8_t  type;              /**< High 4 bits: descriptor type, low 4 bits: subtype */
} bf_nvme_sgl_desc_t;

_Static_assert(sizeof(bf_nvme_sgl_desc_t) == 16, "bf_nvme_sgl_desc_t must be exactly 16 bytes");

/* ========================================================================== */
/* NVMe Simulation & Research Subsystem Handle & API                          */
/* ========================================================================== */

typedef struct bf_nvme_ctrl bf_nvme_ctrl_t;

/**
 * @brief Instantiates a simulated NVMe 2.0 controller state machine.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_create(bf_nvme_ctrl_t **out_ctrl);

/**
 * @brief Destroys simulated NVMe controller and frees resources.
 */
void bf_nvme_ctrl_destroy(bf_nvme_ctrl_t *ctrl);

/**
 * @brief Reads current BAR0 register snapshot.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_read_bar(const bf_nvme_ctrl_t *ctrl, bf_nvme_bar_t *out_bar);

/**
 * @brief Executes Admin Identify Controller command (Opcode 0x06, CNS 0x01).
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_exec_identify_ctrl(bf_nvme_ctrl_t *ctrl, bf_nvme_id_ctrl_t *out_id);

/**
 * @brief Executes Admin Identify Namespace command (Opcode 0x06, CNS 0x00).
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_exec_identify_ns(bf_nvme_ctrl_t *ctrl, uint32_t nsid, bf_nvme_id_ns_t *out_id);

/**
 * @brief Creates an I/O Submission & Completion Queue Pair (Admin Opcodes 0x05 & 0x01).
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_create_io_qp(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t q_depth);

/**
 * @brief Rings Submission Queue Tail Doorbell via MMIO write.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_ring_sq_doorbell(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t tail);

/**
 * @brief Rings Completion Queue Head Doorbell via MMIO write.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_ring_cq_doorbell(bf_nvme_ctrl_t *ctrl, uint16_t qid, uint16_t head);

/**
 * @brief Builds NVMe PRP1 / PRP2 and chained PRP Lists from host buffer memory.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_build_prp(uint64_t base_paddr, size_t total_bytes,
                             uint64_t *out_prp1, uint64_t *out_prp2,
                             uint64_t *prp_list_buf, size_t prp_list_cap,
                             size_t *out_prp_count);

/**
 * @brief Builds an NVMe SGL (Scatter-Gather List) descriptor chain.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_build_sgl(const uint64_t *paddrs, const size_t *lengths,
                             size_t num_segs, bf_nvme_sgl_desc_t *out_sgl,
                             size_t sgl_cap);

/**
 * @brief Submits 64-byte SQE, executes simulated controller processing, and stages 16B CQE.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_ctrl_submit_io(bf_nvme_ctrl_t *ctrl, uint16_t qid,
                                   const bf_nvme_sqe_t *sqe);

/**
 * @brief Polls Completion Queue in host RAM using Phase Tag bit without PCIe MMIO reads.
 */
bool bf_nvme_ctrl_poll_cq(bf_nvme_ctrl_t *ctrl, uint16_t qid, bf_nvme_cqe_t *out_cqe);

/**
 * @brief Retrieves doorbell metrics and batching statistics.
 */
void bf_nvme_ctrl_get_doorbell_stats(const bf_nvme_ctrl_t *ctrl,
                                     uint64_t *out_sq_dbs,
                                     uint64_t *out_cq_dbs,
                                     uint64_t *out_batched_ios);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_NVME_RESEARCH_H */
