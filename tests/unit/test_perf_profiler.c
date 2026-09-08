/**
 * @file test_perf_profiler.c
 * @brief Unit tests for OS resource and hardware performance profiler.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/perf_profiler.h"
#include "test_framework.h"

static void test_profiler_create_and_destroy(void)
{
    ASSERT_EQ(bf_perf_profiler_create(NULL), BF_ERR_INVALID_ARG);

    bf_perf_profiler_t *prof = NULL;
    ASSERT_EQ(bf_perf_profiler_create(&prof), BF_STATUS_OK);
    ASSERT_TRUE(prof != NULL);

    bf_perf_report_t report;
    memset(&report, 0xFF, sizeof(report));
    bf_perf_profiler_get_report(prof, &report);
    /* Initially before running, report should be zeroed */
    ASSERT_EQ(report.elapsed_ns, 0ULL);

    bf_perf_profiler_destroy(prof);
    bf_perf_profiler_destroy(NULL); /* Safe no-op */
}

static void test_profiler_measurement_window(void)
{
    bf_perf_profiler_t *prof = NULL;
    ASSERT_EQ(bf_perf_profiler_create(&prof), BF_STATUS_OK);

    bf_perf_profiler_start(prof);

    /* Perform a mix of user CPU and voluntary sleep */
    volatile uint64_t sum = 0ULL;
    for (uint64_t i = 0ULL; i < 2000000ULL; i++) {
        sum += i;
    }
    (void)sum;

    struct timespec req = {0, 10000000}; /* 10 ms sleep */
    (void)nanosleep(&req, NULL);

    bf_perf_profiler_stop(prof);

    bf_perf_report_t report;
    memset(&report, 0, sizeof(report));
    bf_perf_profiler_get_report(prof, &report);

    ASSERT_TRUE(report.elapsed_ns >= 10000000ULL); /* At least 10ms */
    ASSERT_TRUE(report.max_rss_kb > 0ULL);
    ASSERT_TRUE(report.cpu_utilization_pct >= 0.0);

    /* Print report to verify formatting does not crash */
    bf_perf_profiler_print_report("Unit Test Profiler Verification", &report);
    bf_perf_profiler_print_report(NULL, &report);

    bf_perf_profiler_destroy(prof);
}

static void test_profiler_multiple_runs(void)
{
    bf_perf_profiler_t *prof = NULL;
    ASSERT_EQ(bf_perf_profiler_create(&prof), BF_STATUS_OK);

    for (int run = 0; run < 3; run++) {
        bf_perf_profiler_start(prof);

        volatile uint64_t acc = 0ULL;
        for (uint64_t i = 0ULL; i < 500000ULL; i++) {
            acc += (i ^ (uint64_t)run);
        }
        (void)acc;

        bf_perf_profiler_stop(prof);

        bf_perf_report_t rep;
        bf_perf_profiler_get_report(prof, &rep);
        ASSERT_TRUE(rep.elapsed_ns > 0ULL);
    }

    bf_perf_profiler_destroy(prof);
}

int main(void)
{
    TEST_SUITE_INIT("Performance Profiler & OS Resource Monitor");

    RUN_TEST(test_profiler_create_and_destroy);
    RUN_TEST(test_profiler_measurement_window);
    RUN_TEST(test_profiler_multiple_runs);

    TEST_SUITE_SUMMARY();
}
