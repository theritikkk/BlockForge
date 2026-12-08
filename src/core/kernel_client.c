/**
 * @file kernel_client.c
 * @brief Implementation of BlockForge userspace kernel client.
 */

#include "blockforge/kernel_client.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/ioctl.h>
#endif

/* ========================================================================== */
/* In-Memory Kernel Emulation State                                           */
/* ========================================================================== */

typedef struct bf_emu_state {
    pthread_mutex_t lock;
    bool            initialized;
    uint32_t        state;
    uint32_t        active_clients;
    uint64_t        total_commands;
    uint64_t        total_bytes;
    struct timespec load_time;
    uint32_t        debug_level;
} bf_emu_state_t;

static bf_emu_state_t g_emu = {
    .lock           = PTHREAD_MUTEX_INITIALIZER,
    .initialized    = false,
    .state          = BF_DRIVER_STATE_UNINIT,
    .active_clients = 0U,
    .total_commands = 0ULL,
    .total_bytes    = 0ULL,
    .load_time      = {0, 0},
    .debug_level    = 0U,
};

static void bf_emu_ensure_init(void)
{
    if (!g_emu.initialized) {
        (void)clock_gettime(CLOCK_MONOTONIC, &g_emu.load_time);
        g_emu.state = BF_DRIVER_STATE_IDLE;
        g_emu.active_clients = 0U;
        g_emu.total_commands = 0ULL;
        g_emu.total_bytes = 0ULL;
        g_emu.debug_level = 0U;
        g_emu.initialized = true;
    }
}

/* ========================================================================== */
/* Client Handle Definition                                                   */
/* ========================================================================== */

struct bf_kernel_client {
    int  fd;
    bool is_live;
};

/* ========================================================================== */
/* Public API Implementation                                                  */
/* ========================================================================== */

bf_status_t bf_kernel_client_open(bf_kernel_client_t **out_client)
{
    bf_kernel_client_t *cli;

    if (out_client == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    cli = (bf_kernel_client_t *)calloc(1U, sizeof(*cli));
    if (cli == NULL) {
        return BF_ERR_NO_MEM;
    }

    cli->fd = -1;
    cli->is_live = false;

    /* Attempt to open real Linux character device node if present */
    cli->fd = open(BF_DEV_CTRL_PATH, O_RDWR);
    if (cli->fd >= 0) {
        cli->is_live = true;
    } else {
        /* Fall back to transparent in-memory kernel emulation */
        (void)pthread_mutex_lock(&g_emu.lock);
        bf_emu_ensure_init();
        g_emu.active_clients++;
        g_emu.state = BF_DRIVER_STATE_ACTIVE;
        (void)pthread_mutex_unlock(&g_emu.lock);
    }

    *out_client = cli;
    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_close(bf_kernel_client_t *client)
{
    if (client == NULL) {
        return BF_STATUS_OK;
    }

    if (client->is_live) {
        if (client->fd >= 0) {
            (void)close(client->fd);
            client->fd = -1;
        }
    } else {
        (void)pthread_mutex_lock(&g_emu.lock);
        if (g_emu.active_clients > 0U) {
            g_emu.active_clients--;
        }
        if (g_emu.active_clients == 0U) {
            g_emu.state = BF_DRIVER_STATE_IDLE;
        }
        (void)pthread_mutex_unlock(&g_emu.lock);
    }

    free(client);
    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_get_version(bf_kernel_client_t *client, bf_ioctl_version_t *out_ver)
{
    if (client == NULL || out_ver == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
#ifdef __linux__
        int ret = ioctl(client->fd, BF_IOCTL_GET_VERSION, out_ver);
        if (ret < 0) {
            return BF_ERR_IO;
        }
        return BF_STATUS_OK;
#else
        return BF_ERR_UNSUPPORTED;
#endif
    }

    /* Emulation response */
    (void)memset(out_ver, 0, sizeof(*out_ver));
    out_ver->major = BF_KMOD_VERSION_MAJOR;
    out_ver->minor = BF_KMOD_VERSION_MINOR;
    out_ver->patch = BF_KMOD_VERSION_PATCH;
    out_ver->abi_revision = BF_KMOD_ABI_REVISION;
    out_ver->capabilities = BF_CAP_DIRECT_IO | BF_CAP_BLK_MQ |
                            BF_CAP_NVME_PRP | BF_CAP_RING_BUFFER;
    (void)strncpy(out_ver->driver_name, BF_CHRDEV_NAME, sizeof(out_ver->driver_name) - 1U);

    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_get_status(bf_kernel_client_t *client, bf_ioctl_status_t *out_status)
{
    struct timespec now;
    int64_t uptime_sec;

    if (client == NULL || out_status == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
#ifdef __linux__
        int ret = ioctl(client->fd, BF_IOCTL_GET_STATUS, out_status);
        if (ret < 0) {
            return BF_ERR_IO;
        }
        return BF_STATUS_OK;
#else
        return BF_ERR_UNSUPPORTED;
#endif
    }

    /* Emulation response */
    (void)pthread_mutex_lock(&g_emu.lock);
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    uptime_sec = (int64_t)(now.tv_sec - g_emu.load_time.tv_sec);

    (void)memset(out_status, 0, sizeof(*out_status));
    out_status->state = g_emu.state;
    out_status->active_clients = g_emu.active_clients;
    out_status->total_commands = g_emu.total_commands;
    out_status->total_bytes = g_emu.total_bytes;
    out_status->uptime_seconds = (uptime_sec > 0) ? (uint64_t)uptime_sec : 0ULL;
    out_status->kernel_mem_bytes = 4096ULL;
    out_status->debug_level = g_emu.debug_level;
    out_status->reserved = 0U;
    (void)pthread_mutex_unlock(&g_emu.lock);

    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_reset_stats(bf_kernel_client_t *client)
{
    if (client == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
#ifdef __linux__
        int ret = ioctl(client->fd, BF_IOCTL_RESET_STATS);
        if (ret < 0) {
            return BF_ERR_IO;
        }
        return BF_STATUS_OK;
#else
        return BF_ERR_UNSUPPORTED;
#endif
    }

    (void)pthread_mutex_lock(&g_emu.lock);
    g_emu.total_commands = 0ULL;
    g_emu.total_bytes = 0ULL;
    (void)pthread_mutex_unlock(&g_emu.lock);

    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_submit_cmd(bf_kernel_client_t *client, bf_ioctl_cmd_t *cmd)
{
    struct timespec ts_start, ts_end;
    uint64_t elapsed_ns;

    if (client == NULL || cmd == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
#ifdef __linux__
        int ret = ioctl(client->fd, BF_IOCTL_SUBMIT_CMD, cmd);
        if (ret < 0) {
            return (errno == EINVAL) ? BF_ERR_INVALID_ARG : BF_ERR_IO;
        }
        return BF_STATUS_OK;
#else
        return BF_ERR_UNSUPPORTED;
#endif
    }

    /* Emulation response */
    (void)clock_gettime(CLOCK_MONOTONIC, &ts_start);

    /* Validate opcode */
    switch (cmd->cmd_type) {
        case BF_CMD_TYPE_PING:
        case BF_CMD_TYPE_SYNC:
        case BF_CMD_TYPE_BARRIER:
        case BF_CMD_TYPE_ECHO:
            break;
        default:
            return BF_ERR_INVALID_ARG;
    }

    (void)pthread_mutex_lock(&g_emu.lock);
    g_emu.total_commands++;
    g_emu.total_bytes += ((uint64_t)cmd->num_blocks * (uint64_t)cmd->block_size);
    (void)pthread_mutex_unlock(&g_emu.lock);

    (void)clock_gettime(CLOCK_MONOTONIC, &ts_end);
    elapsed_ns = (uint64_t)((ts_end.tv_sec - ts_start.tv_sec) * 1000000000L +
                            (ts_end.tv_nsec - ts_start.tv_nsec));

    cmd->latency_ns = (elapsed_ns == 0ULL) ? 42ULL : elapsed_ns;
    cmd->status = 0;

    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_register_ring(bf_kernel_client_t *client, const bf_ioctl_ring_cfg_t *cfg)
{
    if (client == NULL || cfg == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    /* Ring size must be non-zero power of two */
    if (cfg->ring_entries == 0U || (cfg->ring_entries & (cfg->ring_entries - 1U)) != 0U) {
        return BF_ERR_INVALID_ARG;
    }
    if (cfg->sq_ring_addr == 0ULL || cfg->cq_ring_addr == 0ULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
#ifdef __linux__
        int ret = ioctl(client->fd, BF_IOCTL_REGISTER_RING, cfg);
        if (ret < 0) {
            return (errno == EINVAL) ? BF_ERR_INVALID_ARG : BF_ERR_IO;
        }
        return BF_STATUS_OK;
#else
        return BF_ERR_UNSUPPORTED;
#endif
    }

    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_read_sysfs(bf_kernel_client_t *client, const char *attr_name,
                                        char *buf, size_t buf_len)
{
    if (client == NULL || attr_name == NULL || buf == NULL || buf_len == 0U) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
        char path[256];
        int sfd;
        ssize_t bytes_read;

        (void)snprintf(path, sizeof(path), "%s/%s/%s",
                       BF_SYSFS_CLASS_PATH, BF_CHRDEV_NAME, attr_name);

        sfd = open(path, O_RDONLY);
        if (sfd < 0) {
            return (errno == ENOENT) ? BF_ERR_NOT_FOUND : BF_ERR_IO;
        }

        bytes_read = read(sfd, buf, buf_len - 1U);
        (void)close(sfd);

        if (bytes_read < 0) {
            return BF_ERR_IO;
        }
        buf[bytes_read] = '\0';
        return BF_STATUS_OK;
    }

    /* Emulation sysfs reader */
    (void)pthread_mutex_lock(&g_emu.lock);

    if (strcmp(attr_name, "version") == 0) {
        (void)snprintf(buf, buf_len, "%u.%u.%u (ABI rev %u)\n",
                       BF_KMOD_VERSION_MAJOR, BF_KMOD_VERSION_MINOR,
                       BF_KMOD_VERSION_PATCH, BF_KMOD_ABI_REVISION);
    } else if (strcmp(attr_name, "status") == 0) {
        const char *st_str = (g_emu.state == BF_DRIVER_STATE_ACTIVE) ? "active" :
                             (g_emu.state == BF_DRIVER_STATE_IDLE)   ? "idle" : "uninitialized";
        (void)snprintf(buf, buf_len, "%s\n", st_str);
    } else if (strcmp(attr_name, "commands_total") == 0) {
        (void)snprintf(buf, buf_len, "%llu\n", (unsigned long long)g_emu.total_commands);
    } else if (strcmp(attr_name, "debug_level") == 0) {
        (void)snprintf(buf, buf_len, "%u\n", g_emu.debug_level);
    } else {
        (void)pthread_mutex_unlock(&g_emu.lock);
        return BF_ERR_NOT_FOUND;
    }

    (void)pthread_mutex_unlock(&g_emu.lock);
    return BF_STATUS_OK;
}

bf_status_t bf_kernel_client_write_sysfs(bf_kernel_client_t *client, const char *attr_name,
                                         const char *val)
{
    if (client == NULL || attr_name == NULL || val == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (client->is_live) {
        char path[256];
        int sfd;
        size_t len;
        ssize_t bytes_written;

        (void)snprintf(path, sizeof(path), "%s/%s/%s",
                       BF_SYSFS_CLASS_PATH, BF_CHRDEV_NAME, attr_name);

        sfd = open(path, O_WRONLY);
        if (sfd < 0) {
            if (errno == ENOENT) {
                return BF_ERR_NOT_FOUND;
            }
            if (errno == EACCES || errno == EPERM) {
                /*
                 * Read-only attributes (no store handler) are exported 0444 and
                 * refuse write opens even for root; match the emulation and
                 * report them as unsupported rather than as an I/O failure.
                 */
                struct stat st;
                if (stat(path, &st) == 0 && (st.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0) {
                    return BF_ERR_UNSUPPORTED;
                }
            }
            return BF_ERR_IO;
        }

        len = strlen(val);
        bytes_written = write(sfd, val, len);
        int write_errno = errno; /* close() may clobber errno */
        (void)close(sfd);

        if (bytes_written < 0) {
            /* The driver's store handlers reject unparsable values with -EINVAL */
            return (write_errno == EINVAL) ? BF_ERR_INVALID_ARG : BF_ERR_IO;
        }
        return BF_STATUS_OK;
    }

    /* Emulation sysfs writer */
    (void)pthread_mutex_lock(&g_emu.lock);

    if (strcmp(attr_name, "debug_level") == 0) {
        char *endptr = NULL;
        unsigned long parsed = strtoul(val, &endptr, 10);
        if (endptr == val) {
            (void)pthread_mutex_unlock(&g_emu.lock);
            return BF_ERR_INVALID_ARG;
        }
        g_emu.debug_level = (uint32_t)parsed;
    } else {
        /* Other sysfs nodes are read-only */
        (void)pthread_mutex_unlock(&g_emu.lock);
        return BF_ERR_UNSUPPORTED;
    }

    (void)pthread_mutex_unlock(&g_emu.lock);
    return BF_STATUS_OK;
}

bool bf_kernel_client_is_live_kernel(const bf_kernel_client_t *client)
{
    return (client != NULL) ? client->is_live : false;
}
