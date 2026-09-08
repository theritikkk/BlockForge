/**
 * @file io_uring.c
 * @brief Native Linux io_uring kernel submission/completion ring implementation.
 */

#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/async_io.h"
#include "blockforge/io_uring_types.h"
#include "io_uring_backend.h"

#if defined(__linux__)

#include <sys/mman.h>
#include <sys/syscall.h>

struct bf_io_uring_engine {
    int ring_fd;
    struct io_uring_params params;

    void *sq_ring_ptr;
    size_t sq_ring_sz;

    void *cq_ring_ptr;
    size_t cq_ring_sz;

    struct io_uring_sqe *sqes;
    size_t sqes_sz;

    /* Pointers directly into kernel mmap SQ ring */
    _Atomic uint32_t *sq_khead;
    _Atomic uint32_t *sq_ktail;
    uint32_t *sq_kring_mask;
    uint32_t *sq_kring_entries;
    uint32_t *sq_kflags;
    uint32_t *sq_kdropped;
    uint32_t *sq_array;

    /* Pointers directly into kernel mmap CQ ring */
    _Atomic uint32_t *cq_khead;
    _Atomic uint32_t *cq_ktail;
    uint32_t *cq_kring_mask;
    uint32_t *cq_kring_entries;
    uint32_t *cq_koverflow;
    struct io_uring_cqe *cqes;

    /* Shadow counters maintained by userspace */
    uint32_t sq_head;
    uint32_t sq_tail;
    uint32_t cq_head;

    /* Staging buffer for client SQE construction */
    bf_async_sqe_t *client_sqes;
    uint32_t client_head;
    uint32_t client_tail;
    uint32_t entries;
};

bool bf_io_uring_is_supported(void)
{
    struct io_uring_params p;
    memset(&p, 0, sizeof(p));
    long ret = syscall(__NR_io_uring_setup, 1, &p);
    if (ret >= 0) {
        (void)close((int)ret);
        return true;
    }
    return false;
}

bf_status_t bf_io_uring_create(const bf_async_config_t *config, bf_io_uring_engine_t **out_engine)
{
    if (config == NULL || out_engine == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t entries = config->entries;
    if (entries < 2U || (entries & (entries - 1U)) != 0U) {
        return BF_ERR_INVALID_ARG;
    }

    bf_io_uring_engine_t *engine = (bf_io_uring_engine_t *)calloc(1U, sizeof(bf_io_uring_engine_t));
    if (engine == NULL) {
        return BF_ERR_NO_MEM;
    }

    engine->ring_fd = -1;
    engine->entries = entries;

    if (config->flags & BF_ASYNC_F_SQPOLL) {
        engine->params.flags |= IORING_SETUP_SQPOLL;
        engine->params.sq_thread_idle = 2000U; /* 2000 ms */
    }
    if (config->flags & BF_ASYNC_F_IOPOLL) {
        engine->params.flags |= IORING_SETUP_IOPOLL;
    }

    long fd_ret = syscall(__NR_io_uring_setup, entries, &engine->params);
    if (fd_ret < 0) {
        free(engine);
        return BF_ERR_IO;
    }
    engine->ring_fd = (int)fd_ret;

    /* Calculate mmap sizes for SQ and CQ rings */
    size_t s_ring_sz = (size_t)engine->params.sq_off.array +
                       (size_t)engine->params.sq_entries * sizeof(uint32_t);
    size_t c_ring_sz = (size_t)engine->params.cq_off.cqes +
                       (size_t)engine->params.cq_entries * sizeof(struct io_uring_cqe);

    bool single_mmap = (engine->params.features & IORING_FEAT_SINGLE_MMAP) != 0U;
    if (single_mmap) {
        if (c_ring_sz > s_ring_sz) {
            s_ring_sz = c_ring_sz;
        }
        c_ring_sz = s_ring_sz;
    }

    engine->sq_ring_sz = s_ring_sz;
    engine->sq_ring_ptr = mmap(NULL, s_ring_sz, PROT_READ | PROT_WRITE,
                               MAP_SHARED | MAP_POPULATE, engine->ring_fd,
                               (off_t)IORING_OFF_SQ_RING);
    if (engine->sq_ring_ptr == MAP_FAILED) {
        bf_io_uring_destroy(engine);
        return BF_ERR_IO;
    }

    if (single_mmap) {
        engine->cq_ring_ptr = engine->sq_ring_ptr;
        engine->cq_ring_sz = s_ring_sz;
    } else {
        engine->cq_ring_sz = c_ring_sz;
        engine->cq_ring_ptr = mmap(NULL, c_ring_sz, PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_POPULATE, engine->ring_fd,
                                   (off_t)IORING_OFF_CQ_RING);
        if (engine->cq_ring_ptr == MAP_FAILED) {
            bf_io_uring_destroy(engine);
            return BF_ERR_IO;
        }
    }

    /* Map SQEs array */
    engine->sqes_sz = (size_t)engine->params.sq_entries * sizeof(struct io_uring_sqe);
    void *sqes_ptr = mmap(NULL, engine->sqes_sz, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_POPULATE, engine->ring_fd,
                          (off_t)IORING_OFF_SQES);
    if (sqes_ptr == MAP_FAILED) {
        bf_io_uring_destroy(engine);
        return BF_ERR_IO;
    }
    engine->sqes = (struct io_uring_sqe *)sqes_ptr;

    /* Initialize SQ ring pointers */
    uint8_t *sq_base = (uint8_t *)engine->sq_ring_ptr;
    engine->sq_khead = (_Atomic uint32_t *)(void *)(sq_base + engine->params.sq_off.head);
    engine->sq_ktail = (_Atomic uint32_t *)(void *)(sq_base + engine->params.sq_off.tail);
    engine->sq_kring_mask = (uint32_t *)(void *)(sq_base + engine->params.sq_off.ring_mask);
    engine->sq_kring_entries = (uint32_t *)(void *)(sq_base + engine->params.sq_off.ring_entries);
    engine->sq_kflags = (uint32_t *)(void *)(sq_base + engine->params.sq_off.flags);
    engine->sq_kdropped = (uint32_t *)(void *)(sq_base + engine->params.sq_off.dropped);
    engine->sq_array = (uint32_t *)(void *)(sq_base + engine->params.sq_off.array);

    /* Initialize CQ ring pointers */
    uint8_t *cq_base = (uint8_t *)engine->cq_ring_ptr;
    engine->cq_khead = (_Atomic uint32_t *)(void *)(cq_base + engine->params.cq_off.head);
    engine->cq_ktail = (_Atomic uint32_t *)(void *)(cq_base + engine->params.cq_off.tail);
    engine->cq_kring_mask = (uint32_t *)(void *)(cq_base + engine->params.cq_off.ring_mask);
    engine->cq_kring_entries = (uint32_t *)(void *)(cq_base + engine->params.cq_off.ring_entries);
    engine->cq_koverflow = (uint32_t *)(void *)(cq_base + engine->params.cq_off.overflow);
    engine->cqes = (struct io_uring_cqe *)(void *)(cq_base + engine->params.cq_off.cqes);

    engine->sq_head = atomic_load_explicit(engine->sq_khead, memory_order_relaxed);
    engine->sq_tail = atomic_load_explicit(engine->sq_ktail, memory_order_relaxed);
    engine->cq_head = atomic_load_explicit(engine->cq_khead, memory_order_relaxed);

    /* Allocate client staging SQEs */
    engine->client_sqes = (bf_async_sqe_t *)calloc(entries, sizeof(bf_async_sqe_t));
    if (engine->client_sqes == NULL) {
        bf_io_uring_destroy(engine);
        return BF_ERR_NO_MEM;
    }

    *out_engine = engine;
    return BF_STATUS_OK;
}

bf_async_sqe_t *bf_io_uring_get_sqe(bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return NULL;
    }

    if (engine->client_tail - engine->client_head >= engine->entries) {
        return NULL;
    }

    uint32_t mask = engine->entries - 1U;
    bf_async_sqe_t *sqe = &engine->client_sqes[engine->client_tail & mask];
    memset(sqe, 0, sizeof(*sqe));
    engine->client_tail++;
    return sqe;
}

bf_status_t bf_io_uring_submit(bf_io_uring_engine_t *engine, uint32_t wait_nr, uint32_t *out_submitted)
{
    if (engine == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t to_submit = engine->client_tail - engine->client_head;
    if (to_submit == 0U && wait_nr == 0U) {
        if (out_submitted != NULL) {
            *out_submitted = 0U;
        }
        return BF_STATUS_OK;
    }

    uint32_t client_mask = engine->entries - 1U;
    uint32_t kmask = *engine->sq_kring_mask;

    for (uint32_t i = 0U; i < to_submit; i++) {
        const bf_async_sqe_t *c_sqe = &engine->client_sqes[(engine->client_head + i) & client_mask];
        uint32_t sq_idx = engine->sq_tail & kmask;
        struct io_uring_sqe *k_sqe = &engine->sqes[sq_idx];
        memset(k_sqe, 0, sizeof(*k_sqe));

        switch (c_sqe->opcode) {
        case BF_ASYNC_OP_READ:
            k_sqe->opcode = IORING_OP_READ;
            break;
        case BF_ASYNC_OP_WRITE:
            k_sqe->opcode = IORING_OP_WRITE;
            break;
        case BF_ASYNC_OP_FSYNC:
            k_sqe->opcode = IORING_OP_FSYNC;
            break;
        case BF_ASYNC_OP_NOP:
        default:
            k_sqe->opcode = IORING_OP_NOP;
            break;
        }

        k_sqe->fd = c_sqe->fd;
        k_sqe->off = c_sqe->offset;
        k_sqe->addr = (uint64_t)(uintptr_t)c_sqe->buf;
        k_sqe->len = c_sqe->len;
        k_sqe->user_data = c_sqe->user_data;

        engine->sq_array[sq_idx] = sq_idx;
        engine->sq_tail++;
    }

    engine->client_head = engine->client_tail;
    atomic_store_explicit(engine->sq_ktail, engine->sq_tail, memory_order_release);

    uint32_t enter_flags = 0U;
    if (wait_nr > 0U) {
        enter_flags |= IORING_ENTER_GETEVENTS;
    }

    long ret = syscall(__NR_io_uring_enter, engine->ring_fd, to_submit, wait_nr, enter_flags, NULL);
    if (ret < 0) {
        return BF_ERR_IO;
    }

    if (out_submitted != NULL) {
        *out_submitted = (uint32_t)ret;
    }
    return BF_STATUS_OK;
}

bf_status_t bf_io_uring_peek_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe)
{
    if (engine == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t head = engine->cq_head;
    uint32_t tail = atomic_load_explicit(engine->cq_ktail, memory_order_acquire);

    if (head == tail) {
        return BF_ERR_NOT_FOUND;
    }

    const struct io_uring_cqe *k_cqe = &engine->cqes[head & *engine->cq_kring_mask];
    out_cqe->user_data = k_cqe->user_data;
    out_cqe->res = k_cqe->res;
    out_cqe->flags = k_cqe->flags;

    return BF_STATUS_OK;
}

bf_status_t bf_io_uring_wait_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe)
{
    if (engine == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    while (true) {
        bf_status_t status = bf_io_uring_peek_cqe(engine, out_cqe);
        if (status == BF_STATUS_OK) {
            return BF_STATUS_OK;
        }

        long ret = syscall(__NR_io_uring_enter, engine->ring_fd, 0U, 1U, IORING_ENTER_GETEVENTS, NULL);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            return BF_ERR_IO;
        }
    }
}

bf_status_t bf_io_uring_wait_cqe_timeout(bf_io_uring_engine_t *engine,
                                         bf_async_cqe_t *out_cqe,
                                         uint32_t timeout_ms)
{
    if (engine == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    struct timespec start_time;
    (void)clock_gettime(CLOCK_MONOTONIC, &start_time);

    while (true) {
        bf_status_t status = bf_io_uring_peek_cqe(engine, out_cqe);
        if (status == BF_STATUS_OK) {
            return BF_STATUS_OK;
        }

        struct timespec now;
        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t elapsed_ms = (uint64_t)(now.tv_sec - start_time.tv_sec) * 1000ULL +
                              (uint64_t)(now.tv_nsec - start_time.tv_nsec) / 1000000ULL;
        if (elapsed_ms >= (uint64_t)timeout_ms) {
            return BF_ERR_TIMEOUT;
        }

        struct timespec sleep_ts;
        sleep_ts.tv_sec = 0;
        sleep_ts.tv_nsec = 100000; /* 100 microseconds */
        (void)nanosleep(&sleep_ts, NULL);
    }
}

void bf_io_uring_cqe_seen(bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return;
    }
    engine->cq_head++;
    atomic_store_explicit(engine->cq_khead, engine->cq_head, memory_order_release);
}

uint32_t bf_io_uring_sq_ready(const bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return 0U;
    }
    return engine->client_tail - engine->client_head;
}

uint32_t bf_io_uring_sq_space(const bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return 0U;
    }
    uint32_t used = engine->client_tail - engine->client_head;
    if (used >= engine->entries) {
        return 0U;
    }
    return engine->entries - used;
}

uint32_t bf_io_uring_cq_ready(const bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return 0U;
    }
    uint32_t tail = atomic_load_explicit(engine->cq_ktail, memory_order_acquire);
    return tail - engine->cq_head;
}

void bf_io_uring_destroy(bf_io_uring_engine_t *engine)
{
    if (engine == NULL) {
        return;
    }

    if (engine->sqes != NULL && engine->sqes != MAP_FAILED) {
        (void)munmap(engine->sqes, engine->sqes_sz);
    }

    if (engine->cq_ring_ptr != NULL && engine->cq_ring_ptr != MAP_FAILED &&
        engine->cq_ring_ptr != engine->sq_ring_ptr) {
        (void)munmap(engine->cq_ring_ptr, engine->cq_ring_sz);
    }

    if (engine->sq_ring_ptr != NULL && engine->sq_ring_ptr != MAP_FAILED) {
        (void)munmap(engine->sq_ring_ptr, engine->sq_ring_sz);
    }

    if (engine->ring_fd >= 0) {
        (void)close(engine->ring_fd);
    }

    free(engine->client_sqes);
    free(engine);
}

#else /* !defined(__linux__) */

bool bf_io_uring_is_supported(void)
{
    return false;
}

bf_status_t bf_io_uring_create(const bf_async_config_t *config, bf_io_uring_engine_t **out_engine)
{
    (void)config;
    if (out_engine != NULL) {
        *out_engine = NULL;
    }
    return BF_ERR_NOT_FOUND;
}

bf_async_sqe_t *bf_io_uring_get_sqe(bf_io_uring_engine_t *engine)
{
    (void)engine;
    return NULL;
}

bf_status_t bf_io_uring_submit(bf_io_uring_engine_t *engine, uint32_t wait_nr, uint32_t *out_submitted)
{
    (void)engine;
    (void)wait_nr;
    if (out_submitted != NULL) {
        *out_submitted = 0U;
    }
    return BF_ERR_NOT_FOUND;
}

bf_status_t bf_io_uring_peek_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe)
{
    (void)engine;
    (void)out_cqe;
    return BF_ERR_NOT_FOUND;
}

bf_status_t bf_io_uring_wait_cqe(bf_io_uring_engine_t *engine, bf_async_cqe_t *out_cqe)
{
    (void)engine;
    (void)out_cqe;
    return BF_ERR_NOT_FOUND;
}

bf_status_t bf_io_uring_wait_cqe_timeout(bf_io_uring_engine_t *engine,
                                         bf_async_cqe_t *out_cqe,
                                         uint32_t timeout_ms)
{
    (void)engine;
    (void)out_cqe;
    (void)timeout_ms;
    return BF_ERR_NOT_FOUND;
}

void bf_io_uring_cqe_seen(bf_io_uring_engine_t *engine)
{
    (void)engine;
}

uint32_t bf_io_uring_sq_ready(const bf_io_uring_engine_t *engine)
{
    (void)engine;
    return 0U;
}

uint32_t bf_io_uring_sq_space(const bf_io_uring_engine_t *engine)
{
    (void)engine;
    return 0U;
}

uint32_t bf_io_uring_cq_ready(const bf_io_uring_engine_t *engine)
{
    (void)engine;
    return 0U;
}

void bf_io_uring_destroy(bf_io_uring_engine_t *engine)
{
    (void)engine;
}

#endif /* defined(__linux__) */
