/**
 * @file io_uring_types.h
 * @brief Raw Linux io_uring kernel ABI data structures, opcodes, and flags.
 *
 * Provides a self-contained, zero-dependency C17 definition of the Linux kernel
 * io_uring UAPI interface, matching <linux/io_uring.h>.
 */

#ifndef BLOCKFORGE_IO_URING_TYPES_H
#define BLOCKFORGE_IO_URING_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Linux io_uring Syscall Numbers                                             */
/* ========================================================================== */

#ifndef __NR_io_uring_setup
#if defined(__x86_64__)
#define __NR_io_uring_setup    425
#define __NR_io_uring_enter    426
#define __NR_io_uring_register 427
#elif defined(__aarch64__)
#define __NR_io_uring_setup    425
#define __NR_io_uring_enter    426
#define __NR_io_uring_register 427
#elif defined(__riscv)
#define __NR_io_uring_setup    425
#define __NR_io_uring_enter    426
#define __NR_io_uring_register 427
#else
#define __NR_io_uring_setup    425
#define __NR_io_uring_enter    426
#define __NR_io_uring_register 427
#endif
#endif

/* ========================================================================== */
/* Magic mmap Offsets for Kernel Shared Rings                                 */
/* ========================================================================== */

#define IORING_OFF_SQ_RING 0ULL
#define IORING_OFF_CQ_RING 0x8000000ULL
#define IORING_OFF_SQES    0x10000000ULL

/* ========================================================================== */
/* Submission Queue Entry (SQE) Flags & Opcodes                               */
/* ========================================================================== */

#define IOSQE_FIXED_FILE_BIT    0
#define IOSQE_IO_DRAIN_BIT      1
#define IOSQE_IO_LINK_BIT       2
#define IOSQE_IO_HARDLINK_BIT   3
#define IOSQE_ASYNC_BIT         4
#define IOSQE_BUFFER_SELECT_BIT 5

#define IOSQE_FIXED_FILE        (1U << IOSQE_FIXED_FILE_BIT)
#define IOSQE_IO_DRAIN          (1U << IOSQE_IO_DRAIN_BIT)
#define IOSQE_IO_LINK           (1U << IOSQE_IO_LINK_BIT)
#define IOSQE_IO_HARDLINK       (1U << IOSQE_IO_HARDLINK_BIT)
#define IOSQE_ASYNC             (1U << IOSQE_ASYNC_BIT)
#define IOSQE_BUFFER_SELECT     (1U << IOSQE_BUFFER_SELECT_BIT)

enum bf_io_uring_op {
    IORING_OP_NOP = 0,
    IORING_OP_READV = 1,
    IORING_OP_WRITEV = 2,
    IORING_OP_FSYNC = 3,
    IORING_OP_READ_FIXED = 4,
    IORING_OP_WRITE_FIXED = 5,
    IORING_OP_POLL_ADD = 6,
    IORING_OP_POLL_REMOVE = 7,
    IORING_OP_SYNC_FILE_RANGE = 8,
    IORING_OP_SENDMSG = 9,
    IORING_OP_RECVMSG = 10,
    IORING_OP_TIMEOUT = 11,
    IORING_OP_TIMEOUT_REMOVE = 12,
    IORING_OP_ACCEPT = 13,
    IORING_OP_ASYNC_CANCEL = 14,
    IORING_OP_LINK_TIMEOUT = 15,
    IORING_OP_CONNECT = 16,
    IORING_OP_FALLOCATE = 17,
    IORING_OP_OPENAT = 18,
    IORING_OP_CLOSE = 19,
    IORING_OP_FILES_UPDATE = 20,
    IORING_OP_STATX = 21,
    IORING_OP_READ = 22,
    IORING_OP_WRITE = 23,
    IORING_OP_LAST = 24
};

/* ========================================================================== */
/* Setup & Enter Flags                                                        */
/* ========================================================================== */

#define IORING_SETUP_IOPOLL     (1U << 0)
#define IORING_SETUP_SQPOLL     (1U << 1)
#define IORING_SETUP_SQ_AFF     (1U << 2)
#define IORING_SETUP_CQSIZE     (1U << 3)
#define IORING_SETUP_CLAMP      (1U << 4)
#define IORING_SETUP_ATTACH_WQ  (1U << 5)

#define IORING_ENTER_GETEVENTS  (1U << 0)
#define IORING_ENTER_SQ_WAKEUP  (1U << 1)
#define IORING_ENTER_SQ_WAIT    (1U << 2)

#define IORING_FEAT_SINGLE_MMAP     (1U << 0)
#define IORING_FEAT_NODROP          (1U << 1)
#define IORING_FEAT_SUBMIT_STABLE   (1U << 2)
#define IORING_FEAT_RW_CUR_POS      (1U << 3)
#define IORING_FEAT_CUR_PERSONALITY (1U << 4)
#define IORING_FEAT_FAST_POLL       (1U << 5)

#define IORING_CQE_F_BUFFER         (1U << 0)
#define IORING_CQE_F_MORE           (1U << 1)

#define IORING_FSYNC_DATASYNC       (1U << 0)

/* ========================================================================== */
/* io_uring Ring Data Structures                                              */
/* ========================================================================== */

/**
 * @brief Submission Queue Entry (SQE).
 * Exactly 64 bytes layout matching Linux kernel UAPI.
 */
struct io_uring_sqe {
    uint8_t  opcode;
    uint8_t  flags;
    uint16_t ioprio;
    int32_t  fd;
    union {
        uint64_t off;
        uint64_t addr2;
    };
    union {
        uint64_t addr;
        uint64_t splice_off_in;
    };
    uint32_t len;
    union {
        uint32_t rw_flags;
        uint32_t fsync_flags;
        uint32_t poll_events;
        uint32_t sync_range_flags;
        uint32_t msg_flags;
        uint32_t timeout_flags;
        uint32_t open_flags;
    };
    uint64_t user_data;
    union {
        uint16_t buf_index;
        uint16_t buf_group;
    };
    uint16_t personality;
    int32_t  splice_fd_in;
    uint64_t __pad2[2];
};

_Static_assert(sizeof(struct io_uring_sqe) == 64, "struct io_uring_sqe must be exactly 64 bytes");

/**
 * @brief Completion Queue Entry (CQE).
 * Exactly 16 bytes layout matching Linux kernel UAPI.
 */
struct io_uring_cqe {
    uint64_t user_data;
    int32_t  res;
    uint32_t flags;
};

_Static_assert(sizeof(struct io_uring_cqe) == 16, "struct io_uring_cqe must be exactly 16 bytes");

/**
 * @brief Offsets within mmap-ed Submission Queue ring buffer.
 */
struct io_sqring_offsets {
    uint32_t head;
    uint32_t tail;
    uint32_t ring_mask;
    uint32_t ring_entries;
    uint32_t flags;
    uint32_t dropped;
    uint32_t array;
    uint32_t resv1;
    uint64_t user_addr;
};

/**
 * @brief Offsets within mmap-ed Completion Queue ring buffer.
 */
struct io_cqring_offsets {
    uint32_t head;
    uint32_t tail;
    uint32_t ring_mask;
    uint32_t ring_entries;
    uint32_t overflow;
    uint32_t cqes;
    uint32_t flags;
    uint32_t resv1;
    uint64_t user_addr;
};

/**
 * @brief Parameter structure passed to io_uring_setup syscall.
 */
struct io_uring_params {
    uint32_t sq_entries;
    uint32_t cq_entries;
    uint32_t flags;
    uint32_t sq_thread_cpu;
    uint32_t sq_thread_idle;
    uint32_t features;
    uint32_t wq_fd;
    uint32_t resv[3];
    struct io_sqring_offsets sq_off;
    struct io_cqring_offsets cq_off;
};

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_IO_URING_TYPES_H */
