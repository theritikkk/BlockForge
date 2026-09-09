/**
 * @file nvme_emulation.h
 * @brief NVMe Emulation Subsystem: Multi-Namespace Routing, ZNS State Machine, and SMART Log.
 *
 * Provides high-fidelity emulation of NVMe 2.0 multi-namespace controllers,
 * Zoned Namespaces (ZNS - NVMe TP 4048), SMART / Health Information Log telemetry
 * (Log ID 0x02), and zone write pointer enforcement.
 */

#ifndef BLOCKFORGE_NVME_EMULATION_H
#define BLOCKFORGE_NVME_EMULATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockforge/core.h"
#include "blockforge/nvme_research.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* NVMe SMART / Health Information Log Page (Log ID 0x02, Exactly 512 Bytes)  */
/* ========================================================================== */

/**
 * @brief NVMe SMART / Health Information Log Page (Figure 194 in NVMe 2.0 Spec).
 */
typedef struct bf_nvme_smart_log {
    uint8_t  critical_warning;          /**< Bitfield: spare, temperature, reliability, RO, backup */
    uint8_t  composite_temperature[2];  /**< Composite temperature in Kelvin (Little-Endian) */
    uint8_t  avail_spare;               /**< Available Spare percentage (0-100%) */
    uint8_t  spare_thresh;              /**< Available Spare Threshold percentage */
    uint8_t  percent_used;              /**< Percentage Used (wear indicator, 0-255%) */
    uint8_t  endu_grp_crit_warn_sumry;  /**< Endurance Group Critical Warning Summary */
    uint8_t  rsvd7[25];                 /**< Reserved bytes 7-31 */
    uint8_t  data_units_read[16];       /**< Data units read in 1,000 sectors (128-bit LE) */
    uint8_t  data_units_written[16];    /**< Data units written in 1,000 sectors (128-bit LE) */
    uint8_t  host_reads[16];            /**< Host Read Commands completed (128-bit LE) */
    uint8_t  host_writes[16];           /**< Host Write Commands completed (128-bit LE) */
    uint8_t  ctrl_busy_time[16];        /**< Controller Busy Time in minutes (128-bit LE) */
    uint8_t  power_cycles[16];          /**< Power Cycles (128-bit LE) */
    uint8_t  power_on_hours[16];        /**< Power On Hours (128-bit LE) */
    uint8_t  unsafe_shutdowns[16];      /**< Unsafe Shutdowns (128-bit LE) */
    uint8_t  media_errors[16];          /**< Media and Data Integrity Errors (128-bit LE) */
    uint8_t  num_err_log_entries[16];   /**< Number of Error Information Log Entries (128-bit LE) */
    uint32_t warning_temp_time;         /**< Warning Composite Temperature Time (minutes) */
    uint32_t critical_comp_time;        /**< Critical Composite Temperature Time (minutes) */
    uint16_t temp_sensor[8];            /**< Temperature Sensors 1 through 8 (Kelvin) */
    uint32_t thm_trans_count[2];        /**< Thermal Management Transition Counts */
    uint32_t thm_trans_time[2];         /**< Thermal Management Total Times */
    uint8_t  rsvd232[280];              /**< Reserved out to exactly 512 bytes */
} bf_nvme_smart_log_t;

_Static_assert(sizeof(bf_nvme_smart_log_t) == 512, "bf_nvme_smart_log_t must be exactly 512 bytes");

/* Critical Warning Bitfield Flags */
#define BF_NVME_SMART_CRIT_SPARE_LOW        (1U << 0)
#define BF_NVME_SMART_CRIT_TEMP_ALERT       (1U << 1)
#define BF_NVME_SMART_CRIT_RELIABILITY_DEG  (1U << 2)
#define BF_NVME_SMART_CRIT_READ_ONLY        (1U << 3)
#define BF_NVME_SMART_CRIT_VOLATILE_FAIL    (1U << 4)

/* ========================================================================== */
/* Zoned Namespaces (ZNS - NVMe TP 4048) Structures & States                  */
/* ========================================================================== */

/**
 * @brief ZNS Zone State definitions (TP 4048 Section 2.3).
 */
typedef enum bf_zone_state {
    BF_ZONE_STATE_EMPTY     = 0x00,     /**< Zone is empty; Write Pointer == ZSLBA */
    BF_ZONE_STATE_IMP_OPEN  = 0x01,     /**< Zone opened implicitly via write */
    BF_ZONE_STATE_EXP_OPEN  = 0x02,     /**< Zone opened explicitly via Zone Mgmt Send */
    BF_ZONE_STATE_CLOSED    = 0x03,     /**< Zone closed; WP remains preserved */
    BF_ZONE_STATE_READ_ONLY = 0x04,     /**< Zone locked as read-only */
    BF_ZONE_STATE_FULL      = 0x05,     /**< Zone is full; WP == ZSLBA + Capacity */
    BF_ZONE_STATE_OFFLINE   = 0x0F      /**< Zone is offline/disabled */
} bf_zone_state_t;

/**
 * @brief ZNS Zone Types.
 */
typedef enum bf_zone_type {
    BF_ZONE_TYPE_CONVENTIONAL = 0x01,   /**< Conventional random read/write */
    BF_ZONE_TYPE_SEQ_WRITE    = 0x02    /**< Sequential Write Required (ZNS standard) */
} bf_zone_type_t;

/**
 * @brief ZNS Zone Descriptor (Figure 25 in NVMe TP 4048, Exactly 64 Bytes).
 */
typedef struct bf_nvme_zns_desc {
    uint8_t  zt;                        /**< Zone Type (0x02 = Sequential Write Required) */
    uint8_t  zs;                        /**< Zone State (bf_zone_state_t) */
    uint8_t  za;                        /**< Zone Attributes */
    uint8_t  rsvd3[5];                  /**< Reserved bytes 3-7 */
    uint64_t zcap;                      /**< Zone Capacity in LBAs (may be <= Zone Size) */
    uint64_t zslba;                     /**< Zone Starting LBA */
    uint64_t wp;                        /**< Write Pointer (current write position) */
    uint8_t  rsvd32[32];                /**< Reserved padding out to 64 bytes */
} bf_nvme_zns_desc_t;

_Static_assert(sizeof(bf_nvme_zns_desc_t) == 64, "bf_nvme_zns_desc_t must be exactly 64 bytes");

/**
 * @brief ZNS Zone Management Send Action Codes (TP 4048 Section 3.2).
 */
typedef enum bf_zone_mgmt_send_action {
    BF_NVME_ZONE_ACTION_CLOSE   = 0x01, /**< Transition open zone to closed */
    BF_NVME_ZONE_ACTION_FINISH  = 0x02, /**< Transition zone to full (WP = ZSLBA + ZCAP) */
    BF_NVME_ZONE_ACTION_OPEN    = 0x03, /**< Explicitly open zone */
    BF_NVME_ZONE_ACTION_RESET   = 0x04, /**< Reset zone to empty (WP = ZSLBA) */
    BF_NVME_ZONE_ACTION_OFFLINE = 0x05  /**< Transition zone to offline */
} bf_zone_mgmt_send_action_t;

/**
 * @brief ZNS Zone Management Receive Reporting Options.
 */
typedef enum bf_zone_report_opts {
    BF_NVME_ZONE_REPORT_ALL       = 0x00,
    BF_NVME_ZONE_REPORT_EMPTY     = 0x01,
    BF_NVME_ZONE_REPORT_IMP_OPEN  = 0x02,
    BF_NVME_ZONE_REPORT_EXP_OPEN  = 0x03,
    BF_NVME_ZONE_REPORT_CLOSED    = 0x04,
    BF_NVME_ZONE_REPORT_FULL      = 0x05,
    BF_NVME_ZONE_REPORT_READ_ONLY = 0x06,
    BF_NVME_ZONE_REPORT_OFFLINE   = 0x07
} bf_zone_report_opts_t;

/* ========================================================================== */
/* Namespace Topology & Controller Definitions                                */
/* ========================================================================== */

#define BF_NVME_MAX_NAMESPACES    4U
#define BF_NVME_NSID_CONV         1U
#define BF_NVME_NSID_ZNS          2U

#define BF_NVME_ZNS_DEFAULT_ZONES 16U
#define BF_NVME_ZNS_ZONE_SECTORS  8192U /**< 8192 sectors * 4KB = 32 MiB per zone */
#define BF_NVME_ZNS_MAX_OPEN      4U
#define BF_NVME_ZNS_MAX_ACTIVE    8U

typedef enum bf_nvme_ns_type {
    BF_NVME_NS_TYPE_CONVENTIONAL = 1,
    BF_NVME_NS_TYPE_ZONED        = 2
} bf_nvme_ns_type_t;

typedef struct bf_nvme_ns_info {
    uint32_t          nsid;             /**< Namespace ID (1-based) */
    bf_nvme_ns_type_t type;             /**< Conventional vs Zoned */
    uint64_t          total_lbas;       /**< Addressable block count */
    uint32_t          lba_size;         /**< Logical block size in bytes (e.g. 4096) */
    uint64_t          capacity_bytes;   /**< Total raw capacity */
    /* ZNS-specific parameters */
    uint32_t          zone_count;       /**< Number of zones (for ZNS) */
    uint64_t          zone_size_lbas;   /**< Size of each zone in LBAs */
    uint64_t          zone_cap_lbas;    /**< Usable capacity per zone */
    uint32_t          max_open_zones;   /**< Hardware limit on concurrently open zones */
    uint32_t          max_active_zones; /**< Hardware limit on concurrently active zones */
} bf_nvme_ns_info_t;

/* Opaque Controller Handle */
typedef struct bf_nvme_emu_ctrl bf_nvme_emu_ctrl_t;

/* ========================================================================== */
/* Public NVMe Controller Emulation API                                       */
/* ========================================================================== */

/**
 * @brief Instantiates a virtual multi-namespace NVMe controller with NSID 1 (Conventional)
 *        and NSID 2 (Zoned Namespaces - ZNS).
 *
 * @param out_ctrl Pointer to receive allocated controller instance.
 * @return BF_SUCCESS on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_ctrl_create(bf_nvme_emu_ctrl_t **out_ctrl);

/**
 * @brief Destroys simulated NVMe controller, free all backing namespace memory, and cleans locks.
 *
 * @param ctrl Controller pointer to destroy.
 */
void bf_nvme_emu_ctrl_destroy(bf_nvme_emu_ctrl_t *ctrl);

/**
 * @brief Queries information describing a registered namespace.
 *
 * @param ctrl Controller handle.
 * @param nsid Namespace ID (1 for Conventional, 2 for ZNS).
 * @param out_info Pointer to receive namespace info descriptor.
 * @return BF_SUCCESS on success, BF_ERR_NOT_FOUND if invalid NSID.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_get_ns_info(const bf_nvme_emu_ctrl_t *ctrl,
                                    uint32_t nsid,
                                    bf_nvme_ns_info_t *out_info);

/**
 * @brief Retrieves the current 512-byte NVMe SMART / Health Information Log page.
 *
 * Automatically computes telemetry: composite temperature, available spare percentage,
 * percentage used (wear level), data units read/written (in 1,000 sector increments),
 * and host command counters.
 *
 * @param ctrl Controller handle.
 * @param out_log Pointer to 512-byte log buffer.
 * @return BF_SUCCESS on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_get_smart_log(const bf_nvme_emu_ctrl_t *ctrl,
                                      bf_nvme_smart_log_t *out_log);

/**
 * @brief Executes an NVMe Read operation against a targeted namespace.
 *
 * Updates SMART telemetry counters and data units read.
 *
 * @param ctrl Controller handle.
 * @param nsid Target namespace ID.
 * @param slba Starting Logical Block Address.
 * @param num_blocks Number of logical blocks to read.
 * @param out_buf Buffer to receive data (must be at least num_blocks * lba_size).
 * @return BF_SUCCESS on success, error code on boundary violation.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_read(bf_nvme_emu_ctrl_t *ctrl,
                             uint32_t nsid,
                             uint64_t slba,
                             uint32_t num_blocks,
                             void *out_buf);

/**
 * @brief Executes an NVMe Write operation against a targeted namespace.
 *
 * On conventional namespaces, allows random overwrites.
 * On ZNS namespaces, strictly enforces sequential write rules:
 * - Writes must start exactly at the current zone Write Pointer (WP == slba).
 * - Out-of-order writes fail with BF_ERR_IO (Zone Invalid Write).
 * - Automatically transitions EMPTY -> IMP_OPEN.
 * - Advances Write Pointer.
 * - Transitions zone to FULL when capacity is exhausted.
 * Updates SMART telemetry counters and wear level.
 *
 * @param ctrl Controller handle.
 * @param nsid Target namespace ID.
 * @param slba Starting Logical Block Address.
 * @param num_blocks Number of logical blocks to write.
 * @param in_buf Buffer containing data to write.
 * @return BF_SUCCESS on success, BF_ERR_IO on sequential write violation or bounds error.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_write(bf_nvme_emu_ctrl_t *ctrl,
                              uint32_t nsid,
                              uint64_t slba,
                              uint32_t num_blocks,
                              const void *in_buf);

/**
 * @brief Executes an NVMe Flush operation to commit volatile write caches.
 *
 * @param ctrl Controller handle.
 * @param nsid Target namespace ID (or 0xFFFFFFFF for all namespaces).
 * @return BF_SUCCESS on success.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_flush(bf_nvme_emu_ctrl_t *ctrl, uint32_t nsid);

/**
 * @brief Executes a ZNS Zone Management Send command (Action: Open, Close, Finish, Reset).
 *
 * @param ctrl Controller handle.
 * @param nsid Target namespace ID (must be Zoned Namespace).
 * @param zslba Starting LBA of target zone.
 * @param action Zone action code (BF_NVME_ZONE_ACTION_*).
 * @return BF_SUCCESS on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_zone_mgmt_send(bf_nvme_emu_ctrl_t *ctrl,
                                       uint32_t nsid,
                                       uint64_t zslba,
                                       bf_zone_mgmt_send_action_t action);

/**
 * @brief Retrieves a Zone Report from a Zoned Namespace.
 *
 * @param ctrl Controller handle.
 * @param nsid Target namespace ID.
 * @param slba Starting LBA to begin report.
 * @param opts Reporting filter option (ALL, EMPTY, OPEN, FULL, etc.).
 * @param out_descs Array to receive zone descriptors.
 * @param max_descs Maximum descriptors out_descs can hold.
 * @param out_count Pointer to receive number of returned descriptors.
 * @return BF_SUCCESS on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_emu_report_zones(const bf_nvme_emu_ctrl_t *ctrl,
                                     uint32_t nsid,
                                     uint64_t slba,
                                     bf_zone_report_opts_t opts,
                                     bf_nvme_zns_desc_t *out_descs,
                                     size_t max_descs,
                                     size_t *out_count);

/**
 * @brief Simulates artificial media wear, temperature changes, or alerts for testing.
 *
 * @param ctrl Controller handle.
 * @param temp_kelvin Temperature to set in Kelvin (e.g. 315K = 42C).
 * @param percent_used Wear percentage (0-100%).
 * @param spare_pct Available spare percentage (0-100%).
 * @param crit_warn Critical warning bitfield mask.
 */
void bf_nvme_emu_inject_telemetry(bf_nvme_emu_ctrl_t *ctrl,
                                  uint16_t temp_kelvin,
                                  uint8_t percent_used,
                                  uint8_t spare_pct,
                                  uint8_t crit_warn);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_NVME_EMULATION_H */
