/**
 * @file signal_handler.h
 * @brief Signals & Graceful Shutdown Subsystem for BlockForge.
 *
 * Provides async-signal-safe signal trapping (SIGINT, SIGTERM, SIGHUP, SIGPIPE),
 * self-pipe notification for event loops, and prioritized graceful cleanup registration.
 */

#ifndef BLOCKFORGE_SIGNAL_HANDLER_H
#define BLOCKFORGE_SIGNAL_HANDLER_H

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BF_SHUTDOWN_PRIO_HIGH   100
#define BF_SHUTDOWN_PRIO_NORMAL  50
#define BF_SHUTDOWN_PRIO_LOW     10

typedef void (*bf_shutdown_cb_t)(void *user_data);

/**
 * @brief Initializes signal handling subsystem, installs sigaction handlers,
 *        creates self-pipe for async-signal-safe polling, and ignores SIGPIPE.
 *
 * @return BF_STATUS_OK on success.
 */
BF_WARN_UNUSED
bf_status_t bf_signal_init(void);

/**
 * @brief Restores default signal handlers, closes self-pipe, and frees callback list.
 */
void bf_signal_destroy(void);

/**
 * @brief Registers a prioritized cleanup callback invoked upon shutdown.
 *
 * Callbacks are executed in descending order of priority.
 *
 * @param cb Function to invoke during shutdown.
 * @param user_data Context pointer passed to callback.
 * @param priority Numerical priority (e.g. BF_SHUTDOWN_PRIO_HIGH).
 * @return BF_STATUS_OK on success.
 */
BF_WARN_UNUSED
bf_status_t bf_signal_register_cleanup(bf_shutdown_cb_t cb, void *user_data, int priority);

/**
 * @brief Checks if a shutdown has been requested (via SIGINT/SIGTERM or programmatic call).
 *
 * Async-signal-safe check.
 *
 * @return true if shutdown in progress, false otherwise.
 */
bool bf_signal_shutdown_requested(void);

/**
 * @brief Programmatically signals a shutdown request.
 *
 * @param signum Simulated signal number (e.g. SIGINT or SIGTERM).
 */
void bf_signal_request_shutdown(int signum);

/**
 * @brief Returns the read-end file descriptor of the self-pipe.
 *
 * Can be registered with select(), poll(), epoll(), or io_uring to wake up
 * event loops upon receiving signals.
 *
 * @return Non-blocking read file descriptor, or -1 if uninitialized.
 */
int bf_signal_get_pipe_read_fd(void);

/**
 * @brief Blocks the calling thread until a shutdown signal is trapped or timeout expires.
 *
 * @param timeout_ms Maximum time to wait in milliseconds (0 = infinite).
 * @return true if shutdown triggered, false if timed out.
 */
bool bf_signal_wait_for_shutdown(uint32_t timeout_ms);

/**
 * @brief Executes all registered cleanup callbacks in descending priority order.
 */
void bf_signal_execute_cleanup(void);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_SIGNAL_HANDLER_H */
