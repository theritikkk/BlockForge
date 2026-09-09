/**
 * @file nvme_of.h
 * @brief NVMe-over-Fabrics (NVMe-oF / TCP) Network Storage Subsystem (NVMe 2.0 TP 8000).
 *
 * Implements wire-level PDU framing, target daemon, initiator client library,
 * and high-performance in-capsule NVMe command transport over TCP/IP fabric.
 */

#ifndef BLOCKFORGE_NVME_OF_H
#define BLOCKFORGE_NVME_OF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#include "blockforge/core.h"
#include "blockforge/linux_internals.h"
#include "blockforge/nvme_emulation.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* NVMe-oF TCP Protocol Constants (TP 8000)                                   */
/* ========================================================================== */

/** Standard IANA assigned port for NVMe-over-Fabrics TCP. */
#define BF_NVME_OF_DEFAULT_PORT        4420U

/** NVMe-oF TCP Protocol Format Version (0x0000 = NVMe-oF 2.0 / TP 8000). */
#define BF_NVME_OF_PFV_CURRENT         0x0000U

/** Maximum in-capsule payload size supported in bytes. */
#define BF_NVME_OF_MAX_IN_CAPSULE_DATA 16384U

/** NVMe-oF TCP PDU Types (TP 8000 Section 3.3). */
typedef enum bf_nvme_of_pdu_type {
    BF_NVME_OF_PDU_TYPE_IC_REQ       = 0x00, /**< Initialize Connection Request (Host -> Target) */
    BF_NVME_OF_PDU_TYPE_IC_RESP      = 0x01, /**< Initialize Connection Response (Target -> Host) */
    BF_NVME_OF_PDU_TYPE_TERM_REQ     = 0x02, /**< Connection Terminate Request */
    BF_NVME_OF_PDU_TYPE_CAPSULE_CMD  = 0x04, /**< Capsule Command (Host -> Target, 64B SQE + payload) */
    BF_NVME_OF_PDU_TYPE_CAPSULE_RESP = 0x05, /**< Capsule Response (Target -> Host, 16B CQE) */
    BF_NVME_OF_PDU_TYPE_H2C_DATA     = 0x06, /**< Host to Controller Data PDU */
    BF_NVME_OF_PDU_TYPE_C2H_DATA     = 0x07  /**< Controller to Host Data PDU */
} bf_nvme_of_pdu_type_t;

/** Common PDU Header Flags. */
#define BF_NVME_OF_HDR_FLAG_LAST       (1U << 0) /**< Last PDU of the sequence */
#define BF_NVME_OF_HDR_FLAG_SUCCESS    (1U << 1) /**< Success status flag */

/* ========================================================================== */
/* NVMe-oF TCP PDU Structures (Strictly Sized & Packed)                       */
/* ========================================================================== */

/**
 * @brief NVMe-oF TCP Common PDU Header (8 Bytes).
 * Every TCP PDU begins with this exact 8-byte preamble.
 */
typedef struct __attribute__((packed)) bf_nvme_of_pdu_hdr {
    uint8_t  pdu_type;          /**< PDU Type (bf_nvme_of_pdu_type_t) */
    uint8_t  flags;             /**< PDU-specific flags */
    uint8_t  hlen;              /**< Header length in bytes */
    uint8_t  pdo;               /**< PDU Data Offset (bytes from start of PDU to payload) */
    uint32_t plen;              /**< Total PDU length in bytes (header + optional payload) */
} bf_nvme_of_pdu_hdr_t;

_Static_assert(sizeof(bf_nvme_of_pdu_hdr_t) == 8, "bf_nvme_of_pdu_hdr_t must be exactly 8 bytes");

/**
 * @brief Initialize Connection Request PDU (ICReq, Exactly 128 Bytes).
 */
typedef struct __attribute__((packed)) bf_nvme_of_ic_req_pdu {
    bf_nvme_of_pdu_hdr_t hdr;           /**< Common PDU header (hlen=128, plen=128) */
    uint16_t             pfv;           /**< Protocol Format Version (0x0000) */
    uint8_t              hpda;          /**< Host PDU Data Alignment */
    uint8_t              digest;        /**< Header & Data Digest Configuration */
    uint32_t             maxh2cdata;    /**< Maximum Host-to-Controller Data payload size */
    uint8_t              rsvd16[112];   /**< Reserved padding out to 128 bytes */
} bf_nvme_of_ic_req_pdu_t;

_Static_assert(sizeof(bf_nvme_of_ic_req_pdu_t) == 128, "bf_nvme_of_ic_req_pdu_t must be exactly 128 bytes");

/**
 * @brief Initialize Connection Response PDU (ICResp, Exactly 128 Bytes).
 */
typedef struct __attribute__((packed)) bf_nvme_of_ic_resp_pdu {
    bf_nvme_of_pdu_hdr_t hdr;           /**< Common PDU header (hlen=128, plen=128) */
    uint16_t             pfv;           /**< Protocol Format Version (0x0000) */
    uint8_t              cpda;          /**< Controller PDU Data Alignment */
    uint8_t              digest;        /**< Header & Data Digest Configuration */
    uint32_t             maxh2cdata;    /**< Target accepted maximum Host-to-Controller payload */
    uint8_t              rsvd16[112];   /**< Reserved padding out to 128 bytes */
} bf_nvme_of_ic_resp_pdu_t;

_Static_assert(sizeof(bf_nvme_of_ic_resp_pdu_t) == 128, "bf_nvme_of_ic_resp_pdu_t must be exactly 128 bytes");

/**
 * @brief Capsule Command PDU (CapsuleCmd, Exactly 72 Bytes Header).
 * Carries a 64-byte NVMe SQE, optionally followed by an in-capsule write payload.
 */
typedef struct __attribute__((packed)) bf_nvme_of_capsule_cmd_pdu {
    bf_nvme_of_pdu_hdr_t hdr;           /**< Common PDU header (hlen=72, pdo=72) */
    bf_nvme_sqe_t        sqe;           /**< 64-byte NVMe Submission Queue Entry */
} bf_nvme_of_capsule_cmd_pdu_t;

_Static_assert(sizeof(bf_nvme_of_capsule_cmd_pdu_t) == 72, "bf_nvme_of_capsule_cmd_pdu_t must be exactly 72 bytes");

/**
 * @brief Capsule Response PDU (CapsuleResp, Exactly 24 Bytes Header).
 * Carries a 16-byte NVMe CQE reporting completion status back to the initiator.
 */
typedef struct __attribute__((packed)) bf_nvme_of_capsule_resp_pdu {
    bf_nvme_of_pdu_hdr_t hdr;           /**< Common PDU header (hlen=24, pdo=0, plen=24) */
    bf_nvme_cqe_t        cqe;           /**< 16-byte NVMe Completion Queue Entry */
} bf_nvme_of_capsule_resp_pdu_t;

_Static_assert(sizeof(bf_nvme_of_capsule_resp_pdu_t) == 24, "bf_nvme_of_capsule_resp_pdu_t must be exactly 24 bytes");

/**
 * @brief Controller to Host Data PDU (C2HData, Exactly 24 Bytes Header).
 * Precedes read data payload streamed from target back to initiator.
 */
typedef struct __attribute__((packed)) bf_nvme_of_c2h_data_pdu {
    bf_nvme_of_pdu_hdr_t hdr;           /**< Common PDU header (hlen=24, pdo=24) */
    uint16_t             command_id;    /**< Matches SQE command ID */
    uint16_t             sq_id;         /**< Submission Queue ID */
    uint32_t             data_offset;   /**< Offset within total transfer */
    uint32_t             data_length;   /**< Length of payload data immediately following */
    uint32_t             rsvd;          /**< Reserved */
} bf_nvme_of_c2h_data_pdu_t;

_Static_assert(sizeof(bf_nvme_of_c2h_data_pdu_t) == 24, "bf_nvme_of_c2h_data_pdu_t must be exactly 24 bytes");

/* ========================================================================== */
/* In-Memory Mock Transport Channel (Sandbox & Offline Deterministic Testing) */
/* ========================================================================== */

typedef struct bf_nvme_of_packet {
    uint32_t                  len;
    uint8_t                  *data;
    struct bf_nvme_of_packet *next;
} bf_nvme_of_packet_t;

typedef struct bf_nvme_of_pkt_queue {
    pthread_mutex_t      mutex;
    pthread_cond_t       cond;
    bf_nvme_of_packet_t *head;
    bf_nvme_of_packet_t *tail;
    size_t               count;
    bool                 closed;
} bf_nvme_of_pkt_queue_t;

/**
 * @brief Bidirectional in-memory mock transport channel.
 * Allows zero-socket, fully isolated, race-free, deterministic testing.
 */
typedef struct bf_nvme_of_mock_channel {
    bf_nvme_of_pkt_queue_t h2t_queue;   /**< Host -> Target packet queue */
    bf_nvme_of_pkt_queue_t t2h_queue;   /**< Target -> Host packet queue */
} bf_nvme_of_mock_channel_t;

/**
 * @brief Allocates and initializes an in-memory mock transport channel.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_mock_channel_create(bf_nvme_of_mock_channel_t **out_chan);

/**
 * @brief Closes and destroys an in-memory mock transport channel, freeing all buffered packets.
 */
void bf_nvme_of_mock_channel_destroy(bf_nvme_of_mock_channel_t *chan);

/* ========================================================================== */
/* NVMe-oF Storage Target Daemon API                                          */
/* ========================================================================== */

typedef struct bf_nvme_of_target bf_nvme_of_target_t;

/**
 * @brief Creates a new NVMe-oF TCP Target Daemon instance.
 *
 * @param out_target Pointer to receive target handle.
 * @param listen_addr IP address string to bind to (e.g. "127.0.0.1"), or NULL.
 * @param port TCP port to bind (default 4420).
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_target_create(bf_nvme_of_target_t **out_target,
                                     const char *listen_addr,
                                     uint16_t port);

/**
 * @brief Binds an NVMe virtual controller to the target daemon.
 *
 * @param target Target handle.
 * @param ctrl NVMe virtual controller (providing NSID 1 Conventional & NSID 2 ZNS).
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_target_bind_ctrl(bf_nvme_of_target_t *target,
                                        bf_nvme_emu_ctrl_t *ctrl);

/**
 * @brief Attaches an in-memory mock channel to the target for direct test streaming.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_target_attach_mock(bf_nvme_of_target_t *target,
                                          bf_nvme_of_mock_channel_t *mock_chan);

/**
 * @brief Starts the target daemon listener and worker thread.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_target_start(bf_nvme_of_target_t *target);

/**
 * @brief Stops the target daemon, terminating all active client sessions.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_target_stop(bf_nvme_of_target_t *target);

/**
 * @brief Destroys the target daemon instance and releases resources.
 */
void bf_nvme_of_target_destroy(bf_nvme_of_target_t *target);

/* ========================================================================== */
/* NVMe-oF Initiator Client Library API                                       */
/* ========================================================================== */

typedef struct bf_nvme_of_initiator bf_nvme_of_initiator_t;

/**
 * @brief Initiator telemetry and transfer metrics.
 */
typedef struct bf_nvme_of_stats {
    uint64_t cmds_sent;             /**< Total SQEs dispatched over fabric */
    uint64_t cpls_reaped;           /**< Total CQEs reaped from fabric */
    uint64_t bytes_read;            /**< Total bytes received via C2HData */
    uint64_t bytes_written;         /**< Total bytes transmitted via in-capsule payload */
    uint64_t roundtrip_latency_ns;  /**< Cumulative command roundtrip latency in nanoseconds */
} bf_nvme_of_stats_t;

/**
 * @brief Connects to an NVMe-oF target daemon over live TCP socket and executes ICReq/ICResp handshake.
 *
 * @param out_init Pointer to receive initiator handle.
 * @param host Target host IPv4 address.
 * @param port Target TCP port.
 * @return BF_STATUS_OK on success, error code on connection/handshake failure.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_connect_tcp(bf_nvme_of_initiator_t **out_init,
                                             const char *host,
                                             uint16_t port);

/**
 * @brief Connects to an NVMe-oF target daemon via in-memory mock channel and executes handshake.
 *
 * @param out_init Pointer to receive initiator handle.
 * @param mock_chan Initialized mock transport channel.
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_connect_mock(bf_nvme_of_initiator_t **out_init,
                                              bf_nvme_of_mock_channel_t *mock_chan);

/**
 * @brief Submits an arbitrary 64-byte NVMe SQE over the fabric with optional in-capsule write data.
 *
 * Waits synchronously for the target's CapsuleResp (CQE) and any associated C2HData.
 *
 * @param init Initiator handle.
 * @param sqe Pointer to 64-byte NVMe Submission Queue Entry.
 * @param in_capsule_data Optional in-capsule data to transmit (for writes), or NULL.
 * @param in_capsule_len Length of in_capsule_data in bytes (up to 16 KiB).
 * @param out_cqe Pointer to receive 16-byte Completion Queue Entry.
 * @param out_data Optional buffer to receive C2HData (for reads), or NULL.
 * @param out_data_len In: capacity of out_data buffer. Out: actual bytes received.
 * @return BF_STATUS_OK on success, error code on fabric/transport failure.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_submit_cmd(bf_nvme_of_initiator_t *init,
                                            const bf_nvme_sqe_t *sqe,
                                            const void *in_capsule_data,
                                            size_t in_capsule_len,
                                            bf_nvme_cqe_t *out_cqe,
                                            void *out_data,
                                            size_t *out_data_len);

/**
 * @brief High-level helper: writes logical blocks to a remote namespace via in-capsule NVMe write.
 *
 * @param init Initiator handle.
 * @param nsid Target namespace ID (1 = Conventional, 2 = ZNS).
 * @param slba Starting LBA.
 * @param num_blocks Number of 4096-byte logical blocks to write.
 * @param buf Data buffer (size must be >= num_blocks * 4096).
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_write_blocks(bf_nvme_of_initiator_t *init,
                                              uint32_t nsid,
                                              uint64_t slba,
                                              uint32_t num_blocks,
                                              const void *buf);

/**
 * @brief High-level helper: reads logical blocks from a remote namespace via NVMe read over fabric.
 *
 * @param init Initiator handle.
 * @param nsid Target namespace ID.
 * @param slba Starting LBA.
 * @param num_blocks Number of 4096-byte logical blocks to read.
 * @param buf Buffer to receive data (size must be >= num_blocks * 4096).
 * @return BF_STATUS_OK on success, error code otherwise.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_read_blocks(bf_nvme_of_initiator_t *init,
                                             uint32_t nsid,
                                             uint64_t slba,
                                             uint32_t num_blocks,
                                             void *buf);

/**
 * @brief Queries operational metrics and telemetry from the initiator.
 */
BF_WARN_UNUSED
bf_status_t bf_nvme_of_initiator_get_stats(const bf_nvme_of_initiator_t *init,
                                           bf_nvme_of_stats_t *out_stats);

/**
 * @brief Disconnects the initiator from the target and frees initiator resources.
 */
void bf_nvme_of_initiator_disconnect(bf_nvme_of_initiator_t *init);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_NVME_OF_H */
