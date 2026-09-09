/**
 * @file signal_handler.c
 * @brief Implementation of Signals & Graceful Shutdown Subsystem.
 */

#include "blockforge/signal_handler.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BF_MAX_CLEANUP_CBS 32

typedef struct cleanup_entry {
    bf_shutdown_cb_t cb;
    void            *user_data;
    int              priority;
} cleanup_entry_t;

static volatile sig_atomic_t g_shutdown_requested = 0;
static volatile sig_atomic_t g_last_signal = 0;
static int                   g_signal_pipe[2] = { -1, -1 };

static pthread_mutex_t g_cb_mutex = PTHREAD_MUTEX_INITIALIZER;
static cleanup_entry_t g_cleanup_cbs[BF_MAX_CLEANUP_CBS];
static size_t          g_num_cleanup_cbs = 0;

static struct sigaction g_old_sigint;
static struct sigaction g_old_sigterm;
static struct sigaction g_old_sighup;
static struct sigaction g_old_sigpipe;
static bool             g_signals_installed = false;

/* ========================================================================== */
/* Async-Signal-Safe Signal Handler                                           */
/* ========================================================================== */

static void sig_handler(int signum)
{
    g_shutdown_requested = 1;
    g_last_signal = signum;

    if (g_signal_pipe[1] >= 0) {
        char sig_byte = (char)signum;
        /* write() is async-signal-safe as per POSIX */
        ssize_t ret = write(g_signal_pipe[1], &sig_byte, 1);
        (void)ret;
    }
}

/* ========================================================================== */
/* Public API Implementation                                                  */
/* ========================================================================== */

bf_status_t bf_signal_init(void)
{
    pthread_mutex_lock(&g_cb_mutex);
    if (g_signals_installed) {
        pthread_mutex_unlock(&g_cb_mutex);
        return BF_STATUS_OK;
    }

    g_shutdown_requested = 0;
    g_last_signal = 0;
    g_num_cleanup_cbs = 0;

    /* Initialize Self-Pipe */
    if (pipe(g_signal_pipe) != 0) {
        pthread_mutex_unlock(&g_cb_mutex);
        return BF_ERR_IO;
    }

    /* Set non-blocking on both pipe descriptors */
    int flags0 = fcntl(g_signal_pipe[0], F_GETFL, 0);
    if (flags0 >= 0) {
        (void)fcntl(g_signal_pipe[0], F_SETFL, flags0 | O_NONBLOCK);
    }
    int flags1 = fcntl(g_signal_pipe[1], F_GETFL, 0);
    if (flags1 >= 0) {
        (void)fcntl(g_signal_pipe[1], F_SETFL, flags1 | O_NONBLOCK);
    }

    /* Configure Sigaction Handlers */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    (void)sigaction(SIGINT, &sa, &g_old_sigint);
    (void)sigaction(SIGTERM, &sa, &g_old_sigterm);
    (void)sigaction(SIGHUP, &sa, &g_old_sighup);

    /* Safely ignore SIGPIPE to prevent socket writes from killing daemon */
    struct sigaction sa_pipe;
    memset(&sa_pipe, 0, sizeof(sa_pipe));
    sa_pipe.sa_handler = SIG_IGN;
    sigemptyset(&sa_pipe.sa_mask);
    (void)sigaction(SIGPIPE, &sa_pipe, &g_old_sigpipe);

    g_signals_installed = true;
    pthread_mutex_unlock(&g_cb_mutex);

    return BF_STATUS_OK;
}

void bf_signal_destroy(void)
{
    pthread_mutex_lock(&g_cb_mutex);
    if (!g_signals_installed) {
        pthread_mutex_unlock(&g_cb_mutex);
        return;
    }

    /* Restore old signal actions */
    (void)sigaction(SIGINT, &g_old_sigint, NULL);
    (void)sigaction(SIGTERM, &g_old_sigterm, NULL);
    (void)sigaction(SIGHUP, &g_old_sighup, NULL);
    (void)sigaction(SIGPIPE, &g_old_sigpipe, NULL);

    if (g_signal_pipe[0] >= 0) {
        close(g_signal_pipe[0]);
        g_signal_pipe[0] = -1;
    }
    if (g_signal_pipe[1] >= 0) {
        close(g_signal_pipe[1]);
        g_signal_pipe[1] = -1;
    }

    g_num_cleanup_cbs = 0;
    g_signals_installed = false;
    pthread_mutex_unlock(&g_cb_mutex);
}

bf_status_t bf_signal_register_cleanup(bf_shutdown_cb_t cb, void *user_data, int priority)
{
    if (cb == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&g_cb_mutex);
    if (g_num_cleanup_cbs >= BF_MAX_CLEANUP_CBS) {
        pthread_mutex_unlock(&g_cb_mutex);
        return BF_ERR_BUSY;
    }

    /* Insert ordered by descending priority */
    size_t insert_idx = g_num_cleanup_cbs;
    for (size_t i = 0; i < g_num_cleanup_cbs; ++i) {
        if (priority > g_cleanup_cbs[i].priority) {
            insert_idx = i;
            break;
        }
    }

    /* Shift entries */
    for (size_t i = g_num_cleanup_cbs; i > insert_idx; --i) {
        g_cleanup_cbs[i] = g_cleanup_cbs[i - 1];
    }

    g_cleanup_cbs[insert_idx].cb = cb;
    g_cleanup_cbs[insert_idx].user_data = user_data;
    g_cleanup_cbs[insert_idx].priority = priority;
    g_num_cleanup_cbs++;

    pthread_mutex_unlock(&g_cb_mutex);
    return BF_STATUS_OK;
}

bool bf_signal_shutdown_requested(void)
{
    return (g_shutdown_requested != 0);
}

void bf_signal_request_shutdown(int signum)
{
    sig_handler(signum > 0 ? signum : SIGTERM);
}

int bf_signal_get_pipe_read_fd(void)
{
    return g_signal_pipe[0];
}

bool bf_signal_wait_for_shutdown(uint32_t timeout_ms)
{
    if (bf_signal_shutdown_requested()) {
        return true;
    }

    int read_fd = g_signal_pipe[0];
    if (read_fd < 0) {
        return false;
    }

    struct pollfd pfd;
    pfd.fd = read_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int poll_timeout = (timeout_ms == 0) ? -1 : (int)timeout_ms;
    int ret = poll(&pfd, 1, poll_timeout);

    if (ret > 0 && (pfd.revents & POLLIN)) {
        char dummy[16];
        ssize_t n = read(read_fd, dummy, sizeof(dummy));
        (void)n;
        return true;
    }

    return bf_signal_shutdown_requested();
}

void bf_signal_execute_cleanup(void)
{
    pthread_mutex_lock(&g_cb_mutex);
    for (size_t i = 0; i < g_num_cleanup_cbs; ++i) {
        if (g_cleanup_cbs[i].cb != NULL) {
            g_cleanup_cbs[i].cb(g_cleanup_cbs[i].user_data);
        }
    }
    g_num_cleanup_cbs = 0;
    pthread_mutex_unlock(&g_cb_mutex);
}
