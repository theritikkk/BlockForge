/**
 * @file test_framework.h
 * @brief Zero-dependency C17 unit testing framework for BlockForge.
 */

#ifndef BLOCKFORGE_TEST_FRAMEWORK_H
#define BLOCKFORGE_TEST_FRAMEWORK_H

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define ANSI_COLOR_RED    "\033[31m"
#define ANSI_COLOR_GREEN  "\033[32m"
#define ANSI_COLOR_YELLOW "\033[33m"
#define ANSI_COLOR_BLUE   "\033[34m"
#define ANSI_COLOR_CYAN   "\033[36m"
#define ANSI_COLOR_RESET  "\033[0m"
#define ANSI_BOLD         "\033[1m"

typedef struct test_context {
    const char *suite_name;
    uint32_t tests_run;
    uint32_t tests_passed;
    uint32_t tests_failed;
    bool current_test_failed;
} test_context_t;

static test_context_t g_test_ctx;

static inline uint64_t test_get_time_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

#define TEST_SUITE_INIT(name)                   \
    do {                                        \
        g_test_ctx.suite_name = (name);         \
        g_test_ctx.tests_run = 0;               \
        g_test_ctx.tests_passed = 0;            \
        g_test_ctx.tests_failed = 0;            \
        g_test_ctx.current_test_failed = false; \
    } while (0)

#define ASSERT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: " ANSI_COLOR_RESET "%s\n", #cond); \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,    \
                   __LINE__);                                                                  \
            g_test_ctx.current_test_failed = true;                                             \
            return;                                                                            \
        }                                                                                      \
    } while (0)

#define ASSERT_FALSE(cond)                                                                     \
    do {                                                                                       \
        if (cond) {                                                                            \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: !(%s)\n" ANSI_COLOR_RESET, #cond); \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,    \
                   __LINE__);                                                                  \
            g_test_ctx.current_test_failed = true;                                             \
            return;                                                                            \
        }                                                                                      \
    } while (0)

#define ASSERT_EQ(actual, expected)                                                                \
    do {                                                                                           \
        intmax_t _a = (intmax_t)(actual);                                                          \
        intmax_t _e = (intmax_t)(expected);                                                        \
        if (_a != _e) {                                                                            \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: %s == %s\n" ANSI_COLOR_RESET, #actual, \
                   #expected);                                                                     \
            printf("    Expected: %jd (0x%jx), Actual: %jd (0x%jx)\n", _e, (uintmax_t)_e, _a,      \
                   (uintmax_t)_a);                                                                 \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,        \
                   __LINE__);                                                                      \
            g_test_ctx.current_test_failed = true;                                                 \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define ASSERT_NE(actual, expected)                                                                \
    do {                                                                                           \
        intmax_t _a = (intmax_t)(actual);                                                          \
        intmax_t _e = (intmax_t)(expected);                                                        \
        if (_a == _e) {                                                                            \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: %s != %s\n" ANSI_COLOR_RESET, #actual, \
                   #expected);                                                                     \
            printf("    Values are both: %jd (0x%jx)\n", _a, (uintmax_t)_a);                       \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,        \
                   __LINE__);                                                                      \
            g_test_ctx.current_test_failed = true;                                                 \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define ASSERT_NULL(ptr)                                                                           \
    do {                                                                                           \
        if ((ptr) != NULL) {                                                                       \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: %s is NULL\n" ANSI_COLOR_RESET, #ptr); \
            printf("    Pointer: %p\n", (const void *)(ptr));                                      \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,        \
                   __LINE__);                                                                      \
            g_test_ctx.current_test_failed = true;                                                 \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define ASSERT_NOT_NULL(ptr)                                                                    \
    do {                                                                                        \
        if ((ptr) == NULL) {                                                                    \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: %s is NOT NULL\n" ANSI_COLOR_RESET, \
                   #ptr);                                                                       \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,     \
                   __LINE__);                                                                   \
            g_test_ctx.current_test_failed = true;                                              \
            return;                                                                             \
        }                                                                                       \
    } while (0)

#define ASSERT_OK(expr)                                                                         \
    do {                                                                                        \
        bf_status_t _status = (expr);                                                           \
        if (_status != BF_STATUS_OK) {                                                          \
            printf("    " ANSI_COLOR_RED "ASSERTION FAILED: %s returned %s\n" ANSI_COLOR_RESET, \
                   #expr, bf_status_str(_status));                                              \
            printf("    " ANSI_COLOR_YELLOW "Location: %s:%d\n" ANSI_COLOR_RESET, __FILE__,     \
                   __LINE__);                                                                   \
            g_test_ctx.current_test_failed = true;                                              \
            return;                                                                             \
        }                                                                                       \
    } while (0)

#define RUN_TEST(test_func)                                                                   \
    do {                                                                                      \
        g_test_ctx.tests_run++;                                                               \
        g_test_ctx.current_test_failed = false;                                               \
        printf(ANSI_COLOR_CYAN "[ RUN      ] " ANSI_COLOR_RESET "%s\n", #test_func);          \
        uint64_t _start_ns = test_get_time_ns();                                              \
        test_func();                                                                          \
        uint64_t _elapsed_us = (test_get_time_ns() - _start_ns) / 1000ULL;                    \
        if (g_test_ctx.current_test_failed) {                                                 \
            g_test_ctx.tests_failed++;                                                        \
            printf(ANSI_COLOR_RED "[  FAILED  ] " ANSI_COLOR_RESET "%s (%" PRIu64 " us)\n",   \
                   #test_func, _elapsed_us);                                                  \
        } else {                                                                              \
            g_test_ctx.tests_passed++;                                                        \
            printf(ANSI_COLOR_GREEN "[       OK ] " ANSI_COLOR_RESET "%s (%" PRIu64 " us)\n", \
                   #test_func, _elapsed_us);                                                  \
        }                                                                                     \
    } while (0)

#define TEST_SUITE_SUMMARY()                                                                     \
    do {                                                                                         \
        printf("\n" ANSI_BOLD                                                                    \
               "====================================================\n" ANSI_COLOR_RESET);       \
        printf("Test Suite: %s\n", g_test_ctx.suite_name);                                       \
        printf("Executed:   %u\n", g_test_ctx.tests_run);                                        \
        printf(ANSI_COLOR_GREEN "Passed:     %u\n" ANSI_COLOR_RESET, g_test_ctx.tests_passed);   \
        if (g_test_ctx.tests_failed > 0) {                                                       \
            printf(ANSI_COLOR_RED "Failed:     %u\n" ANSI_COLOR_RESET, g_test_ctx.tests_failed); \
        } else {                                                                                 \
            printf("Failed:     0\n");                                                           \
        }                                                                                        \
        printf(ANSI_BOLD                                                                         \
               "====================================================\n" ANSI_COLOR_RESET);       \
        return (g_test_ctx.tests_failed > 0) ? 1 : 0;                                            \
    } while (0)

#endif /* BLOCKFORGE_TEST_FRAMEWORK_H */
