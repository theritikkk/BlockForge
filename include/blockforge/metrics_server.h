/**
 * @file metrics_server.h
 * @brief Embedded HTTP micro-server exposing Prometheus /metrics endpoint.
 */

#ifndef BLOCKFORGE_METRICS_SERVER_H
#define BLOCKFORGE_METRICS_SERVER_H

#include <stdint.h>
#include "blockforge/core.h"
#include "blockforge/metrics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_metrics_server bf_metrics_server_t;

/**
 * @brief Configuration for embedded metrics server.
 */
typedef struct bf_metrics_server_config {
    uint16_t port;                   /**< Port to listen on (0 for OS ephemeral assignment) */
    const char *bind_addr;           /**< Bind address (e.g. "127.0.0.1", NULL defaults to 127.0.0.1) */
    bf_metrics_registry_t *registry; /**< Registry to scrape (NULL uses global registry) */
} bf_metrics_server_config_t;

/**
 * @brief Starts an embedded HTTP micro-server serving /metrics on a background worker thread.
 *
 * @param config Pointer to server configuration.
 * @param out_server Output pointer receiving newly started server handle.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_metrics_server_start(const bf_metrics_server_config_t *config,
                                    bf_metrics_server_t **out_server);

/**
 * @brief Returns the port on which the server is listening.
 * Particularly useful when port 0 was passed to identify the assigned port.
 */
uint16_t bf_metrics_server_get_port(const bf_metrics_server_t *server);

/**
 * @brief Stops the HTTP server, closes listening sockets, and joins the worker thread.
 * @param server Pointer to server handle. Safe to pass NULL.
 */
void bf_metrics_server_stop(bf_metrics_server_t *server);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_METRICS_SERVER_H */
