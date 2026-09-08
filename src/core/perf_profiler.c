/**
 * @file perf_profiler.c
 * @brief OS resource consumption and hardware PMU performance profiler implementation.
 */

#include "blockforge/perf_profiler.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>

static inline int sys_perf_event_open(struct perf_event_attr *hw_event, pid_t pid,
                                      int cpu, int group_fd, unsigned long flags)
{
    return (int)syscall(__NR_perf_event_open, hw_event, pid, cpu, group_fd, flags);
}

static int open_perf_event(uint32_t type, uint64_t config)
{
    struct perf_event_attr pe;
    memset(&pe, 0, sizeof(struct perf_event_attr));
    pe.type = type;
    pe.size = sizeof(struct perf_event_attr);
    pe.config = config;
    pe.disabled = 1;
    pe.exclude_kernel = 0; /* Try including kernel; fallback to user if denied */
    pe.exclude_hv = 1;

    int fd = sys_perf_event_open(&pe, 0, -1, -1, 0);
    if (fd < 0 && errno == EACCES) {
        /* Retry excluding kernel for unprivileged user */
        pe.exclude_kernel = 1;
        fd = sys_perf_event_open(&pe, 0, -1, -1, 0);
    }
    return fd;
}

static uint64_t read_perf_counter(int fd)
{
    if (fd < 0) {
        return 0ULL;
    }
    uint64_t val = 0ULL;
    ssize_t res = read(fd, &val, sizeof(val));
    if (res != (ssize_t)sizeof(val)) {
        return 0ULL;
    }
    return val;
}
#endif

struct bf_perf_profiler {
    struct timespec start_time;
    struct timespec stop_time;
    struct rusage   start_rusage;
    struct rusage   stop_rusage;
    bool            is_running;
    bool            has_report;
    bf_perf_report_t report;

#if defined(__linux__)
    int             fd_cycles;
    int             fd_instructions;
    int             fd_cache_refs;
    int             fd_cache_misses;
    int             fd_branches;
    int             fd_branch_misses;
    bool            pmu_supported;
#endif
};

static inline uint64_t timeval_to_ns(struct timeval tv)
{
    return ((uint64_t)tv.tv_sec * 1000000000ULL) + ((uint64_t)tv.tv_usec * 1000ULL);
}

static inline uint64_t timespec_to_ns(struct timespec ts)
{
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

bf_status_t bf_perf_profiler_create(bf_perf_profiler_t **out_prof)
{
    if (out_prof == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_perf_profiler_t *prof = (bf_perf_profiler_t *)calloc(1U, sizeof(bf_perf_profiler_t));
    if (prof == NULL) {
        return BF_ERR_NO_MEM;
    }

#if defined(__linux__)
    prof->fd_cycles = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES);
    prof->fd_instructions = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS);
    prof->fd_cache_refs = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_REFERENCES);
    prof->fd_cache_misses = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES);
    prof->fd_branches = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_INSTRUCTIONS);
    prof->fd_branch_misses = open_perf_event(PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES);

    prof->pmu_supported = (prof->fd_cycles >= 0 && prof->fd_instructions >= 0);
#endif

    *out_prof = prof;
    return BF_STATUS_OK;
}

void bf_perf_profiler_start(bf_perf_profiler_t *prof)
{
    if (prof == NULL) {
        return;
    }

#if defined(__linux__)
    if (prof->pmu_supported) {
        if (prof->fd_cycles >= 0) {
            (void)ioctl(prof->fd_cycles, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_cycles, PERF_EVENT_IOC_ENABLE, 0);
        }
        if (prof->fd_instructions >= 0) {
            (void)ioctl(prof->fd_instructions, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_instructions, PERF_EVENT_IOC_ENABLE, 0);
        }
        if (prof->fd_cache_refs >= 0) {
            (void)ioctl(prof->fd_cache_refs, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_cache_refs, PERF_EVENT_IOC_ENABLE, 0);
        }
        if (prof->fd_cache_misses >= 0) {
            (void)ioctl(prof->fd_cache_misses, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_cache_misses, PERF_EVENT_IOC_ENABLE, 0);
        }
        if (prof->fd_branches >= 0) {
            (void)ioctl(prof->fd_branches, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_branches, PERF_EVENT_IOC_ENABLE, 0);
        }
        if (prof->fd_branch_misses >= 0) {
            (void)ioctl(prof->fd_branch_misses, PERF_EVENT_IOC_RESET, 0);
            (void)ioctl(prof->fd_branch_misses, PERF_EVENT_IOC_ENABLE, 0);
        }
    }
#endif

    (void)getrusage(RUSAGE_SELF, &prof->start_rusage);
    (void)clock_gettime(CLOCK_MONOTONIC, &prof->start_time);
    prof->is_running = true;
    prof->has_report = false;
}

void bf_perf_profiler_stop(bf_perf_profiler_t *prof)
{
    if (prof == NULL || !prof->is_running) {
        return;
    }

    (void)clock_gettime(CLOCK_MONOTONIC, &prof->stop_time);
    (void)getrusage(RUSAGE_SELF, &prof->stop_rusage);

#if defined(__linux__)
    uint64_t cycles = 0ULL;
    uint64_t instructions = 0ULL;
    uint64_t cache_refs = 0ULL;
    uint64_t cache_misses = 0ULL;
    uint64_t branches = 0ULL;
    uint64_t branch_misses = 0ULL;

    if (prof->pmu_supported) {
        if (prof->fd_cycles >= 0) {
            (void)ioctl(prof->fd_cycles, PERF_EVENT_IOC_DISABLE, 0);
            cycles = read_perf_counter(prof->fd_cycles);
        }
        if (prof->fd_instructions >= 0) {
            (void)ioctl(prof->fd_instructions, PERF_EVENT_IOC_DISABLE, 0);
            instructions = read_perf_counter(prof->fd_instructions);
        }
        if (prof->fd_cache_refs >= 0) {
            (void)ioctl(prof->fd_cache_refs, PERF_EVENT_IOC_DISABLE, 0);
            cache_refs = read_perf_counter(prof->fd_cache_refs);
        }
        if (prof->fd_cache_misses >= 0) {
            (void)ioctl(prof->fd_cache_misses, PERF_EVENT_IOC_DISABLE, 0);
            cache_misses = read_perf_counter(prof->fd_cache_misses);
        }
        if (prof->fd_branches >= 0) {
            (void)ioctl(prof->fd_branches, PERF_EVENT_IOC_DISABLE, 0);
            branches = read_perf_counter(prof->fd_branches);
        }
        if (prof->fd_branch_misses >= 0) {
            (void)ioctl(prof->fd_branch_misses, PERF_EVENT_IOC_DISABLE, 0);
            branch_misses = read_perf_counter(prof->fd_branch_misses);
        }
    }
#endif

    prof->is_running = false;

    uint64_t start_ns = timespec_to_ns(prof->start_time);
    uint64_t stop_ns = timespec_to_ns(prof->stop_time);
    uint64_t elapsed_ns = (stop_ns >= start_ns) ? (stop_ns - start_ns) : 0ULL;

    uint64_t start_utime = timeval_to_ns(prof->start_rusage.ru_utime);
    uint64_t stop_utime = timeval_to_ns(prof->stop_rusage.ru_utime);
    uint64_t user_time_ns = (stop_utime >= start_utime) ? (stop_utime - start_utime) : 0ULL;

    uint64_t start_stime = timeval_to_ns(prof->start_rusage.ru_stime);
    uint64_t stop_stime = timeval_to_ns(prof->stop_rusage.ru_stime);
    uint64_t system_time_ns = (stop_stime >= start_stime) ? (stop_stime - start_stime) : 0ULL;

    double cpu_pct = 0.0;
    if (elapsed_ns > 0ULL) {
        cpu_pct = ((double)(user_time_ns + system_time_ns) * 100.0) / (double)elapsed_ns;
    }

    int64_t delta_vcsw = prof->stop_rusage.ru_nvcsw - prof->start_rusage.ru_nvcsw;
    int64_t delta_ivcsw = prof->stop_rusage.ru_nivcsw - prof->start_rusage.ru_nivcsw;
    int64_t delta_minflt = prof->stop_rusage.ru_minflt - prof->start_rusage.ru_minflt;
    int64_t delta_majflt = prof->stop_rusage.ru_majflt - prof->start_rusage.ru_majflt;

#if defined(__APPLE__)
    uint64_t max_rss = (uint64_t)(prof->stop_rusage.ru_maxrss / 1024);
#else
    uint64_t max_rss = (uint64_t)prof->stop_rusage.ru_maxrss;
#endif

    memset(&prof->report, 0, sizeof(prof->report));
    prof->report.elapsed_ns = elapsed_ns;
    prof->report.user_time_ns = user_time_ns;
    prof->report.system_time_ns = system_time_ns;
    prof->report.cpu_utilization_pct = cpu_pct;
    prof->report.voluntary_context_switches = (delta_vcsw > 0) ? (uint64_t)delta_vcsw : 0ULL;
    prof->report.involuntary_context_switches = (delta_ivcsw > 0) ? (uint64_t)delta_ivcsw : 0ULL;
    prof->report.minor_page_faults = (delta_minflt > 0) ? (uint64_t)delta_minflt : 0ULL;
    prof->report.major_page_faults = (delta_majflt > 0) ? (uint64_t)delta_majflt : 0ULL;
    prof->report.max_rss_kb = max_rss;

#if defined(__linux__)
    if (prof->pmu_supported) {
        prof->report.has_hardware_counters = true;
        prof->report.cpu_cycles = cycles;
        prof->report.instructions = instructions;
        prof->report.ipc = (cycles > 0ULL) ? ((double)instructions / (double)cycles) : 0.0;
        prof->report.cache_references = cache_refs;
        prof->report.cache_misses = cache_misses;
        prof->report.cache_miss_pct = (cache_refs > 0ULL) ?
            (((double)cache_misses * 100.0) / (double)cache_refs) : 0.0;
        prof->report.branch_instructions = branches;
        prof->report.branch_misses = branch_misses;
        prof->report.branch_miss_pct = (branches > 0ULL) ?
            (((double)branch_misses * 100.0) / (double)branches) : 0.0;
    } else {
        prof->report.has_hardware_counters = false;
    }
#else
    prof->report.has_hardware_counters = false;
#endif

    prof->has_report = true;
}

void bf_perf_profiler_get_report(const bf_perf_profiler_t *prof, bf_perf_report_t *out_report)
{
    if (prof == NULL || out_report == NULL) {
        return;
    }
    *out_report = prof->report;
}

void bf_perf_profiler_print_report(const char *title, const bf_perf_report_t *report)
{
    if (report == NULL) {
        return;
    }

    const char *header = (title != NULL && title[0] != '\0') ? title : "Benchmark Profile";

    printf("\n================================================================================\n");
    printf("  PERFORMANCE PROFILER REPORT: %s\n", header);
    printf("================================================================================\n");
    printf("  Wall-clock Elapsed Time   : %12.3f ms (%14" PRIu64 " ns)\n",
           (double)report->elapsed_ns / 1000000.0, report->elapsed_ns);
    printf("  User CPU Time             : %12.3f ms (%14" PRIu64 " ns)\n",
           (double)report->user_time_ns / 1000000.0, report->user_time_ns);
    printf("  System / Kernel CPU Time  : %12.3f ms (%14" PRIu64 " ns)\n",
           (double)report->system_time_ns / 1000000.0, report->system_time_ns);
    printf("  Total CPU Utilization     : %12.2f %%\n", report->cpu_utilization_pct);
    printf("  Voluntary Context Switches: %12" PRIu64 "\n", report->voluntary_context_switches);
    printf("  Involuntary Context Sw    : %12" PRIu64 "\n", report->involuntary_context_switches);
    printf("  Minor Page Faults (reclaim: %12" PRIu64 "\n", report->minor_page_faults);
    printf("  Major Page Faults (disk)  : %12" PRIu64 "\n", report->major_page_faults);
    printf("  Peak Resident Set (RSS)   : %12" PRIu64 " KB\n", report->max_rss_kb);
    printf("--------------------------------------------------------------------------------\n");

    if (report->has_hardware_counters) {
        printf("  Hardware Performance Counters (Linux PMU):\n");
        printf("  CPU Cycles                : %14" PRIu64 "\n", report->cpu_cycles);
        printf("  Instructions Retired      : %14" PRIu64 "\n", report->instructions);
        printf("  Instructions Per Cycle    : %14.2f IPC\n", report->ipc);
        printf("  Cache References          : %14" PRIu64 "\n", report->cache_references);
        printf("  Cache Misses              : %14" PRIu64 " (%6.2f %%)\n",
               report->cache_misses, report->cache_miss_pct);
        printf("  Branch Instructions       : %14" PRIu64 "\n", report->branch_instructions);
        printf("  Branch Mispredictions     : %14" PRIu64 " (%6.2f %%)\n",
               report->branch_misses, report->branch_miss_pct);
    } else {
        printf("  Hardware PMU Counters     : Not available on this platform/environment\n");
    }
    printf("================================================================================\n\n");
}

void bf_perf_profiler_destroy(bf_perf_profiler_t *prof)
{
    if (prof == NULL) {
        return;
    }

#if defined(__linux__)
    if (prof->fd_cycles >= 0) {
        (void)close(prof->fd_cycles);
    }
    if (prof->fd_instructions >= 0) {
        (void)close(prof->fd_instructions);
    }
    if (prof->fd_cache_refs >= 0) {
        (void)close(prof->fd_cache_refs);
    }
    if (prof->fd_cache_misses >= 0) {
        (void)close(prof->fd_cache_misses);
    }
    if (prof->fd_branches >= 0) {
        (void)close(prof->fd_branches);
    }
    if (prof->fd_branch_misses >= 0) {
        (void)close(prof->fd_branch_misses);
    }
#endif

    free(prof);
}
