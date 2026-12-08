/**
 * @file kernel_client.h
 * @brief Userspace client interface for communicating with the BlockForge Linux kernel module.
 *
 * Provides a dual-mode communication layer:
 * 1. Live Linux kernel mode: Directly communicates with /dev/blockforge_ctrl via ioctl()
 *    and /sys/class/blockforge/ attributes.
 * 2. In-memory emulation mode: When running off-Linux or without the kernel module loaded,
 *    simulates the exact same driver state machine and sysfs attributes, enabling
 *    100% test coverage and sanitizer verification on any host.
 */

#ifndef BLOCKFORGE_KERNEL_CLIENT_H
#define BLOCKFORGE_KERNEL_CLIENT_H

#include "blockforge/core.h"
#include "blockforge/kernel_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque handle to a BlockForge kernel client session.
 */
typedef struct bf_kernel_client bf_kernel_client_t;

/**
 * @brief Opens a connection to the BlockForge kernel module.
 *
 * Checks for the presence of /dev/blockforge_ctrl. If present and accessible,
 * establishes a live kernel channel. Otherwise, transparently falls back to
 * the high-fidelity in-memory kernel emulation mode.
 *
 * @param[out] out_client Pointer to store the created client handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_open(bf_kernel_client_t **out_client);

/**
 * @brief Closes the client session and releases associated resources.
 *
 * @param client Client handle to close (safe if NULL).
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
bf_status_t bf_kernel_client_close(bf_kernel_client_t *client);

/**
 * @brief Queries the kernel module version and capabilities.
 *
 * Dispatches BF_IOCTL_GET_VERSION.
 *
 * @param client Client handle.
 * @param[out] out_ver Pointer to destination version struct.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_get_version(bf_kernel_client_t *client, bf_ioctl_version_t *out_ver);

/**
 * @brief Queries real-time runtime status, telemetry, and metrics from the driver.
 *
 * Dispatches BF_IOCTL_GET_STATUS.
 *
 * @param client Client handle.
 * @param[out] out_status Pointer to destination status struct.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_get_status(bf_kernel_client_t *client, bf_ioctl_status_t *out_status);

/**
 * @brief Resets monotonic command and byte counters in the driver.
 *
 * Dispatches BF_IOCTL_RESET_STATS.
 *
 * @param client Client handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
bf_status_t bf_kernel_client_reset_stats(bf_kernel_client_t *client);

/**
 * @brief Submits a storage or diagnostic command to the kernel driver.
 *
 * Dispatches BF_IOCTL_SUBMIT_CMD. Updates the command's status and latency_ns fields.
 *
 * @param client Client handle.
 * @param[in,out] cmd Pointer to command struct to submit and receive completion.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_submit_cmd(bf_kernel_client_t *client, bf_ioctl_cmd_t *cmd);

/**
 * @brief Registers a userspace shared memory ring buffer with the driver.
 *
 * Dispatches BF_IOCTL_REGISTER_RING (Phase 15 preparation).
 *
 * @param client Client handle.
 * @param cfg Pointer to ring buffer configuration struct.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_register_ring(bf_kernel_client_t *client,
                                           const bf_ioctl_ring_cfg_t *cfg);

/**
 * @brief Reads a sysfs attribute from the BlockForge driver.
 *
 * On live Linux hosts, reads from /sys/class/blockforge/blockforge_ctrl/<attr_name>.
 * In emulation mode, retrieves the attribute value from the simulated sysfs model.
 *
 * @param client Client handle.
 * @param attr_name Name of the sysfs attribute (e.g., "version", "status", "commands_total", "debug_level").
 * @param[out] buf Buffer to receive the attribute text.
 * @param buf_len Size of buffer in bytes.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_read_sysfs(bf_kernel_client_t *client, const char *attr_name,
                                        char *buf, size_t buf_len);

/**
 * @brief Writes a sysfs attribute to the BlockForge driver.
 *
 * On live Linux hosts, writes to /sys/class/blockforge/blockforge_ctrl/<attr_name>.
 * In emulation mode, updates the simulated sysfs attribute.
 *
 * @param client Client handle.
 * @param attr_name Name of the sysfs attribute (e.g., "debug_level").
 * @param val String value to write.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_kernel_client_write_sysfs(bf_kernel_client_t *client, const char *attr_name,
                                         const char *val);

/**
 * @brief Checks whether the client is connected to a live Linux kernel module.
 *
 * @param client Client handle.
 * @return true if connected to real /dev/blockforge_ctrl, false if using emulation.
 */
bool bf_kernel_client_is_live_kernel(const bf_kernel_client_t *client);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_KERNEL_CLIENT_H */
