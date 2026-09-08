/**
 * @file perf_profiler.h
 * @brief OS resource consumption and hardware PMU performance profiler.
 */

#ifndef BLOCKFORGE_PERF_PROFILER_H
#define BLOCKFORGE_PERF_PROFILER_H

#include <stdbool.h>
#include <stdint.h>
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Detailed operating system resource and hardware performance report.
 */
typedef struct bf_perf_report {
    uint64_t elapsed_ns;                  /**< Total real wall-clock elapsed time in nanoseconds */
    uint64_t user_time_ns;                /**< User CPU time in nanoseconds */
    uint64_t system_time_ns;              /**< Kernel / System CPU time in nanoseconds */
    double   cpu_utilization_pct;         /**< Combined CPU utilization percentage (0.0% to 100.0% * cores) */
    uint64_t voluntary_context_switches;   /**< Involuntary context switches (timeslice exhaustion) */
    uint64_t involuntary_context_switches; /**< Voluntary context switches (I/O sleep, mutex wait) */
    uint64_t minor_page_faults;           /**< Soft page faults resolved from page cache */
    uint64_t major_page_faults;           /**< Hard page faults requiring disk I/O */
    uint64_t max_rss_kb;                  /**< Peak Resident Set Size in Kilobytes */

    /* Hardware PMU counters (Linux perf_event_open) */
    bool     has_hardware_counters;       /**< true if Linux PMU counters were active */
    uint64_t cpu_cycles;                  /**< Hardware CPU cycles */
    uint64_t instructions;                /**< Instructions retired */
    double   ipc;                         /**< Instructions Per Cycle */
    uint64_t cache_references;            /**< Cache references */
    uint64_t cache_misses;                /**< Cache misses */
    double   cache_miss_pct;              /**< Cache miss rate % */
    uint64_t branch_instructions;         /**< Branch instructions executed */
    uint64_t branch_misses;               /**< Branch mispredictions */
    double   branch_miss_pct;             /**< Branch misprediction rate % */
} bf_perf_report_t;

typedef struct bf_perf_profiler bf_perf_profiler_t;

/**
 * @brief Creates a performance profiler instance.
 * @param out_prof Output pointer receiving newly allocated profiler handle.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_perf_profiler_create(bf_perf_profiler_t **out_prof);

/**
 * @brief Starts a profiling measurement window.
 *
 * Samples initial wall-clock time, getrusage resource counters, and hardware PMU registers.
 *
 * @param prof Pointer to profiler.
 */
void bf_perf_profiler_start(bf_perf_profiler_t *prof);

/**
 * @brief Stops the profiling measurement window and computes deltas.
 * @param prof Pointer to profiler.
 */
void bf_perf_profiler_stop(bf_perf_profiler_t *prof);

/**
 * @brief Retrieves the computed performance report for the completed measurement window.
 * @param prof Pointer to profiler.
 * @param out_report Output structure receiving metrics.
 */
void bf_perf_profiler_get_report(const bf_perf_profiler_t *prof, bf_perf_report_t *out_report);

/**
 * @brief Prints a formatted performance report to stdout.
 * @param title Header title string.
 * @param report Pointer to performance report.
 */
void bf_perf_profiler_print_report(const char *title, const bf_perf_report_t *report);

/**
 * @brief Destroys the profiler and closes open PMU descriptors.
 * @param prof Pointer to profiler. Safe to pass NULL.
 */
void bf_perf_profiler_destroy(bf_perf_profiler_t *prof);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_PERF_PROFILER_H */
