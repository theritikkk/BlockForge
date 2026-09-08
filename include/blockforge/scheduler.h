/**
 * @file scheduler.h
 * @brief Pluggable I/O Scheduler interface and factory functions.
 */

#ifndef BLOCKFORGE_SCHEDULER_H
#define BLOCKFORGE_SCHEDULER_H

#include "blockforge/request.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_scheduler bf_scheduler_t;

/**
 * @brief Pluggable scheduler operations dispatch table.
 */
typedef struct bf_scheduler_ops {
    const char *name;
    bf_status_t (*insert)(bf_scheduler_t *sched, bf_request_t *req);
    bf_status_t (*next)(bf_scheduler_t *sched, bf_request_t **out_req);
    bool        (*has_work)(const bf_scheduler_t *sched);
    uint32_t    (*size)(const bf_scheduler_t *sched);
    void        (*destroy)(bf_scheduler_t *sched);
} bf_scheduler_ops_t;

/**
 * @brief Common scheduler container.
 */
struct bf_scheduler {
    const bf_scheduler_ops_t *ops;
    void                     *priv;
};

/* ========================================================================== */
/* Common Scheduler API                                                       */
/* ========================================================================== */

BF_WARN_UNUSED
bf_status_t bf_sched_insert(bf_scheduler_t *sched, bf_request_t *req);

BF_WARN_UNUSED
bf_status_t bf_sched_next(bf_scheduler_t *sched, bf_request_t **out_req);

bool bf_sched_has_work(const bf_scheduler_t *sched);

uint32_t bf_sched_size(const bf_scheduler_t *sched);

const char *bf_sched_get_name(const bf_scheduler_t *sched);

void bf_sched_destroy(bf_scheduler_t *sched);

/* ========================================================================== */
/* Factory Constructors                                                       */
/* ========================================================================== */

/**
 * @brief Creates a FIFO (First-In, First-Out) I/O scheduler.
 * @param capacity Maximum request capacity (power of two).
 * @param out_sched Output pointer receiving newly allocated scheduler.
 */
BF_WARN_UNUSED
bf_status_t bf_sched_fifo_create(uint32_t capacity, bf_scheduler_t **out_sched);

/**
 * @brief Creates a Deadline I/O scheduler with starvation prevention.
 * @param capacity Maximum request capacity (power of two).
 * @param read_expire_ns Expiration deadline for read requests in nanoseconds.
 * @param write_expire_ns Expiration deadline for write requests in nanoseconds.
 * @param write_starve_limit Maximum consecutive reads dispatched before forcing a write.
 * @param out_sched Output pointer receiving newly allocated scheduler.
 */
BF_WARN_UNUSED
bf_status_t bf_sched_deadline_create(uint32_t capacity,
                                     uint64_t read_expire_ns,
                                     uint64_t write_expire_ns,
                                     uint32_t write_starve_limit,
                                     bf_scheduler_t **out_sched);

/**
 * @brief Creates an Elevator / SCAN I/O scheduler that sorts by LBA.
 * @param capacity Maximum request capacity.
 * @param out_sched Output pointer receiving newly allocated scheduler.
 */
BF_WARN_UNUSED
bf_status_t bf_sched_scan_create(uint32_t capacity, bf_scheduler_t **out_sched);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_SCHEDULER_H */
