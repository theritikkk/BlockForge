/**
 * @file metrics_server.c
 * @brief Embedded POSIX socket micro-server serving Prometheus /metrics endpoint.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "blockforge/metrics.h"
#include "blockforge/metrics_server.h"

struct bf_metrics_server {
    int listen_fd;
    int shutdown_pipe[2];
    uint16_t port;
    pthread_t worker_thread;
    bf_metrics_registry_t *registry;
};

static void safe_send(int fd, const void *data, size_t len)
{
#if defined(SO_NOSIGPIPE)
    int opt = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &opt, (socklen_t)sizeof(opt));
    (void)write(fd, data, len);
#elif defined(MSG_NOSIGNAL)
    (void)send(fd, data, len, MSG_NOSIGNAL);
#else
    (void)write(fd, data, len);
#endif
}

static void handle_client_request(int client_fd, const bf_metrics_registry_t *reg)
{
    char req_buf[1024];
    ssize_t n = read(client_fd, req_buf, sizeof(req_buf) - 1U);
    if (n <= 0) {
        return;
    }
    req_buf[n] = '\0';

    if (strncmp(req_buf, "GET /metrics", 12) == 0) {
        /* Allocate dynamic export buffer (64 KB) */
        size_t prom_cap = 65536U;
        char *prom_buf = (char *)malloc(prom_cap);
        if (prom_buf == NULL) {
            const char *err500 = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: "
                                 "0\r\nConnection: close\r\n\r\n";
            safe_send(client_fd, err500, strlen(err500));
            return;
        }

        size_t written = 0U;
        bf_status_t status = bf_metrics_export_prometheus(reg, prom_buf, prom_cap, &written);
        if (status != BF_STATUS_OK) {
            free(prom_buf);
            const char *err500 = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: "
                                 "0\r\nConnection: close\r\n\r\n";
            safe_send(client_fd, err500, strlen(err500));
            return;
        }

        char header[256];
        int hdr_len = snprintf(header, sizeof(header),
                               "HTTP/1.1 200 OK\r\n"
                               "Content-Type: text/plain; version=0.0.4; charset=utf-8\r\n"
                               "Content-Length: %zu\r\n"
                               "Connection: close\r\n\r\n",
                               written);
        if (hdr_len > 0) {
            safe_send(client_fd, header, (size_t)hdr_len);
            safe_send(client_fd, prom_buf, written);
        }
        free(prom_buf);
    } else if (strncmp(req_buf, "GET /health", 11) == 0 || strncmp(req_buf, "GET / ", 6) == 0) {
        const char *resp = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain; charset=utf-8\r\n"
                           "Content-Length: 17\r\n"
                           "Connection: close\r\n\r\n"
                           "BlockForge Engine\n";
        safe_send(client_fd, resp, strlen(resp));
    } else {
        const char *resp = "HTTP/1.1 404 Not Found\r\n"
                           "Content-Type: text/plain; charset=utf-8\r\n"
                           "Content-Length: 10\r\n"
                           "Connection: close\r\n\r\n"
                           "Not Found\n";
        safe_send(client_fd, resp, strlen(resp));
    }
}

static void *metrics_server_thread(void *arg)
{
    bf_metrics_server_t *server = (bf_metrics_server_t *)arg;

    struct pollfd pfds[2];
    pfds[0].fd = server->listen_fd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;

    pfds[1].fd = server->shutdown_pipe[0];
    pfds[1].events = POLLIN;
    pfds[1].revents = 0;

    while (true) {
        int ret = poll(pfds, 2, -1);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        /* Check for shutdown notification */
        if ((pfds[1].revents & POLLIN) != 0) {
            break;
        }

        /* Accept incoming client connection */
        if ((pfds[0].revents & POLLIN) != 0) {
            struct sockaddr_in client_addr;
            socklen_t client_len = (socklen_t)sizeof(client_addr);
            int client_fd = accept(server->listen_fd, (struct sockaddr *)&client_addr, &client_len);
            if (client_fd >= 0) {
                handle_client_request(client_fd, server->registry);
                (void)close(client_fd);
            }
        }
    }

    return NULL;
}

bf_status_t bf_metrics_server_start(const bf_metrics_server_config_t *config,
                                    bf_metrics_server_t **out_server)
{
    if (out_server == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint16_t port = 0U;
    const char *bind_addr = "127.0.0.1";
    bf_metrics_registry_t *registry = NULL;

    if (config != NULL) {
        port = config->port;
        if (config->bind_addr != NULL) {
            bind_addr = config->bind_addr;
        }
        registry = config->registry;
    }
    if (registry == NULL) {
        registry = bf_metrics_get_global();
    }

    bf_metrics_server_t *server = (bf_metrics_server_t *)calloc(1U, sizeof(bf_metrics_server_t));
    if (server == NULL) {
        return BF_ERR_NO_MEM;
    }

    server->registry = registry;
    server->shutdown_pipe[0] = -1;
    server->shutdown_pipe[1] = -1;

    if (pipe(server->shutdown_pipe) != 0) {
        free(server);
        return BF_ERR_IO;
    }

    server->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listen_fd < 0) {
        (void)close(server->shutdown_pipe[0]);
        (void)close(server->shutdown_pipe[1]);
        free(server);
        return BF_ERR_IO;
    }

    int opt = 1;
    (void)setsockopt(server->listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, (socklen_t)sizeof(opt));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    if (inet_pton(AF_INET, bind_addr, &sin.sin_addr) <= 0) {
        (void)close(server->listen_fd);
        (void)close(server->shutdown_pipe[0]);
        (void)close(server->shutdown_pipe[1]);
        free(server);
        return BF_ERR_INVALID_ARG;
    }

    if (bind(server->listen_fd, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) != 0) {
        (void)close(server->listen_fd);
        (void)close(server->shutdown_pipe[0]);
        (void)close(server->shutdown_pipe[1]);
        free(server);
        return BF_ERR_IO;
    }

    /* Retrieve actual listening port (especially if port 0 was passed) */
    socklen_t sin_len = (socklen_t)sizeof(sin);
    if (getsockname(server->listen_fd, (struct sockaddr *)&sin, &sin_len) == 0) {
        server->port = ntohs(sin.sin_port);
    } else {
        server->port = port;
    }

    if (listen(server->listen_fd, 16) != 0) {
        (void)close(server->listen_fd);
        (void)close(server->shutdown_pipe[0]);
        (void)close(server->shutdown_pipe[1]);
        free(server);
        return BF_ERR_IO;
    }

    if (pthread_create(&server->worker_thread, NULL, metrics_server_thread, server) != 0) {
        (void)close(server->listen_fd);
        (void)close(server->shutdown_pipe[0]);
        (void)close(server->shutdown_pipe[1]);
        free(server);
        return BF_ERR_IO;
    }

    *out_server = server;
    return BF_STATUS_OK;
}

uint16_t bf_metrics_server_get_port(const bf_metrics_server_t *server)
{
    return server ? server->port : 0U;
}

void bf_metrics_server_stop(bf_metrics_server_t *server)
{
    if (server == NULL) {
        return;
    }

    /* Signal worker thread to terminate */
    char c = 1;
    ssize_t wr = write(server->shutdown_pipe[1], &c, 1U);
    (void)wr; /* a full pipe already holds a pending wake-up */

    (void)pthread_join(server->worker_thread, NULL);

    (void)close(server->listen_fd);
    (void)close(server->shutdown_pipe[0]);
    (void)close(server->shutdown_pipe[1]);

    free(server);
}
