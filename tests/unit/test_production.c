/**
 * @file test_production.c
 * @brief Unit tests for Production Engineering: Logging, Argument Parsing & Signal Handling.
 */

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/argparse.h"
#include "blockforge/core.h"
#include "blockforge/log.h"
#include "blockforge/signal_handler.h"
#include "test_framework.h"

/* ========================================================================== */
/* Test 1: Structured Logging Severity Levels & Filtering                     */
/* ========================================================================== */

static void test_log_levels_and_filtering(void)
{
    char *buf = NULL;
    size_t size = 0;
    FILE *mem = open_memstream(&buf, &size);
    ASSERT_TRUE(mem != NULL);

    ASSERT_EQ(bf_log_init(BF_LOG_INFO, BF_LOG_FORMAT_TEXT), BF_STATUS_OK);
    bf_log_set_stream(mem);

    /* TRACE and DEBUG should be filtered out */
    BF_LOG_T("test", "Trace message that should not appear");
    BF_LOG_D("test", "Debug message that should not appear");
    bf_log_flush();

    ASSERT_EQ(size, 0ULL);

    /* INFO, WARN, and ERROR should appear */
    BF_LOG_I("test", "Info event recorded");
    BF_LOG_W("test", "Warning alert triggered");
    BF_LOG_E("test", "Error condition occurred");
    bf_log_flush();

    ASSERT_TRUE(size > 0);
    ASSERT_TRUE(strstr(buf, "[INFO ]") != NULL);
    ASSERT_TRUE(strstr(buf, "[WARN ]") != NULL);
    ASSERT_TRUE(strstr(buf, "[ERROR]") != NULL);
    ASSERT_TRUE(strstr(buf, "Trace message") == NULL);

    /* Dynamically adjust level to DEBUG */
    bf_log_set_level(BF_LOG_DEBUG);
    size_t prev_size = size;
    BF_LOG_D("test", "Now debug message appears");
    bf_log_flush();
    ASSERT_TRUE(size > prev_size);
    ASSERT_TRUE(strstr(buf, "Now debug message appears") != NULL);

    bf_log_destroy();
    fclose(mem);
    free(buf);
}

/* ========================================================================== */
/* Test 2: Structured Logging JSON Formatting                                 */
/* ========================================================================== */

static void test_log_json_formatting(void)
{
    char *buf = NULL;
    size_t size = 0;
    FILE *mem = open_memstream(&buf, &size);
    ASSERT_TRUE(mem != NULL);

    ASSERT_EQ(bf_log_init(BF_LOG_DEBUG, BF_LOG_FORMAT_JSON), BF_STATUS_OK);
    bf_log_set_stream(mem);

    BF_LOG_I("telemetry", "Device \"/dev/nvme0n1\" online: test\\path\nnewline");
    bf_log_flush();

    ASSERT_TRUE(size > 0);
    ASSERT_TRUE(strstr(buf, "{\"timestamp\":\"") != NULL);
    ASSERT_TRUE(strstr(buf, "\"level\":\"INFO\"") != NULL);
    ASSERT_TRUE(strstr(buf, "\"module\":\"telemetry\"") != NULL);
    ASSERT_TRUE(
        strstr(buf, "\"msg\":\"Device \\\"/dev/nvme0n1\\\" online: test\\\\path\\nnewline\"") !=
        NULL);

    bf_log_destroy();
    fclose(mem);
    free(buf);
}

/* ========================================================================== */
/* Test 3: CLI Argument Parsing (Flags, Strings, Integers)                    */
/* ========================================================================== */

static void test_argparse_flags_and_types(void)
{
    bf_argparser_t parser;
    bf_argparse_init(&parser, "test_app", "Unit Test Parser", "1.0");

    bool verbose = false;
    const char *config = NULL;
    int64_t workers = 0;
    double threshold = 0.0;

    ASSERT_EQ(bf_argparse_add_flag(&parser, 'v', "verbose", "Verbose mode", &verbose),
              BF_STATUS_OK);
    ASSERT_EQ(bf_argparse_add_string(&parser, 'c', "config", "Config path", &config, false),
              BF_STATUS_OK);
    ASSERT_EQ(bf_argparse_add_int(&parser, 'w', "workers", "Worker count", &workers, false),
              BF_STATUS_OK);
    ASSERT_EQ(bf_argparse_add_double(&parser, 't', "thresh", "Threshold", &threshold, false),
              BF_STATUS_OK);

    char *test_argv[] = {
        (char *)"test_app",     (char *)"-v",       (char *)"-c",  (char *)"/etc/blockforge.conf",
        (char *)"--workers=16", (char *)"--thresh", (char *)"98.5"};
    int argc = sizeof(test_argv) / sizeof(test_argv[0]);

    int sub_idx = -1;
    ASSERT_EQ(bf_argparse_parse(&parser, argc, test_argv, &sub_idx), BF_STATUS_OK);
    ASSERT_TRUE(verbose);
    ASSERT_NOT_NULL(config);
    ASSERT_EQ(strcmp(config, "/etc/blockforge.conf"), 0);
    ASSERT_EQ(workers, 16LL);
    ASSERT_TRUE(threshold > 98.4 && threshold < 98.6);
    ASSERT_EQ(sub_idx, -1);
}

/* ========================================================================== */
/* Test 4: CLI Argument Parsing Errors & Help Detection                       */
/* ========================================================================== */

static void test_argparse_errors_and_help(void)
{
    bf_argparser_t parser;
    bf_argparse_init(&parser, "test_app", "Unit Test Parser", "1.0");

    int64_t val = 0;
    ASSERT_EQ(bf_argparse_add_int(&parser, 'n', "number", "Number option", &val, false),
              BF_STATUS_OK);

    /* 1. Test Unknown Option */
    char *argv_bad[] = {(char *)"test_app", (char *)"--unknown"};
    ASSERT_EQ(bf_argparse_parse(&parser, 2, argv_bad, NULL), BF_ERR_INVALID_ARG);

    /* 2. Test Invalid Number */
    char *argv_not_int[] = {(char *)"test_app", (char *)"-n", (char *)"invalid_digits"};
    ASSERT_EQ(bf_argparse_parse(&parser, 3, argv_not_int, NULL), BF_ERR_INVALID_ARG);

    /* 3. Test Help Flag */
    char *argv_help[] = {(char *)"test_app", (char *)"--help"};
    ASSERT_EQ(bf_argparse_parse(&parser, 2, argv_help, NULL), BF_STATUS_OK);
    ASSERT_TRUE(parser.help_requested);
}

/* ========================================================================== */
/* Test 5: CLI Subcommand Routing                                             */
/* ========================================================================== */

static void test_argparse_subcommands(void)
{
    bf_argparser_t parser;
    bf_argparse_init(&parser, "blockforge", "Subcommand Test", "2.0");

    ASSERT_EQ(bf_argparse_add_subcommand(&parser, "server", "Run server daemon", NULL),
              BF_STATUS_OK);
    ASSERT_EQ(bf_argparse_add_subcommand(&parser, "bench", "Run benchmarks", NULL), BF_STATUS_OK);

    char *argv_sub[] = {(char *)"blockforge", (char *)"bench", (char *)"--dummy"};
    int sub_idx = -1;
    ASSERT_EQ(bf_argparse_parse(&parser, 3, argv_sub, &sub_idx), BF_STATUS_OK);
    ASSERT_EQ(sub_idx, 1); /* "bench" is index 1 */
}

/* ========================================================================== */
/* Test 6: Signals & Self-Pipe Notification                                   */
/* ========================================================================== */

static void test_signal_subsystem_and_pipe(void)
{
    ASSERT_EQ(bf_signal_init(), BF_STATUS_OK);
    ASSERT_FALSE(bf_signal_shutdown_requested());
    ASSERT_TRUE(bf_signal_get_pipe_read_fd() >= 0);

    /* Programmatically request shutdown */
    bf_signal_request_shutdown(SIGTERM);
    ASSERT_TRUE(bf_signal_shutdown_requested());

    /* Wait for shutdown with pipe polling */
    ASSERT_TRUE(bf_signal_wait_for_shutdown(100));

    bf_signal_destroy();
}

/* ========================================================================== */
/* Test 7: Prioritized Graceful Shutdown Callback Pipeline                    */
/* ========================================================================== */

static int g_exec_order[3];
static int g_exec_count = 0;

static void cb_high(void *user_data)
{
    (void)user_data;
    g_exec_order[g_exec_count++] = 100;
}

static void cb_normal(void *user_data)
{
    (void)user_data;
    g_exec_order[g_exec_count++] = 50;
}

static void cb_low(void *user_data)
{
    (void)user_data;
    g_exec_order[g_exec_count++] = 10;
}

static void test_graceful_shutdown_callbacks(void)
{
    ASSERT_EQ(bf_signal_init(), BF_STATUS_OK);

    g_exec_count = 0;
    memset(g_exec_order, 0, sizeof(g_exec_order));

    /* Register in arbitrary order: Low (10), High (100), Normal (50) */
    ASSERT_EQ(bf_signal_register_cleanup(cb_low, NULL, BF_SHUTDOWN_PRIO_LOW), BF_STATUS_OK);
    ASSERT_EQ(bf_signal_register_cleanup(cb_high, NULL, BF_SHUTDOWN_PRIO_HIGH), BF_STATUS_OK);
    ASSERT_EQ(bf_signal_register_cleanup(cb_normal, NULL, BF_SHUTDOWN_PRIO_NORMAL), BF_STATUS_OK);

    /* Execute cleanup */
    bf_signal_execute_cleanup();

    ASSERT_EQ(g_exec_count, 3);
    /* Strict verification of descending priority order: High (100) -> Normal (50) -> Low (10) */
    ASSERT_EQ(g_exec_order[0], 100);
    ASSERT_EQ(g_exec_order[1], 50);
    ASSERT_EQ(g_exec_order[2], 10);

    bf_signal_destroy();
}

/* ========================================================================== */
/* Test Suite Entry Point                                                     */
/* ========================================================================== */

int main(void)
{
    TEST_SUITE_INIT("Production Engineering: Logging, Argparse & Signals");

    RUN_TEST(test_log_levels_and_filtering);
    RUN_TEST(test_log_json_formatting);
    RUN_TEST(test_argparse_flags_and_types);
    RUN_TEST(test_argparse_errors_and_help);
    RUN_TEST(test_argparse_subcommands);
    RUN_TEST(test_signal_subsystem_and_pipe);
    RUN_TEST(test_graceful_shutdown_callbacks);

    TEST_SUITE_SUMMARY();
}
