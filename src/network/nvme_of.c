/**
 * @file nvme_of.c
 * @brief NVMe-over-Fabrics (NVMe-oF / TCP) Network Storage Engine (NVMe 2.0 TP 8000).
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"
#include "blockforge/nvme_emulation.h"
#include "blockforge/nvme_of.h"

#define BF_NVME_OF_MAX_MOCK_CLIENTS 32
#define BF_NVME_OF_MAX_TCP_CLIENTS  32

/* ========================================================================== */
/* Stream Reader Abstraction for Mock Channels                                */
/* ========================================================================== */

typedef struct bf_mock_stream_reader {
    bf_nvme_of_pkt_queue_t *q;
    bf_nvme_of_packet_t    *curr_pkt;
    uint32_t                curr_offset;
} bf_mock_stream_reader_t;

static void mock_reader_init(bf_mock_stream_reader_t *reader, bf_nvme_of_pkt_queue_t *q)
{
    reader->q = q;
    reader->curr_pkt = NULL;
    reader->curr_offset = 0;
}

static void mock_reader_cleanup(bf_mock_stream_reader_t *reader)
{
    if (reader->curr_pkt != NULL) {
        free(reader->curr_pkt->data);
        free(reader->curr_pkt);
        reader->curr_pkt = NULL;
    }
    reader->curr_offset = 0;
}

/* ========================================================================== */
/* In-Memory Mock Packet Queue Implementation                                 */
/* ========================================================================== */

static void mock_queue_init(bf_nvme_of_pkt_queue_t *q)
{
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->cond, NULL);
    q->head = NULL;
    q->tail = NULL;
    q->count = 0;
    q->closed = false;
}

static void mock_queue_close(bf_nvme_of_pkt_queue_t *q)
{
    pthread_mutex_lock(&q->mutex);
    q->closed = true;
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->mutex);
}

static void mock_queue_drain_free(bf_nvme_of_pkt_queue_t *q)
{
    pthread_mutex_lock(&q->mutex);
    bf_nvme_of_packet_t *curr = q->head;
    while (curr != NULL) {
        bf_nvme_of_packet_t *next = curr->next;
        free(curr->data);
        free(curr);
        curr = next;
    }
    q->head = NULL;
    q->tail = NULL;
    q->count = 0;
    pthread_mutex_unlock(&q->mutex);

    pthread_mutex_destroy(&q->mutex);
    pthread_cond_destroy(&q->cond);
}

static bf_status_t mock_queue_push(bf_nvme_of_pkt_queue_t *q, const void *data, uint32_t len)
{
    bf_nvme_of_packet_t *pkt = (bf_nvme_of_packet_t *)malloc(sizeof(bf_nvme_of_packet_t));
    if (pkt == NULL) {
        return BF_ERR_NO_MEM;
    }

    pkt->len = len;
    pkt->next = NULL;
    if (len > 0) {
        pkt->data = (uint8_t *)malloc(len);
        if (pkt->data == NULL) {
            free(pkt);
            return BF_ERR_NO_MEM;
        }
        memcpy(pkt->data, data, len);
    } else {
        pkt->data = NULL;
    }

    pthread_mutex_lock(&q->mutex);
    if (q->closed) {
        pthread_mutex_unlock(&q->mutex);
        free(pkt->data);
        free(pkt);
        return BF_ERR_DEVICE_CLOSED;
    }

    if (q->tail != NULL) {
        q->tail->next = pkt;
        q->tail = pkt;
    } else {
        q->head = pkt;
        q->tail = pkt;
    }
    q->count++;
    pthread_cond_signal(&q->cond);
    pthread_mutex_unlock(&q->mutex);

    return BF_STATUS_OK;
}

static bf_status_t mock_stream_read(bf_mock_stream_reader_t *reader, void *out_buf, size_t total_len)
{
    uint8_t *dst = (uint8_t *)out_buf;
    size_t remaining = total_len;

    while (remaining > 0) {
        if (reader->curr_pkt == NULL) {
            pthread_mutex_lock(&reader->q->mutex);
            while (reader->q->head == NULL && !reader->q->closed) {
                pthread_cond_wait(&reader->q->cond, &reader->q->mutex);
            }

            if (reader->q->head == NULL && reader->q->closed) {
                pthread_mutex_unlock(&reader->q->mutex);
                return BF_ERR_DEVICE_CLOSED;
            }

            reader->curr_pkt = reader->q->head;
            reader->q->head = reader->curr_pkt->next;
            if (reader->q->head == NULL) {
                reader->q->tail = NULL;
            }
            reader->q->count--;
            reader->curr_offset = 0;
            pthread_mutex_unlock(&reader->q->mutex);
        }

        uint32_t avail = reader->curr_pkt->len - reader->curr_offset;
        size_t to_copy = (remaining < (size_t)avail) ? remaining : (size_t)avail;

        if (to_copy > 0 && reader->curr_pkt->data != NULL) {
            memcpy(dst, reader->curr_pkt->data + reader->curr_offset, to_copy);
            dst += to_copy;
            reader->curr_offset += (uint32_t)to_copy;
            remaining -= to_copy;
        }

        if (reader->curr_offset >= reader->curr_pkt->len) {
            free(reader->curr_pkt->data);
            free(reader->curr_pkt);
            reader->curr_pkt = NULL;
            reader->curr_offset = 0;
        }
    }

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_mock_channel_create(bf_nvme_of_mock_channel_t **out_chan)
{
    if (out_chan == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_nvme_of_mock_channel_t *chan = (bf_nvme_of_mock_channel_t *)malloc(sizeof(bf_nvme_of_mock_channel_t));
    if (chan == NULL) {
        return BF_ERR_NO_MEM;
    }

    mock_queue_init(&chan->h2t_queue);
    mock_queue_init(&chan->t2h_queue);

    *out_chan = chan;
    return BF_STATUS_OK;
}

void bf_nvme_of_mock_channel_destroy(bf_nvme_of_mock_channel_t *chan)
{
    if (chan == NULL) {
        return;
    }

    mock_queue_close(&chan->h2t_queue);
    mock_queue_close(&chan->t2h_queue);

    mock_queue_drain_free(&chan->h2t_queue);
    mock_queue_drain_free(&chan->t2h_queue);

    free(chan);
}

/* ========================================================================== */
/* Socket Stream Helpers                                                      */
/* ========================================================================== */

static bf_status_t sock_send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t remaining = len;

    while (remaining > 0) {
        ssize_t n = send(fd, ptr, remaining, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                continue;
            }
            return BF_ERR_IO;
        }
        ptr += n;
        remaining -= (size_t)n;
    }

    return BF_STATUS_OK;
}

static bf_status_t sock_recv_all(int fd, void *buf, size_t len)
{
    uint8_t *ptr = (uint8_t *)buf;
    size_t remaining = len;

    while (remaining > 0) {
        ssize_t n = recv(fd, ptr, remaining, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                continue;
            }
            return BF_ERR_DEVICE_CLOSED;
        }
        ptr += n;
        remaining -= (size_t)n;
    }

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* Transport Abstraction Layer                                                */
/* ========================================================================== */

typedef struct bf_transport_conn {
    int                      sock_fd;
    bf_mock_stream_reader_t *mock_rx;
    bf_nvme_of_pkt_queue_t  *mock_tx;
} bf_transport_conn_t;

static bf_status_t transport_send(const bf_transport_conn_t *conn, const void *buf, size_t len)
{
    if (conn->mock_tx != NULL) {
        return mock_queue_push(conn->mock_tx, buf, (uint32_t)len);
    }
    if (conn->sock_fd >= 0) {
        return sock_send_all(conn->sock_fd, buf, len);
    }
    return BF_ERR_DEVICE_CLOSED;
}

static bf_status_t transport_recv(const bf_transport_conn_t *conn, void *buf, size_t len)
{
    if (conn->mock_rx != NULL) {
        return mock_stream_read(conn->mock_rx, buf, len);
    }
    if (conn->sock_fd >= 0) {
        return sock_recv_all(conn->sock_fd, buf, len);
    }
    return BF_ERR_DEVICE_CLOSED;
}

/* ========================================================================== */
/* Target Session Handler (Worker Function)                                   */
/* ========================================================================== */

typedef struct bf_target_session {
    bf_transport_conn_t       conn;
    bf_nvme_emu_ctrl_t       *ctrl;
    pthread_t                 thread;
    atomic_bool               active;
    struct bf_nvme_of_target *target;
} bf_target_session_t;

static void *target_session_worker(void *arg)
{
    bf_target_session_t *sess = (bf_target_session_t *)arg;
    bf_transport_conn_t *conn = &sess->conn;
    bf_nvme_emu_ctrl_t *ctrl = sess->ctrl;

    while (atomic_load(&sess->active)) {
        bf_nvme_of_pdu_hdr_t hdr;
        bf_status_t st = transport_recv(conn, &hdr, sizeof(hdr));
        if (st != BF_STATUS_OK) {
            break;
        }

        if (hdr.plen < sizeof(bf_nvme_of_pdu_hdr_t)) {
            break;
        }

        if (hdr.pdu_type == BF_NVME_OF_PDU_TYPE_IC_REQ) {
            /* Handshake: Receive remaining bytes of 128-byte ICReq */
            bf_nvme_of_ic_req_pdu_t req;
            req.hdr = hdr;
            size_t rem = sizeof(bf_nvme_of_ic_req_pdu_t) - sizeof(bf_nvme_of_pdu_hdr_t);
            st = transport_recv(conn, ((uint8_t *)&req) + sizeof(bf_nvme_of_pdu_hdr_t), rem);
            if (st != BF_STATUS_OK) {
                break;
            }

            /* Respond with ICResp */
            bf_nvme_of_ic_resp_pdu_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_IC_RESP;
            resp.hdr.flags = 0;
            resp.hdr.hlen = sizeof(bf_nvme_of_ic_resp_pdu_t);
            resp.hdr.pdo = 0;
            resp.hdr.plen = sizeof(bf_nvme_of_ic_resp_pdu_t);
            resp.pfv = BF_NVME_OF_PFV_CURRENT;
            resp.cpda = 0;
            resp.digest = 0;
            resp.maxh2cdata = BF_NVME_OF_MAX_IN_CAPSULE_DATA;

            st = transport_send(conn, &resp, sizeof(resp));
            if (st != BF_STATUS_OK) {
                break;
            }
        } else if (hdr.pdu_type == BF_NVME_OF_PDU_TYPE_CAPSULE_CMD) {
            /* Read 64-byte SQE */
            bf_nvme_sqe_t sqe;
            st = transport_recv(conn, &sqe, sizeof(sqe));
            if (st != BF_STATUS_OK) {
                break;
            }

            /* In-capsule payload check */
            uint32_t payload_len = (hdr.plen > sizeof(bf_nvme_of_capsule_cmd_pdu_t))
                                     ? (hdr.plen - (uint32_t)sizeof(bf_nvme_of_capsule_cmd_pdu_t))
                                     : 0;
            uint8_t *payload_buf = NULL;
            if (payload_len > 0) {
                payload_buf = (uint8_t *)malloc(payload_len);
                if (payload_buf == NULL) {
                    break;
                }
                st = transport_recv(conn, payload_buf, payload_len);
                if (st != BF_STATUS_OK) {
                    free(payload_buf);
                    break;
                }
            }

            /* Execute against NVMe emulation controller */
            if (sqe.opcode == BF_NVME_NVM_CMD_WRITE) {
                uint32_t num_blocks = (uint32_t)sqe.length + 1U;
                bf_status_t io_st = BF_STATUS_OK;
                if (ctrl != NULL && payload_buf != NULL) {
                    io_st = bf_nvme_emu_write(ctrl, sqe.nsid, sqe.slba, num_blocks, payload_buf);
                } else if (ctrl == NULL) {
                    io_st = BF_ERR_DEVICE_CLOSED;
                } else {
                    io_st = BF_ERR_INVALID_ARG;
                }

                bf_nvme_of_capsule_resp_pdu_t resp;
                memset(&resp, 0, sizeof(resp));
                resp.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_CAPSULE_RESP;
                resp.hdr.flags = 0;
                resp.hdr.hlen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.hdr.pdo = 0;
                resp.hdr.plen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.cqe.command_id = sqe.command_id;
                resp.cqe.sq_id = 1;
                resp.cqe.status = (uint16_t)((io_st == BF_STATUS_OK) ? 0x0000U : 0x0002U);

                st = transport_send(conn, &resp, sizeof(resp));
                free(payload_buf);
                if (st != BF_STATUS_OK) {
                    break;
                }
            } else if (sqe.opcode == BF_NVME_NVM_CMD_READ) {
                uint32_t num_blocks = (uint32_t)sqe.length + 1U;
                size_t read_bytes = (size_t)num_blocks * 4096ULL;
                uint8_t *read_buf = (uint8_t *)malloc(read_bytes);
                if (read_buf == NULL) {
                    if (payload_buf != NULL) {
                        free(payload_buf);
                    }
                    break;
                }

                bf_status_t io_st = BF_STATUS_OK;
                if (ctrl != NULL) {
                    io_st = bf_nvme_emu_read(ctrl, sqe.nsid, sqe.slba, num_blocks, read_buf);
                } else {
                    io_st = BF_ERR_DEVICE_CLOSED;
                }

                if (io_st == BF_STATUS_OK) {
                    /* Send C2HData PDU Header */
                    bf_nvme_of_c2h_data_pdu_t c2h;
                    memset(&c2h, 0, sizeof(c2h));
                    c2h.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_C2H_DATA;
                    c2h.hdr.flags = (uint8_t)(BF_NVME_OF_HDR_FLAG_LAST | BF_NVME_OF_HDR_FLAG_SUCCESS);
                    c2h.hdr.hlen = sizeof(bf_nvme_of_c2h_data_pdu_t);
                    c2h.hdr.pdo = sizeof(bf_nvme_of_c2h_data_pdu_t);
                    c2h.hdr.plen = (uint32_t)(sizeof(bf_nvme_of_c2h_data_pdu_t) + read_bytes);
                    c2h.command_id = sqe.command_id;
                    c2h.sq_id = 1;
                    c2h.data_offset = 0;
                    c2h.data_length = (uint32_t)read_bytes;

                    st = transport_send(conn, &c2h, sizeof(c2h));
                    if (st == BF_STATUS_OK) {
                        st = transport_send(conn, read_buf, read_bytes);
                    }
                }

                /* Follow up with CapsuleResp CQE */
                bf_nvme_of_capsule_resp_pdu_t resp;
                memset(&resp, 0, sizeof(resp));
                resp.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_CAPSULE_RESP;
                resp.hdr.flags = 0;
                resp.hdr.hlen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.hdr.pdo = 0;
                resp.hdr.plen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.cqe.command_id = sqe.command_id;
                resp.cqe.sq_id = 1;
                resp.cqe.status = (uint16_t)((io_st == BF_STATUS_OK) ? 0x0000U : 0x0002U);

                if (st == BF_STATUS_OK) {
                    st = transport_send(conn, &resp, sizeof(resp));
                }

                free(read_buf);
                if (payload_buf != NULL) {
                    free(payload_buf);
                }
                if (st != BF_STATUS_OK) {
                    break;
                }
            } else {
                /* Generic admin or unsupported command completion */
                bf_nvme_of_capsule_resp_pdu_t resp;
                memset(&resp, 0, sizeof(resp));
                resp.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_CAPSULE_RESP;
                resp.hdr.flags = 0;
                resp.hdr.hlen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.hdr.pdo = 0;
                resp.hdr.plen = sizeof(bf_nvme_of_capsule_resp_pdu_t);
                resp.cqe.command_id = sqe.command_id;
                resp.cqe.sq_id = 1;
                resp.cqe.status = 0x0000U;

                st = transport_send(conn, &resp, sizeof(resp));
                if (payload_buf != NULL) {
                    free(payload_buf);
                }
                if (st != BF_STATUS_OK) {
                    break;
                }
            }
        } else if (hdr.pdu_type == BF_NVME_OF_PDU_TYPE_TERM_REQ) {
            break;
        } else {
            /* Discard unhandled PDU payload if any */
            uint32_t discard_len = (hdr.plen > sizeof(bf_nvme_of_pdu_hdr_t))
                                     ? (hdr.plen - (uint32_t)sizeof(bf_nvme_of_pdu_hdr_t))
                                     : 0;
            if (discard_len > 0) {
                uint8_t discard_buf[128];
                while (discard_len > 0) {
                    size_t chunk = (discard_len < sizeof(discard_buf)) ? discard_len : sizeof(discard_buf);
                    st = transport_recv(conn, discard_buf, chunk);
                    if (st != BF_STATUS_OK) {
                        break;
                    }
                    discard_len -= (uint32_t)chunk;
                }
            }
        }
    }

    atomic_store(&sess->active, false);
    return NULL;
}

/* ========================================================================== */
/* Target Implementation                                                      */
/* ========================================================================== */

struct bf_nvme_of_target {
    pthread_mutex_t     lock;
    atomic_bool         running;
    char                listen_addr[64];
    uint16_t            port;
    atomic_int          listen_fd;
    bf_nvme_emu_ctrl_t *ctrl;
    bool                owns_ctrl;

    /* Mock Sessions */
    bf_target_session_t mock_sessions[BF_NVME_OF_MAX_MOCK_CLIENTS];
    bf_mock_stream_reader_t mock_readers[BF_NVME_OF_MAX_MOCK_CLIENTS];
    size_t              mock_count;

    /* TCP Listener */
    pthread_t           listener_thread;
    atomic_bool         listener_active;
    bf_target_session_t tcp_sessions[BF_NVME_OF_MAX_TCP_CLIENTS];
    size_t              tcp_count;
};

static void *target_listener_worker(void *arg)
{
    bf_nvme_of_target_t *target = (bf_nvme_of_target_t *)arg;

    while (atomic_load(&target->running)) {
        int fd = atomic_load(&target->listen_fd);
        if (fd < 0) {
            break;
        }

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int poll_ret = poll(&pfd, 1, 50);
        if (poll_ret <= 0 || !atomic_load(&target->running)) {
            continue;
        }

        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = accept(fd, (struct sockaddr *)&client_addr, &addr_len);
        if (client_fd < 0) {
            continue;
        }

        int flag = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, (char *)&flag, sizeof(int));

        pthread_mutex_lock(&target->lock);
        if (!atomic_load(&target->running) || target->tcp_count >= BF_NVME_OF_MAX_TCP_CLIENTS) {
            pthread_mutex_unlock(&target->lock);
            close(client_fd);
            continue;
        }

        bf_target_session_t *sess = &target->tcp_sessions[target->tcp_count++];
        sess->conn.sock_fd = client_fd;
        sess->conn.mock_rx = NULL;
        sess->conn.mock_tx = NULL;
        sess->ctrl = target->ctrl;
        atomic_store(&sess->active, true);
        sess->target = target;

        pthread_create(&sess->thread, NULL, target_session_worker, sess);
        pthread_mutex_unlock(&target->lock);
    }

    return NULL;
}

bf_status_t bf_nvme_of_target_create(bf_nvme_of_target_t **out_target,
                                     const char *listen_addr,
                                     uint16_t port)
{
    if (out_target == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_nvme_of_target_t *target = (bf_nvme_of_target_t *)calloc(1, sizeof(bf_nvme_of_target_t));
    if (target == NULL) {
        return BF_ERR_NO_MEM;
    }

    pthread_mutex_init(&target->lock, NULL);
    atomic_init(&target->running, false);
    atomic_init(&target->listen_fd, -1);
    atomic_init(&target->listener_active, false);
    target->port = (port != 0) ? port : (uint16_t)BF_NVME_OF_DEFAULT_PORT;
    if (listen_addr != NULL) {
        strncpy(target->listen_addr, listen_addr, sizeof(target->listen_addr) - 1);
    } else {
        strncpy(target->listen_addr, "127.0.0.1", sizeof(target->listen_addr) - 1);
    }

    /* Allocate default NVMe emulation controller */
    bf_status_t st = bf_nvme_emu_ctrl_create(&target->ctrl);
    if (st == BF_STATUS_OK) {
        target->owns_ctrl = true;
    }

    *out_target = target;
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_target_bind_ctrl(bf_nvme_of_target_t *target,
                                        bf_nvme_emu_ctrl_t *ctrl)
{
    if (target == NULL || ctrl == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&target->lock);
    if (target->owns_ctrl && target->ctrl != NULL) {
        bf_nvme_emu_ctrl_destroy(target->ctrl);
        target->owns_ctrl = false;
    }
    target->ctrl = ctrl;
    pthread_mutex_unlock(&target->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_target_attach_mock(bf_nvme_of_target_t *target,
                                          bf_nvme_of_mock_channel_t *mock_chan)
{
    if (target == NULL || mock_chan == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&target->lock);
    if (target->mock_count >= BF_NVME_OF_MAX_MOCK_CLIENTS) {
        pthread_mutex_unlock(&target->lock);
        return BF_ERR_BUSY;
    }

    size_t idx = target->mock_count++;
    mock_reader_init(&target->mock_readers[idx], &mock_chan->h2t_queue);

    bf_target_session_t *sess = &target->mock_sessions[idx];
    sess->conn.sock_fd = -1;
    sess->conn.mock_rx = &target->mock_readers[idx];
    sess->conn.mock_tx = &mock_chan->t2h_queue;
    sess->ctrl = target->ctrl;
    atomic_init(&sess->active, true);
    sess->target = target;

    if (atomic_load(&target->running)) {
        pthread_create(&sess->thread, NULL, target_session_worker, sess);
    }

    pthread_mutex_unlock(&target->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_target_start(bf_nvme_of_target_t *target)
{
    if (target == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&target->lock);
    if (atomic_load(&target->running)) {
        pthread_mutex_unlock(&target->lock);
        return BF_STATUS_OK;
    }

    atomic_store(&target->running, true);

    /* Start any already attached mock sessions */
    for (size_t i = 0; i < target->mock_count; i++) {
        if (atomic_load(&target->mock_sessions[i].active)) {
            pthread_create(&target->mock_sessions[i].thread, NULL, target_session_worker, &target->mock_sessions[i]);
        }
    }

    /* Attempt TCP socket binding if port is configured */
    if (target->port > 0) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            int reuse = 1;
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char *)&reuse, sizeof(reuse));

            struct sockaddr_in saddr;
            memset(&saddr, 0, sizeof(saddr));
            saddr.sin_family = AF_INET;
            saddr.sin_port = htons(target->port);
            inet_pton(AF_INET, target->listen_addr, &saddr.sin_addr);

            if (bind(fd, (struct sockaddr *)&saddr, sizeof(saddr)) == 0 && listen(fd, 32) == 0) {
                atomic_store(&target->listen_fd, fd);
                atomic_store(&target->listener_active, true);
                pthread_create(&target->listener_thread, NULL, target_listener_worker, target);
            } else {
                close(fd);
            }
        }
    }

    pthread_mutex_unlock(&target->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_target_stop(bf_nvme_of_target_t *target)
{
    if (target == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&target->lock);
    if (!atomic_load(&target->running)) {
        pthread_mutex_unlock(&target->lock);
        return BF_STATUS_OK;
    }
    atomic_store(&target->running, false);

    /* Stop TCP listener */
    int lfd = atomic_exchange(&target->listen_fd, -1);
    if (lfd >= 0) {
        close(lfd);
    }

    /* Stop mock sessions */
    for (size_t i = 0; i < target->mock_count; i++) {
        atomic_store(&target->mock_sessions[i].active, false);
        if (target->mock_sessions[i].conn.mock_rx != NULL && target->mock_sessions[i].conn.mock_rx->q != NULL) {
            mock_queue_close(target->mock_sessions[i].conn.mock_rx->q);
        }
    }

    /* Stop TCP sessions */
    for (size_t i = 0; i < target->tcp_count; i++) {
        atomic_store(&target->tcp_sessions[i].active, false);
        if (target->tcp_sessions[i].conn.sock_fd >= 0) {
            close(target->tcp_sessions[i].conn.sock_fd);
            target->tcp_sessions[i].conn.sock_fd = -1;
        }
    }
    pthread_mutex_unlock(&target->lock);

    /* Join threads without holding lock */
    if (atomic_load(&target->listener_active)) {
        pthread_join(target->listener_thread, NULL);
        atomic_store(&target->listener_active, false);
    }

    for (size_t i = 0; i < target->mock_count; i++) {
        pthread_join(target->mock_sessions[i].thread, NULL);
        mock_reader_cleanup(&target->mock_readers[i]);
    }

    for (size_t i = 0; i < target->tcp_count; i++) {
        pthread_join(target->tcp_sessions[i].thread, NULL);
    }

    return BF_STATUS_OK;
}

void bf_nvme_of_target_destroy(bf_nvme_of_target_t *target)
{
    if (target == NULL) {
        return;
    }

    BF_IGNORE_STATUS(bf_nvme_of_target_stop(target)); /* idempotent; nothing to report */

    if (target->owns_ctrl && target->ctrl != NULL) {
        bf_nvme_emu_ctrl_destroy(target->ctrl);
        target->ctrl = NULL;
    }

    pthread_mutex_destroy(&target->lock);
    free(target);
}

/* ========================================================================== */
/* Initiator Implementation                                                   */
/* ========================================================================== */

struct bf_nvme_of_initiator {
    pthread_mutex_t            lock;
    int                        sock_fd;
    bf_nvme_of_mock_channel_t *mock_chan;
    bf_mock_stream_reader_t    mock_reader;
    bool                       connected;
    uint16_t                   cmd_counter;
    bf_nvme_of_stats_t         stats;
};

static uint64_t get_time_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static bf_status_t initiator_perform_handshake(bf_nvme_of_initiator_t *init)
{
    bf_transport_conn_t conn;
    conn.sock_fd = init->sock_fd;
    conn.mock_rx = (init->mock_chan != NULL) ? &init->mock_reader : NULL;
    conn.mock_tx = (init->mock_chan != NULL) ? &init->mock_chan->h2t_queue : NULL;

    /* Formulate ICReq */
    bf_nvme_of_ic_req_pdu_t icreq;
    memset(&icreq, 0, sizeof(icreq));
    icreq.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_IC_REQ;
    icreq.hdr.flags = 0;
    icreq.hdr.hlen = sizeof(bf_nvme_of_ic_req_pdu_t);
    icreq.hdr.pdo = 0;
    icreq.hdr.plen = sizeof(bf_nvme_of_ic_req_pdu_t);
    icreq.pfv = BF_NVME_OF_PFV_CURRENT;
    icreq.hpda = 0;
    icreq.digest = 0;
    icreq.maxh2cdata = BF_NVME_OF_MAX_IN_CAPSULE_DATA;

    bf_status_t st = transport_send(&conn, &icreq, sizeof(icreq));
    if (st != BF_STATUS_OK) {
        return st;
    }

    /* Wait for ICResp */
    bf_nvme_of_ic_resp_pdu_t icresp;
    st = transport_recv(&conn, &icresp, sizeof(icresp));
    if (st != BF_STATUS_OK) {
        return st;
    }

    if (icresp.hdr.pdu_type != BF_NVME_OF_PDU_TYPE_IC_RESP || icresp.pfv != BF_NVME_OF_PFV_CURRENT) {
        return BF_ERR_CORRUPT;
    }

    init->connected = true;
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_connect_tcp(bf_nvme_of_initiator_t **out_init,
                                             const char *host,
                                             uint16_t port)
{
    if (out_init == NULL || host == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return BF_ERR_IO;
    }

    int flag = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *)&flag, sizeof(int));

    struct sockaddr_in saddr;
    memset(&saddr, 0, sizeof(saddr));
    saddr.sin_family = AF_INET;
    saddr.sin_port = htons((port != 0) ? port : (uint16_t)BF_NVME_OF_DEFAULT_PORT);
    if (inet_pton(AF_INET, host, &saddr.sin_addr) <= 0) {
        close(fd);
        return BF_ERR_INVALID_ARG;
    }

    if (connect(fd, (struct sockaddr *)&saddr, sizeof(saddr)) != 0) {
        close(fd);
        return BF_ERR_IO;
    }

    bf_nvme_of_initiator_t *init = (bf_nvme_of_initiator_t *)calloc(1, sizeof(bf_nvme_of_initiator_t));
    if (init == NULL) {
        close(fd);
        return BF_ERR_NO_MEM;
    }

    pthread_mutex_init(&init->lock, NULL);
    init->sock_fd = fd;
    init->mock_chan = NULL;

    bf_status_t st = initiator_perform_handshake(init);
    if (st != BF_STATUS_OK) {
        close(fd);
        pthread_mutex_destroy(&init->lock);
        free(init);
        return st;
    }

    *out_init = init;
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_connect_mock(bf_nvme_of_initiator_t **out_init,
                                              bf_nvme_of_mock_channel_t *mock_chan)
{
    if (out_init == NULL || mock_chan == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_nvme_of_initiator_t *init = (bf_nvme_of_initiator_t *)calloc(1, sizeof(bf_nvme_of_initiator_t));
    if (init == NULL) {
        return BF_ERR_NO_MEM;
    }

    pthread_mutex_init(&init->lock, NULL);
    init->sock_fd = -1;
    init->mock_chan = mock_chan;
    mock_reader_init(&init->mock_reader, &mock_chan->t2h_queue);

    bf_status_t st = initiator_perform_handshake(init);
    if (st != BF_STATUS_OK) {
        mock_reader_cleanup(&init->mock_reader);
        pthread_mutex_destroy(&init->lock);
        free(init);
        return st;
    }

    *out_init = init;
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_submit_cmd(bf_nvme_of_initiator_t *init,
                                            const bf_nvme_sqe_t *sqe,
                                            const void *in_capsule_data,
                                            size_t in_capsule_len,
                                            bf_nvme_cqe_t *out_cqe,
                                            void *out_data,
                                            size_t *out_data_len)
{
    if (init == NULL || sqe == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&init->lock);
    if (!init->connected) {
        pthread_mutex_unlock(&init->lock);
        return BF_ERR_DEVICE_CLOSED;
    }

    uint64_t t_start = get_time_ns();

    bf_transport_conn_t conn;
    conn.sock_fd = init->sock_fd;
    conn.mock_rx = (init->mock_chan != NULL) ? &init->mock_reader : NULL;
    conn.mock_tx = (init->mock_chan != NULL) ? &init->mock_chan->h2t_queue : NULL;

    /* Build CapsuleCmd PDU */
    bf_nvme_of_capsule_cmd_pdu_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.pdu_type = BF_NVME_OF_PDU_TYPE_CAPSULE_CMD;
    cmd.hdr.flags = 0;
    cmd.hdr.hlen = sizeof(bf_nvme_of_capsule_cmd_pdu_t);
    cmd.hdr.pdo = sizeof(bf_nvme_of_capsule_cmd_pdu_t);
    cmd.hdr.plen = (uint32_t)(sizeof(bf_nvme_of_capsule_cmd_pdu_t) + in_capsule_len);
    cmd.sqe = *sqe;

    bf_status_t st = transport_send(&conn, &cmd, sizeof(cmd));
    if (st != BF_STATUS_OK) {
        pthread_mutex_unlock(&init->lock);
        return st;
    }

    if (in_capsule_data != NULL && in_capsule_len > 0) {
        st = transport_send(&conn, in_capsule_data, in_capsule_len);
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&init->lock);
            return st;
        }
        init->stats.bytes_written += in_capsule_len;
    }

    init->stats.cmds_sent++;

    /* Receive Target response(s): either C2HData + CapsuleResp or directly CapsuleResp */
    bool cqe_received = false;
    size_t received_read_len = 0;

    while (!cqe_received) {
        bf_nvme_of_pdu_hdr_t resp_hdr;
        st = transport_recv(&conn, &resp_hdr, sizeof(resp_hdr));
        if (st != BF_STATUS_OK) {
            pthread_mutex_unlock(&init->lock);
            return st;
        }

        if (resp_hdr.pdu_type == BF_NVME_OF_PDU_TYPE_C2H_DATA) {
            bf_nvme_of_c2h_data_pdu_t c2h;
            c2h.hdr = resp_hdr;
            size_t rem = sizeof(bf_nvme_of_c2h_data_pdu_t) - sizeof(bf_nvme_of_pdu_hdr_t);
            st = transport_recv(&conn, ((uint8_t *)&c2h) + sizeof(bf_nvme_of_pdu_hdr_t), rem);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&init->lock);
                return st;
            }

            uint32_t payload_bytes = c2h.data_length;
            if (out_data != NULL && out_data_len != NULL && *out_data_len >= payload_bytes) {
                st = transport_recv(&conn, out_data, payload_bytes);
                if (st != BF_STATUS_OK) {
                    pthread_mutex_unlock(&init->lock);
                    return st;
                }
                received_read_len = payload_bytes;
                init->stats.bytes_read += payload_bytes;
            } else {
                /* Discard if buffer not large enough */
                uint8_t discard_buf[256];
                uint32_t rem_payload = payload_bytes;
                while (rem_payload > 0) {
                    size_t c = (rem_payload < sizeof(discard_buf)) ? rem_payload : sizeof(discard_buf);
                    transport_recv(&conn, discard_buf, c);
                    rem_payload -= (uint32_t)c;
                }
            }
        } else if (resp_hdr.pdu_type == BF_NVME_OF_PDU_TYPE_CAPSULE_RESP) {
            bf_nvme_of_capsule_resp_pdu_t cresp;
            cresp.hdr = resp_hdr;
            size_t rem = sizeof(bf_nvme_of_capsule_resp_pdu_t) - sizeof(bf_nvme_of_pdu_hdr_t);
            st = transport_recv(&conn, ((uint8_t *)&cresp) + sizeof(bf_nvme_of_pdu_hdr_t), rem);
            if (st != BF_STATUS_OK) {
                pthread_mutex_unlock(&init->lock);
                return st;
            }

            *out_cqe = cresp.cqe;
            cqe_received = true;
            init->stats.cpls_reaped++;
        } else {
            /* Discard unknown PDU body */
            if (resp_hdr.plen > sizeof(bf_nvme_of_pdu_hdr_t)) {
                uint32_t rem = resp_hdr.plen - (uint32_t)sizeof(bf_nvme_of_pdu_hdr_t);
                uint8_t discard_buf[128];
                while (rem > 0) {
                    size_t c = (rem < sizeof(discard_buf)) ? rem : sizeof(discard_buf);
                    transport_recv(&conn, discard_buf, c);
                    rem -= (uint32_t)c;
                }
            }
        }
    }

    if (out_data_len != NULL) {
        *out_data_len = received_read_len;
    }

    uint64_t t_end = get_time_ns();
    if (t_end >= t_start) {
        init->stats.roundtrip_latency_ns += (t_end - t_start);
    }

    pthread_mutex_unlock(&init->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_write_blocks(bf_nvme_of_initiator_t *init,
                                              uint32_t nsid,
                                              uint64_t slba,
                                              uint32_t num_blocks,
                                              const void *buf)
{
    if (init == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    size_t payload_len = (size_t)num_blocks * 4096ULL;
    if (payload_len > BF_NVME_OF_MAX_IN_CAPSULE_DATA) {
        return BF_ERR_UNSUPPORTED;
    }

    pthread_mutex_lock(&init->lock);
    uint16_t cid = ++init->cmd_counter;
    pthread_mutex_unlock(&init->lock);

    bf_nvme_sqe_t sqe;
    memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = BF_NVME_NVM_CMD_WRITE;
    sqe.command_id = cid;
    sqe.nsid = nsid;
    sqe.slba = slba;
    sqe.length = (uint16_t)(num_blocks - 1U);

    bf_nvme_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    bf_status_t st = bf_nvme_of_initiator_submit_cmd(init, &sqe, buf, payload_len, &cqe, NULL, NULL);
    if (st != BF_STATUS_OK) {
        return st;
    }

    if (cqe.status != 0x0000U) {
        return BF_ERR_IO;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_read_blocks(bf_nvme_of_initiator_t *init,
                                             uint32_t nsid,
                                             uint64_t slba,
                                             uint32_t num_blocks,
                                             void *buf)
{
    if (init == NULL || buf == NULL || num_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    size_t expected_len = (size_t)num_blocks * 4096ULL;

    pthread_mutex_lock(&init->lock);
    uint16_t cid = ++init->cmd_counter;
    pthread_mutex_unlock(&init->lock);

    bf_nvme_sqe_t sqe;
    memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = BF_NVME_NVM_CMD_READ;
    sqe.command_id = cid;
    sqe.nsid = nsid;
    sqe.slba = slba;
    sqe.length = (uint16_t)(num_blocks - 1U);

    bf_nvme_cqe_t cqe;
    memset(&cqe, 0, sizeof(cqe));
    size_t actual_len = expected_len;
    bf_status_t st = bf_nvme_of_initiator_submit_cmd(init, &sqe, NULL, 0, &cqe, buf, &actual_len);
    if (st != BF_STATUS_OK) {
        return st;
    }

    if (cqe.status != 0x0000U || actual_len != expected_len) {
        return BF_ERR_IO;
    }

    return BF_STATUS_OK;
}

bf_status_t bf_nvme_of_initiator_get_stats(const bf_nvme_of_initiator_t *init,
                                           bf_nvme_of_stats_t *out_stats)
{
    if (init == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    /* Const cast for mutex lock */
    bf_nvme_of_initiator_t *non_const = (bf_nvme_of_initiator_t *)init;
    pthread_mutex_lock(&non_const->lock);
    *out_stats = init->stats;
    pthread_mutex_unlock(&non_const->lock);

    return BF_STATUS_OK;
}

void bf_nvme_of_initiator_disconnect(bf_nvme_of_initiator_t *init)
{
    if (init == NULL) {
        return;
    }

    pthread_mutex_lock(&init->lock);
    if (init->connected) {
        /* Send graceful terminate request PDU */
        bf_transport_conn_t conn;
        conn.sock_fd = init->sock_fd;
        conn.mock_rx = (init->mock_chan != NULL) ? &init->mock_reader : NULL;
        conn.mock_tx = (init->mock_chan != NULL) ? &init->mock_chan->h2t_queue : NULL;

        bf_nvme_of_pdu_hdr_t term_hdr;
        memset(&term_hdr, 0, sizeof(term_hdr));
        term_hdr.pdu_type = BF_NVME_OF_PDU_TYPE_TERM_REQ;
        term_hdr.hlen = sizeof(bf_nvme_of_pdu_hdr_t);
        term_hdr.plen = sizeof(bf_nvme_of_pdu_hdr_t);
        transport_send(&conn, &term_hdr, sizeof(term_hdr));

        init->connected = false;
    }

    if (init->sock_fd >= 0) {
        close(init->sock_fd);
        init->sock_fd = -1;
    }

    if (init->mock_chan != NULL) {
        mock_reader_cleanup(&init->mock_reader);
    }
    pthread_mutex_unlock(&init->lock);

    pthread_mutex_destroy(&init->lock);
    free(init);
}
