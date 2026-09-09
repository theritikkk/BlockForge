/**
 * @file nvme_emulation.c
 * @brief Implementation of NVMe Emulation, Multi-Namespace Routing, ZNS State Machine, and SMART Log.
 */

#include "blockforge/nvme_emulation.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== */
/* Internal Namespace & Controller Representations                           */
/* ========================================================================== */

typedef struct bf_nvme_ns {
    bf_nvme_ns_info_t   info;
    uint8_t            *storage;
    bf_nvme_zns_desc_t *zones;
    uint32_t            open_count;
    uint32_t            active_count;
} bf_nvme_ns_t;

struct bf_nvme_emu_ctrl {
    pthread_mutex_t lock;
    uint32_t        num_ns;
    bf_nvme_ns_t    namespaces[BF_NVME_MAX_NAMESPACES];

    /* Telemetry & SMART State */
    uint64_t data_units_read;
    uint64_t data_units_written;
    uint64_t host_reads;
    uint64_t host_writes;
    uint64_t bytes_read_accum;
    uint64_t bytes_written_accum;
    uint16_t temperature_kelvin;
    uint8_t  avail_spare;
    uint8_t  spare_thresh;
    uint8_t  percent_used;
    uint8_t  critical_warning;
    uint64_t power_on_hours;
    uint64_t power_cycles;
    uint64_t unsafe_shutdowns;
    uint64_t media_errors;
};

/* ========================================================================== */
/* Helper Functions                                                           */
/* ========================================================================== */

static void write_le128(uint8_t dest[16], uint64_t low, uint64_t high)
{
    for (size_t i = 0; i < 8; ++i) {
        dest[i] = (uint8_t)((low >> (i * 8)) & 0xFFU);
        dest[i + 8] = (uint8_t)((high >> (i * 8)) & 0xFFU);
    }
}

static bf_nvme_ns_t *find_ns(bf_nvme_emu_ctrl_t *ctrl, uint32_t nsid)
{
    if (ctrl == NULL || nsid == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < ctrl->num_ns; ++i) {
        if (ctrl->namespaces[i].info.nsid == nsid) {
            return &ctrl->namespaces[i];
        }
    }
    return NULL;
}

static const bf_nvme_ns_t *find_ns_const(const bf_nvme_emu_ctrl_t *ctrl, uint32_t nsid)
{
    if (ctrl == NULL || nsid == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < ctrl->num_ns; ++i) {
        if (ctrl->namespaces[i].info.nsid == nsid) {
            return &ctrl->namespaces[i];
        }
    }
    return NULL;
}

/* ========================================================================== */
/* Controller Lifecycle Implementation                                        */
/* ========================================================================== */

bf_status_t bf_nvme_emu_ctrl_create(bf_nvme_emu_ctrl_t **out_ctrl)
{
    if (out_ctrl == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_nvme_emu_ctrl_t *ctrl = (bf_nvme_emu_ctrl_t *)calloc(1, sizeof(bf_nvme_emu_ctrl_t));
    if (ctrl == NULL) {
        return BF_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&ctrl->lock, NULL) != 0) {
        free(ctrl);
        return BF_ERR_INTERNAL;
    }

    ctrl->num_ns = 2;

    /* ---------------------------------------------------------------------- */
    /* Namespace 1: Conventional Block Device (32 MiB, 4 KiB LBAs = 8192 LBAs) */
    /* ---------------------------------------------------------------------- */
    bf_nvme_ns_t *ns1 = &ctrl->namespaces[0];
    ns1->info.nsid = BF_NVME_NSID_CONV;
    ns1->info.type = BF_NVME_NS_TYPE_CONVENTIONAL;
    ns1->info.lba_size = 4096;
    ns1->info.total_lbas = 8192; /* 32 MiB */
    ns1->info.capacity_bytes = ns1->info.total_lbas * ns1->info.lba_size;
    ns1->info.zone_count = 0;
    ns1->info.zone_size_lbas = 0;
    ns1->info.zone_cap_lbas = 0;
    ns1->info.max_open_zones = 0;
    ns1->info.max_active_zones = 0;

    ns1->storage = (uint8_t *)calloc(1, (size_t)ns1->info.capacity_bytes);
    if (ns1->storage == NULL) {
        pthread_mutex_destroy(&ctrl->lock);
        free(ctrl);
        return BF_ERR_NO_MEM;
    }

    /* ---------------------------------------------------------------------- */
    /* Namespace 2: Zoned Namespaces (ZNS - 16 Zones * 2048 LBAs = 32768 LBAs, 128 MiB) */
    /* ---------------------------------------------------------------------- */
    bf_nvme_ns_t *ns2 = &ctrl->namespaces[1];
    ns2->info.nsid = BF_NVME_NSID_ZNS;
    ns2->info.type = BF_NVME_NS_TYPE_ZONED;
    ns2->info.lba_size = 4096;
    ns2->info.zone_count = BF_NVME_ZNS_DEFAULT_ZONES; /* 16 zones */
    ns2->info.zone_size_lbas = 2048;                  /* 8 MiB per zone */
    ns2->info.zone_cap_lbas = 2048;                   /* Usable capacity = 8 MiB */
    ns2->info.total_lbas = (uint64_t)ns2->info.zone_count * ns2->info.zone_size_lbas;
    ns2->info.capacity_bytes = ns2->info.total_lbas * ns2->info.lba_size;
    ns2->info.max_open_zones = BF_NVME_ZNS_MAX_OPEN;     /* 4 max open */
    ns2->info.max_active_zones = BF_NVME_ZNS_MAX_ACTIVE; /* 8 max active */

    ns2->storage = (uint8_t *)calloc(1, (size_t)ns2->info.capacity_bytes);
    if (ns2->storage == NULL) {
        free(ns1->storage);
        pthread_mutex_destroy(&ctrl->lock);
        free(ctrl);
        return BF_ERR_NO_MEM;
    }

    ns2->zones = (bf_nvme_zns_desc_t *)calloc(ns2->info.zone_count, sizeof(bf_nvme_zns_desc_t));
    if (ns2->zones == NULL) {
        free(ns2->storage);
        free(ns1->storage);
        pthread_mutex_destroy(&ctrl->lock);
        free(ctrl);
        return BF_ERR_NO_MEM;
    }

    for (uint32_t z = 0; z < ns2->info.zone_count; ++z) {
        ns2->zones[z].zt = (uint8_t)BF_ZONE_TYPE_SEQ_WRITE;
        ns2->zones[z].zs = (uint8_t)BF_ZONE_STATE_EMPTY;
        ns2->zones[z].za = 0;
        ns2->zones[z].zslba = (uint64_t)z * ns2->info.zone_size_lbas;
        ns2->zones[z].zcap = ns2->info.zone_cap_lbas;
        ns2->zones[z].wp = ns2->zones[z].zslba;
    }

    /* Baseline SMART Telemetry */
    ctrl->temperature_kelvin = 310; /* ~37 C */
    ctrl->avail_spare = 100;
    ctrl->spare_thresh = 10;
    ctrl->percent_used = 0;
    ctrl->critical_warning = 0;
    ctrl->power_on_hours = 48;
    ctrl->power_cycles = 6;
    ctrl->unsafe_shutdowns = 0;
    ctrl->media_errors = 0;

    *out_ctrl = ctrl;
    return BF_STATUS_OK;
}

void bf_nvme_emu_ctrl_destroy(bf_nvme_emu_ctrl_t *ctrl)
{
    if (ctrl == NULL) {
        return;
    }

    pthread_mutex_lock(&ctrl->lock);
    for (uint32_t i = 0; i < ctrl->num_ns; ++i) {
        free(ctrl->namespaces[i].storage);
        free(ctrl->namespaces[i].zones);
    }
    pthread_mutex_unlock(&ctrl->lock);
    pthread_mutex_destroy(&ctrl->lock);

    free(ctrl);
}

/* ========================================================================== */
/* Namespace Inspection                                                       */
/* ========================================================================== */

bf_status_t bf_nvme_emu_get_ns_info(const bf_nvme_emu_ctrl_t *ctrl,
                                    uint32_t nsid,
                                    bf_nvme_ns_info_t *out_info)
{
    if (ctrl == NULL || out_info == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock((pthread_mutex_t *)&ctrl->lock);

    const bf_nvme_ns_t *ns = find_ns_const(ctrl, nsid);
    if (ns == NULL) {
        pthread_mutex_unlock((pthread_mutex_t *)&ctrl->lock);
        return BF_ERR_NOT_FOUND;
    }

    *out_info = ns->info;
    pthread_mutex_unlock((pthread_mutex_t *)&ctrl->lock);
    return BF_STATUS_OK;
}

/* ========================================================================== */
/* SMART / Health Telemetry Retrieval                                         */
/* ========================================================================== */

bf_status_t bf_nvme_emu_get_smart_log(const bf_nvme_emu_ctrl_t *ctrl,
                                      bf_nvme_smart_log_t *out_log)
{
    if (ctrl == NULL || out_log == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock((pthread_mutex_t *)&ctrl->lock);

    /* Zero destination buffer (512 bytes) */
    memset(out_log, 0, sizeof(*out_log));

    out_log->critical_warning = ctrl->critical_warning;
    out_log->composite_temperature[0] = (uint8_t)(ctrl->temperature_kelvin & 0xFFU);
    out_log->composite_temperature[1] = (uint8_t)((ctrl->temperature_kelvin >> 8) & 0xFFU);
    out_log->avail_spare = ctrl->avail_spare;
    out_log->spare_thresh = ctrl->spare_thresh;
    out_log->percent_used = ctrl->percent_used;

    /* 128-bit LE counters */
    write_le128(out_log->data_units_read, ctrl->data_units_read, 0);
    write_le128(out_log->data_units_written, ctrl->data_units_written, 0);
    write_le128(out_log->host_reads, ctrl->host_reads, 0);
    write_le128(out_log->host_writes, ctrl->host_writes, 0);
    write_le128(out_log->power_cycles, ctrl->power_cycles, 0);
    write_le128(out_log->power_on_hours, ctrl->power_on_hours, 0);
    write_le128(out_log->unsafe_shutdowns, ctrl->unsafe_shutdowns, 0);
    write_le128(out_log->media_errors, ctrl->media_errors, 0);

    /* Sensor 1 mirror */
    out_log->temp_sensor[0] = ctrl->temperature_kelvin;

    pthread_mutex_unlock((pthread_mutex_t *)&ctrl->lock);

    return BF_STATUS_OK;
}

void bf_nvme_emu_inject_telemetry(bf_nvme_emu_ctrl_t *ctrl,
                                  uint16_t temp_kelvin,
                                  uint8_t percent_used,
                                  uint8_t spare_pct,
                                  uint8_t crit_warn)
{
    if (ctrl == NULL) {
        return;
    }
    pthread_mutex_lock(&ctrl->lock);
    if (temp_kelvin > 0) {
        ctrl->temperature_kelvin = temp_kelvin;
    }
    ctrl->percent_used = percent_used;
    ctrl->avail_spare = spare_pct;
    ctrl->critical_warning = crit_warn;
    pthread_mutex_unlock(&ctrl->lock);
}

/* ========================================================================== */
/* NVMe I/O Execution (Read, Write, Flush)                                    */
/* ========================================================================== */

bf_status_t bf_nvme_emu_read(bf_nvme_emu_ctrl_t *ctrl,
                             uint32_t nsid,
                             uint64_t slba,
                             uint32_t num_blocks,
                             void *out_buf)
{
    if (ctrl == NULL || out_buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&ctrl->lock);
    bf_nvme_ns_t *ns = find_ns(ctrl, nsid);
    if (ns == NULL) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_NOT_FOUND;
    }

    if (slba + num_blocks > ns->info.total_lbas) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* ZNS namespace read checks: reading past write pointer in active zone returns zeroed data */
    size_t byte_offset = (size_t)slba * (size_t)ns->info.lba_size;
    size_t byte_count = (size_t)num_blocks * (size_t)ns->info.lba_size;

    memcpy(out_buf, ns->storage + byte_offset, byte_count);

    /* Update Telemetry */
    ctrl->host_reads++;
    ctrl->bytes_read_accum += byte_count;
    /* NVMe spec: 1 data unit = 1000 sectors (512 bytes each) = 512,000 bytes */
    while (ctrl->bytes_read_accum >= 512000ULL) {
        ctrl->data_units_read++;
        ctrl->bytes_read_accum -= 512000ULL;
    }

    pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_emu_write(bf_nvme_emu_ctrl_t *ctrl,
                              uint32_t nsid,
                              uint64_t slba,
                              uint32_t num_blocks,
                              const void *in_buf)
{
    if (ctrl == NULL || in_buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&ctrl->lock);
    bf_nvme_ns_t *ns = find_ns(ctrl, nsid);
    if (ns == NULL) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_NOT_FOUND;
    }

    if (slba + num_blocks > ns->info.total_lbas) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_OUT_OF_BOUNDS;
    }

    /* ---------------------------------------------------------------------- */
    /* ZNS Specific Sequential Write & Zone State Machine Verification        */
    /* ---------------------------------------------------------------------- */
    if (ns->info.type == BF_NVME_NS_TYPE_ZONED) {
        uint32_t zone_idx = (uint32_t)(slba / ns->info.zone_size_lbas);
        if (zone_idx >= ns->info.zone_count) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_OUT_OF_BOUNDS;
        }

        bf_nvme_zns_desc_t *zone = &ns->zones[zone_idx];

        /* Rule 1: Zone must not span beyond zone boundary */
        if (slba + num_blocks > zone->zslba + zone->zcap) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_OUT_OF_BOUNDS;
        }

        /* Rule 2: Sequential Write Constraint: slba MUST equal write pointer wp */
        if (slba != zone->wp) {
            /* Out-of-order write rejected with BF_ERR_IO (Zone Invalid Write) */
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_IO;
        }

        /* Rule 3: Check zone state validity */
        if (zone->zs == (uint8_t)BF_ZONE_STATE_FULL ||
            zone->zs == (uint8_t)BF_ZONE_STATE_READ_ONLY ||
            zone->zs == (uint8_t)BF_ZONE_STATE_OFFLINE) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_IO;
        }

        /* Rule 4: Zone State Transitions on Write */
        if (zone->zs == (uint8_t)BF_ZONE_STATE_EMPTY) {
            if (ns->open_count >= ns->info.max_open_zones) {
                pthread_mutex_unlock(&ctrl->lock);
                return BF_ERR_IO; /* Zone Resources Exceeded */
            }
            if (ns->active_count >= ns->info.max_active_zones) {
                pthread_mutex_unlock(&ctrl->lock);
                return BF_ERR_IO; /* Zone Active Resources Exceeded */
            }
            zone->zs = (uint8_t)BF_ZONE_STATE_IMP_OPEN;
            ns->open_count++;
            ns->active_count++;
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED) {
            if (ns->open_count >= ns->info.max_open_zones) {
                pthread_mutex_unlock(&ctrl->lock);
                return BF_ERR_IO;
            }
            zone->zs = (uint8_t)BF_ZONE_STATE_IMP_OPEN;
            ns->open_count++;
        }

        /* Advance Write Pointer */
        zone->wp += num_blocks;

        /* If write filled the zone to capacity, transition to FULL */
        if (zone->wp == zone->zslba + zone->zcap) {
            zone->zs = (uint8_t)BF_ZONE_STATE_FULL;
            if (ns->open_count > 0) {
                ns->open_count--;
            }
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        }
    }

    /* ---------------------------------------------------------------------- */
    /* Physical Data Commit to Backing Storage                                */
    /* ---------------------------------------------------------------------- */
    size_t byte_offset = (size_t)slba * (size_t)ns->info.lba_size;
    size_t byte_count = (size_t)num_blocks * (size_t)ns->info.lba_size;

    memcpy(ns->storage + byte_offset, in_buf, byte_count);

    /* Update Telemetry */
    ctrl->host_writes++;
    ctrl->bytes_written_accum += byte_count;
    while (ctrl->bytes_written_accum >= 512000ULL) {
        ctrl->data_units_written++;
        ctrl->bytes_written_accum -= 512000ULL;
    }

    /* Simulate slight temperature elevation under sustained write load */
    if ((ctrl->host_writes % 100) == 0 && ctrl->temperature_kelvin < 345) {
        ctrl->temperature_kelvin++;
    }

    pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_emu_flush(bf_nvme_emu_ctrl_t *ctrl, uint32_t nsid)
{
    if (ctrl == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&ctrl->lock);
    if (nsid != 0 && nsid != 0xFFFFFFFFU) {
        bf_nvme_ns_t *ns = find_ns(ctrl, nsid);
        if (ns == NULL) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_NOT_FOUND;
        }
    }
    /* In-memory store is coherent; flush is a successful no-op barrier */
    pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

/* ========================================================================== */
/* ZNS Zone Management Operations                                             */
/* ========================================================================== */

bf_status_t bf_nvme_emu_zone_mgmt_send(bf_nvme_emu_ctrl_t *ctrl,
                                       uint32_t nsid,
                                       uint64_t zslba,
                                       bf_zone_mgmt_send_action_t action)
{
    if (ctrl == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&ctrl->lock);
    bf_nvme_ns_t *ns = find_ns(ctrl, nsid);
    if (ns == NULL || ns->info.type != BF_NVME_NS_TYPE_ZONED) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_NOT_FOUND;
    }

    uint32_t zone_idx = (uint32_t)(zslba / ns->info.zone_size_lbas);
    if (zone_idx >= ns->info.zone_count || (zslba % ns->info.zone_size_lbas) != 0) {
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_INVALID_ARG;
    }

    bf_nvme_zns_desc_t *zone = &ns->zones[zone_idx];

    switch (action) {
    case BF_NVME_ZONE_ACTION_OPEN:
        if (zone->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN) {
            /* Already explicitly open */
            break;
        }
        if (zone->zs == (uint8_t)BF_ZONE_STATE_EMPTY) {
            if (ns->open_count >= ns->info.max_open_zones ||
                ns->active_count >= ns->info.max_active_zones) {
                pthread_mutex_unlock(&ctrl->lock);
                return BF_ERR_IO;
            }
            zone->zs = (uint8_t)BF_ZONE_STATE_EXP_OPEN;
            ns->open_count++;
            ns->active_count++;
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED) {
            if (ns->open_count >= ns->info.max_open_zones) {
                pthread_mutex_unlock(&ctrl->lock);
                return BF_ERR_IO;
            }
            zone->zs = (uint8_t)BF_ZONE_STATE_EXP_OPEN;
            ns->open_count++;
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN) {
            zone->zs = (uint8_t)BF_ZONE_STATE_EXP_OPEN;
        } else {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_IO;
        }
        break;

    case BF_NVME_ZONE_ACTION_CLOSE:
        if (zone->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN ||
            zone->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN) {
            zone->zs = (uint8_t)BF_ZONE_STATE_CLOSED;
            if (ns->open_count > 0) {
                ns->open_count--;
            }
        }
        break;

    case BF_NVME_ZONE_ACTION_FINISH:
        if (zone->zs == (uint8_t)BF_ZONE_STATE_FULL ||
            zone->zs == (uint8_t)BF_ZONE_STATE_READ_ONLY ||
            zone->zs == (uint8_t)BF_ZONE_STATE_OFFLINE) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_IO;
        }
        if (zone->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN ||
            zone->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN) {
            if (ns->open_count > 0) {
                ns->open_count--;
            }
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED) {
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        }
        zone->wp = zone->zslba + zone->zcap;
        zone->zs = (uint8_t)BF_ZONE_STATE_FULL;
        break;

    case BF_NVME_ZONE_ACTION_RESET:
        if (zone->zs == (uint8_t)BF_ZONE_STATE_READ_ONLY ||
            zone->zs == (uint8_t)BF_ZONE_STATE_OFFLINE) {
            pthread_mutex_unlock(&ctrl->lock);
            return BF_ERR_IO;
        }
        if (zone->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN ||
            zone->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN) {
            if (ns->open_count > 0) {
                ns->open_count--;
            }
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED ||
                   zone->zs == (uint8_t)BF_ZONE_STATE_FULL) {
            if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED && ns->active_count > 0) {
                ns->active_count--;
            }
        }
        /* Reset write pointer to zone start */
        zone->wp = zone->zslba;
        zone->zs = (uint8_t)BF_ZONE_STATE_EMPTY;

        /* Zero out storage within this zone */
        {
            size_t zone_bytes = (size_t)ns->info.zone_size_lbas * (size_t)ns->info.lba_size;
            size_t zone_offset = (size_t)zone->zslba * (size_t)ns->info.lba_size;
            memset(ns->storage + zone_offset, 0, zone_bytes);
        }
        break;

    case BF_NVME_ZONE_ACTION_OFFLINE:
        if (zone->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN ||
            zone->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN) {
            if (ns->open_count > 0) {
                ns->open_count--;
            }
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        } else if (zone->zs == (uint8_t)BF_ZONE_STATE_CLOSED) {
            if (ns->active_count > 0) {
                ns->active_count--;
            }
        }
        zone->zs = (uint8_t)BF_ZONE_STATE_OFFLINE;
        break;

    default:
        pthread_mutex_unlock(&ctrl->lock);
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_unlock(&ctrl->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_emu_report_zones(const bf_nvme_emu_ctrl_t *ctrl,
                                     uint32_t nsid,
                                     uint64_t slba,
                                     bf_zone_report_opts_t opts,
                                     bf_nvme_zns_desc_t *out_descs,
                                     size_t max_descs,
                                     size_t *out_count)
{
    if (ctrl == NULL || out_descs == NULL || out_count == NULL || max_descs == 0) {
        return BF_ERR_INVALID_ARG;
    }

    const bf_nvme_ns_t *ns = find_ns_const(ctrl, nsid);
    if (ns == NULL || ns->info.type != BF_NVME_NS_TYPE_ZONED) {
        return BF_ERR_NOT_FOUND;
    }

    uint32_t start_zone = (uint32_t)(slba / ns->info.zone_size_lbas);
    size_t count = 0;

    for (uint32_t z = start_zone; z < ns->info.zone_count && count < max_descs; ++z) {
        const bf_nvme_zns_desc_t *desc = &ns->zones[z];
        bool include = false;

        switch (opts) {
        case BF_NVME_ZONE_REPORT_ALL:
            include = true;
            break;
        case BF_NVME_ZONE_REPORT_EMPTY:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_EMPTY);
            break;
        case BF_NVME_ZONE_REPORT_IMP_OPEN:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_IMP_OPEN);
            break;
        case BF_NVME_ZONE_REPORT_EXP_OPEN:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_EXP_OPEN);
            break;
        case BF_NVME_ZONE_REPORT_CLOSED:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_CLOSED);
            break;
        case BF_NVME_ZONE_REPORT_FULL:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_FULL);
            break;
        case BF_NVME_ZONE_REPORT_READ_ONLY:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_READ_ONLY);
            break;
        case BF_NVME_ZONE_REPORT_OFFLINE:
            include = (desc->zs == (uint8_t)BF_ZONE_STATE_OFFLINE);
            break;
        default:
            include = true;
            break;
        }

        if (include) {
            out_descs[count++] = *desc;
        }
    }

    *out_count = count;
    return BF_STATUS_OK;
}
