/**
 * @file bf_server.c
 * @brief BlockForge Production Storage Server Daemon & Operations CLI.
 *
 * Demonstrates complete Phase 18 Production Engineering:
 * - POSIX argument parsing with typed options and help generation
 * - Structured logging (JSON or colored text with microsecond timestamps)
 * - Async-signal-safe signal trapping (SIGINT, SIGTERM, SIGHUP, SIGPIPE)
 * - Prioritized graceful shutdown hooks draining queues and flushing storage
 */

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/argparse.h"
#include "blockforge/core.h"
#include "blockforge/log.h"
#include "blockforge/signal_handler.h"
#include "blockforge/virtual_bdev.h"

typedef struct server_ctx {
    const char *config_path;
    const char *log_level_str;
    bool        json_logging;
    int64_t     workers;
    int64_t     queue_depth;
    int64_t     run_duration_sec;
    bool        daemon_mode;

    /* Live State */
    bf_virtual_bdev_t *bdev;
    uint64_t           requests_served;
    bool               quiesced;
} server_ctx_t;

static server_ctx_t g_server_ctx;

/* ========================================================================== */
/* Graceful Shutdown Callbacks (Ordered by Priority)                          */
/* ========================================================================== */

static void cleanup_prio_high_quiesce(void *user_data)
{
    server_ctx_t *ctx = (server_ctx_t *)user_data;
    BF_LOG_I("server", "Phase 1 Shutdown [Priority HIGH]: Quiescing I/O admissions and draining queues...");
    ctx->quiesced = true;
}

static void cleanup_prio_normal_flush(void *user_data)
{
    server_ctx_t *ctx = (server_ctx_t *)user_data;
    BF_LOG_I("server", "Phase 2 Shutdown [Priority NORMAL]: Syncing Page Cache, dirty writeback & WAL flush...");
    if (ctx->bdev != NULL) {
        BF_IGNORE_STATUS(bf_virtual_bdev_flush(ctx->bdev));
    }
}

static void cleanup_prio_low_release(void *user_data)
{
    server_ctx_t *ctx = (server_ctx_t *)user_data;
    BF_LOG_I("server", "Phase 3 Shutdown [Priority LOW]: Unregistering block devices and releasing memory...");
    if (ctx->bdev != NULL) {
        (void)bf_virtual_bdev_close(ctx->bdev);
        ctx->bdev = NULL;
    }
    BF_LOG_I("server", "Graceful shutdown finalized. Total requests served: %llu",
             (unsigned long long)ctx->requests_served);
    bf_log_flush();
}

/* ========================================================================== */
/* Main Server Daemon Entry Point                                             */
/* ========================================================================== */

int main(int argc, char **argv)
{
    memset(&g_server_ctx, 0, sizeof(g_server_ctx));
    g_server_ctx.workers = 4;
    g_server_ctx.queue_depth = 64;
    g_server_ctx.log_level_str = "info";
    g_server_ctx.run_duration_sec = 0;

    /* 1. Argument Parsing */
    bf_argparser_t parser;
    bf_argparse_init(&parser, "bf_server",
                     "BlockForge Production Storage Engine Daemon",
                     "2.0.0");

    (void)bf_argparse_add_string(&parser, 'c', "config", "Path to server configuration file",
                                 &g_server_ctx.config_path, false);
    (void)bf_argparse_add_string(&parser, 'l', "log-level", "Minimum log level (trace, debug, info, warn, error)",
                                 &g_server_ctx.log_level_str, false);
    (void)bf_argparse_add_flag(&parser, 'j', "json", "Output structured JSON log entries",
                               &g_server_ctx.json_logging);
    (void)bf_argparse_add_int(&parser, 'w', "workers", "Number of concurrent worker threads (default: 4)",
                              &g_server_ctx.workers, false);
    (void)bf_argparse_add_int(&parser, 'q', "queue-depth", "Hardware queue submission depth (default: 64)",
                              &g_server_ctx.queue_depth, false);
    (void)bf_argparse_add_int(&parser, 't', "timeout", "Simulated run timeout in seconds (0 = run forever)",
                              &g_server_ctx.run_duration_sec, false);
    (void)bf_argparse_add_flag(&parser, 'd', "daemon", "Run as background storage daemon",
                               &g_server_ctx.daemon_mode);

    int sub_idx = -1;
    bf_status_t parse_st = bf_argparse_parse(&parser, argc, argv, &sub_idx);
    if (parse_st != BF_STATUS_OK) {
        return 1;
    }

    if (parser.help_requested) {
        bf_argparse_print_help(&parser, stdout);
        return 0;
    }
    if (parser.version_requested) {
        bf_argparse_print_version(&parser, stdout);
        return 0;
    }

    /* 2. Logging Subsystem Initialization */
    bf_log_level_t log_lvl = bf_log_level_parse(g_server_ctx.log_level_str);
    bf_log_format_t log_fmt = g_server_ctx.json_logging ? BF_LOG_FORMAT_JSON : BF_LOG_FORMAT_TEXT;
    BF_IGNORE_STATUS(bf_log_init(log_lvl, log_fmt));

    BF_LOG_I("server", "BlockForge Production Storage Engine v%s initializing...", parser.version);
    BF_LOG_I("server", "Configuration: workers=%lld, queue_depth=%lld, log_level=%s, format=%s",
             (long long)g_server_ctx.workers, (long long)g_server_ctx.queue_depth,
             bf_log_level_str(log_lvl), g_server_ctx.json_logging ? "JSON" : "TEXT");

    /* 3. Signal Handling Subsystem */
    if (bf_signal_init() != BF_STATUS_OK) {
        BF_LOG_F("server", "Failed to initialize signal handling subsystem");
        bf_log_destroy();
        return 1;
    }

    /* Register prioritized shutdown hooks */
    BF_IGNORE_STATUS(bf_signal_register_cleanup(cleanup_prio_high_quiesce, &g_server_ctx, BF_SHUTDOWN_PRIO_HIGH));
    BF_IGNORE_STATUS(bf_signal_register_cleanup(cleanup_prio_normal_flush, &g_server_ctx, BF_SHUTDOWN_PRIO_NORMAL));
    BF_IGNORE_STATUS(bf_signal_register_cleanup(cleanup_prio_low_release, &g_server_ctx, BF_SHUTDOWN_PRIO_LOW));

    /* 4. Instantiate Virtual Block Device Subsystem */
    bf_status_t bdev_st = bf_virtual_bdev_open(NULL, 64, &g_server_ctx.bdev);
    if (bdev_st != BF_STATUS_OK) {
        BF_LOG_F("server", "Failed to initialize backing block storage (st=%d)", bdev_st);
        bf_signal_destroy();
        bf_log_destroy();
        return 1;
    }
    bf_bdev_geometry_t geom;
    BF_IGNORE_STATUS(bf_virtual_bdev_get_geometry(g_server_ctx.bdev, &geom));
    BF_LOG_I("server", "Virtual block device registered: capacity=%.2f MiB, sectors=%llu",
             (double)geom.capacity_bytes / (1024.0 * 1024.0),
             (unsigned long long)geom.total_sectors);

    /* 5. Main Execution Loop */
    BF_LOG_I("server", "Engine ready. Listening for requests and signal traps (Ctrl+C / SIGTERM to stop)...");

    struct timespec loop_start;
    clock_gettime(CLOCK_MONOTONIC, &loop_start);
    uint8_t io_buf[4096];
    memset(io_buf, 0xA5, sizeof(io_buf));

    while (!bf_signal_shutdown_requested()) {
        /* Check simulated timeout if requested */
        if (g_server_ctx.run_duration_sec > 0) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if ((now.tv_sec - loop_start.tv_sec) >= g_server_ctx.run_duration_sec) {
                BF_LOG_I("server", "Simulated run timeout (%lld s) reached; initiating graceful shutdown",
                         (long long)g_server_ctx.run_duration_sec);
                bf_signal_request_shutdown(SIGTERM);
                break;
            }
        }

        /* Perform simulated non-blocking storage request batch */
        if (!g_server_ctx.quiesced) {
            uint64_t lba = (g_server_ctx.requests_served % 1000) * 8;
            bf_status_t st = bf_virtual_bdev_write(g_server_ctx.bdev, lba, 8, io_buf);
            if (st == BF_STATUS_OK) {
                g_server_ctx.requests_served++;
                if ((g_server_ctx.requests_served % 500) == 0) {
                    BF_LOG_D("server", "Heartbeat: served %llu block requests",
                             (unsigned long long)g_server_ctx.requests_served);
                }
            }
        }

        /* Wait for signal event on self-pipe with 50 ms timeout */
        (void)bf_signal_wait_for_shutdown(50);
    }

    /* 6. Execute Graceful Shutdown */
    BF_LOG_W("server", "Shutdown signal received! Commencing graceful teardown pipeline...");
    bf_signal_execute_cleanup();

    bf_signal_destroy();
    bf_log_destroy();

    return 0;
}
