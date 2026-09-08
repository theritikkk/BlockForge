/**
 * @file async_io.c
 * @brief Implementation of unified Asynchronous I/O engine.
 */

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "blockforge/async_io.h"
#include "blockforge/thread_pool.h"
#include "io_uring_backend.h"

typedef struct bf_async_task {
    struct bf_async *async;
    bf_async_sqe_t sqe;
} bf_async_task_t;

struct bf_async {
    bf_async_backend_t backend;
    uint32_t entries;

    /* Native Linux io_uring engine (when backend == BF_ASYNC_BACKEND_IO_URING) */
    bf_io_uring_engine_t *uring_engine;

    /* Ring buffers for threadpool and sync backends */
    bf_async_sqe_t *sq_entries;
    bf_async_cqe_t *cq_entries;
    uint32_t sq_capacity;
    uint32_t cq_capacity;
    uint32_t sq_head;
    uint32_t sq_tail;
    uint32_t cq_head;
    uint32_t cq_tail;

    pthread_mutex_t lock;
    pthread_cond_t cond_cq;
    _Atomic uint32_t in_flight;

    /* Worker thread pool for THREADPOOL backend */
    bf_thread_pool_t *thread_pool;
    bf_async_task_t *tasks;
};

static void async_worker_task(void *arg)
{
    bf_async_task_t *task = (bf_async_task_t *)arg;
    bf_async_t *async = task->async;
    const bf_async_sqe_t *sqe = &task->sqe;

    int32_t res = 0;
    switch (sqe->opcode) {
    case BF_ASYNC_OP_READ: {
        ssize_t ret = pread(sqe->fd, sqe->buf, (size_t)sqe->len, (off_t)sqe->offset);
        if (ret < 0) {
            res = -errno;
        } else {
            res = (int32_t)ret;
        }
        break;
    }
    case BF_ASYNC_OP_WRITE: {
        ssize_t ret = pwrite(sqe->fd, sqe->buf, (size_t)sqe->len, (off_t)sqe->offset);
        if (ret < 0) {
            res = -errno;
        } else {
            res = (int32_t)ret;
        }
        break;
    }
    case BF_ASYNC_OP_FSYNC: {
        int ret = fsync(sqe->fd);
        if (ret < 0) {
            res = -errno;
        } else {
            res = 0;
        }
        break;
    }
    case BF_ASYNC_OP_NOP:
    default:
        res = 0;
        break;
    }

    (void)pthread_mutex_lock(&async->lock);
    uint32_t cq_mask = async->cq_capacity - 1U;
    uint32_t idx = async->cq_tail & cq_mask;
    async->cq_entries[idx].user_data = sqe->user_data;
    async->cq_entries[idx].res = res;
    async->cq_entries[idx].flags = 0U;
    async->cq_tail++;
    (void)atomic_fetch_sub_explicit(&async->in_flight, 1U, memory_order_acq_rel);
    (void)pthread_cond_broadcast(&async->cond_cq);
    (void)pthread_mutex_unlock(&async->lock);
}

bool bf_async_is_io_uring_supported(void)
{
    return bf_io_uring_is_supported();
}

const char *bf_async_backend_name(bf_async_backend_t backend)
{
    switch (backend) {
    case BF_ASYNC_BACKEND_IO_URING:
        return "io_uring";
    case BF_ASYNC_BACKEND_THREADPOOL:
        return "threadpool";
    case BF_ASYNC_BACKEND_SYNC:
        return "sync";
    case BF_ASYNC_BACKEND_AUTO:
    default:
        return "auto";
    }
}

bf_status_t bf_async_create(const bf_async_config_t *config, bf_async_t **out_async)
{
    if (config == NULL || out_async == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uint32_t entries = config->entries;
    if (entries < 2U || (entries & (entries - 1U)) != 0U) {
        return BF_ERR_INVALID_ARG;
    }

    bf_async_backend_t backend = config->backend;
    if (backend == BF_ASYNC_BACKEND_AUTO) {
        if (bf_io_uring_is_supported()) {
            backend = BF_ASYNC_BACKEND_IO_URING;
        } else {
            backend = BF_ASYNC_BACKEND_THREADPOOL;
        }
    }

    bf_async_t *async = (bf_async_t *)calloc(1U, sizeof(bf_async_t));
    if (async == NULL) {
        return BF_ERR_NO_MEM;
    }

    async->backend = backend;
    async->entries = entries;

    if (backend == BF_ASYNC_BACKEND_IO_URING) {
        bf_status_t status = bf_io_uring_create(config, &async->uring_engine);
        if (status != BF_STATUS_OK) {
            /* If AUTO was chosen originally and io_uring setup failed, fallback to threadpool */
            if (config->backend == BF_ASYNC_BACKEND_AUTO) {
                async->backend = BF_ASYNC_BACKEND_THREADPOOL;
                backend = BF_ASYNC_BACKEND_THREADPOOL;
            } else {
                free(async);
                return status;
            }
        } else {
            *out_async = async;
            return BF_STATUS_OK;
        }
    }

    /* Initialize synchronization primitives for THREADPOOL and SYNC */
    if (pthread_mutex_init(&async->lock, NULL) != 0) {
        free(async);
        return BF_ERR_IO;
    }
    if (pthread_cond_init(&async->cond_cq, NULL) != 0) {
        (void)pthread_mutex_destroy(&async->lock);
        free(async);
        return BF_ERR_IO;
    }

    atomic_init(&async->in_flight, 0U);

    async->sq_capacity = entries;
    async->sq_entries = (bf_async_sqe_t *)calloc(async->sq_capacity, sizeof(bf_async_sqe_t));
    if (async->sq_entries == NULL) {
        bf_async_destroy(async);
        return BF_ERR_NO_MEM;
    }

    /* CQ ring capacity is doubled to guarantee zero overflow under full queue depth */
    async->cq_capacity = entries * 2U;
    async->cq_entries = (bf_async_cqe_t *)calloc(async->cq_capacity, sizeof(bf_async_cqe_t));
    if (async->cq_entries == NULL) {
        bf_async_destroy(async);
        return BF_ERR_NO_MEM;
    }

    if (backend == BF_ASYNC_BACKEND_THREADPOOL) {
        uint32_t workers = config->num_workers > 0U ? config->num_workers : 4U;
        uint32_t task_queue_cap = entries * 2U;
        bf_status_t status = bf_thread_pool_create(workers, task_queue_cap, &async->thread_pool);
        if (status != BF_STATUS_OK) {
            bf_async_destroy(async);
            return status;
        }

        async->tasks = (bf_async_task_t *)calloc(entries, sizeof(bf_async_task_t));
        if (async->tasks == NULL) {
            bf_async_destroy(async);
            return BF_ERR_NO_MEM;
        }
    }

    *out_async = async;
    return BF_STATUS_OK;
}

bf_async_sqe_t *bf_async_get_sqe(bf_async_t *async)
{
    if (async == NULL) {
        return NULL;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_get_sqe(async->uring_engine);
    }

    (void)pthread_mutex_lock(&async->lock);
    if (async->sq_tail - async->sq_head >= async->sq_capacity) {
        (void)pthread_mutex_unlock(&async->lock);
        return NULL;
    }

    uint32_t mask = async->sq_capacity - 1U;
    bf_async_sqe_t *sqe = &async->sq_entries[async->sq_tail & mask];
    memset(sqe, 0, sizeof(*sqe));
    async->sq_tail++;
    (void)pthread_mutex_unlock(&async->lock);
    return sqe;
}

void bf_async_prep_read(bf_async_sqe_t *sqe,
                        int fd,
                        void *buf,
                        uint32_t len,
                        uint64_t offset,
                        uint64_t user_data)
{
    if (sqe == NULL) {
        return;
    }
    sqe->opcode = (uint8_t)BF_ASYNC_OP_READ;
    sqe->fd = fd;
    sqe->buf = buf;
    sqe->len = len;
    sqe->offset = offset;
    sqe->user_data = user_data;
}

void bf_async_prep_write(bf_async_sqe_t *sqe,
                         int fd,
                         const void *buf,
                         uint32_t len,
                         uint64_t offset,
                         uint64_t user_data)
{
    if (sqe == NULL) {
        return;
    }
    sqe->opcode = (uint8_t)BF_ASYNC_OP_WRITE;
    sqe->fd = fd;
    sqe->buf = (void *)(uintptr_t)buf;
    sqe->len = len;
    sqe->offset = offset;
    sqe->user_data = user_data;
}

void bf_async_prep_fsync(bf_async_sqe_t *sqe, int fd, uint64_t user_data)
{
    if (sqe == NULL) {
        return;
    }
    sqe->opcode = (uint8_t)BF_ASYNC_OP_FSYNC;
    sqe->fd = fd;
    sqe->user_data = user_data;
}

void bf_async_prep_nop(bf_async_sqe_t *sqe, uint64_t user_data)
{
    if (sqe == NULL) {
        return;
    }
    sqe->opcode = (uint8_t)BF_ASYNC_OP_NOP;
    sqe->user_data = user_data;
}

bf_status_t bf_async_submit(bf_async_t *async, uint32_t *out_submitted)
{
    return bf_async_submit_and_wait(async, 0U, out_submitted);
}

bf_status_t bf_async_submit_and_wait(bf_async_t *async, uint32_t wait_nr, uint32_t *out_submitted)
{
    if (async == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_submit(async->uring_engine, wait_nr, out_submitted);
    }

    (void)pthread_mutex_lock(&async->lock);
    uint32_t to_submit = async->sq_tail - async->sq_head;
    uint32_t sq_mask = async->sq_capacity - 1U;

    if (async->backend == BF_ASYNC_BACKEND_SYNC) {
        /* Execute all queued SQEs synchronously on the caller thread */
        for (uint32_t i = 0U; i < to_submit; i++) {
            const bf_async_sqe_t *sqe = &async->sq_entries[(async->sq_head + i) & sq_mask];
            int32_t res = 0;

            switch (sqe->opcode) {
            case BF_ASYNC_OP_READ: {
                ssize_t ret = pread(sqe->fd, sqe->buf, (size_t)sqe->len, (off_t)sqe->offset);
                res = (ret < 0) ? -errno : (int32_t)ret;
                break;
            }
            case BF_ASYNC_OP_WRITE: {
                ssize_t ret = pwrite(sqe->fd, sqe->buf, (size_t)sqe->len, (off_t)sqe->offset);
                res = (ret < 0) ? -errno : (int32_t)ret;
                break;
            }
            case BF_ASYNC_OP_FSYNC: {
                int ret = fsync(sqe->fd);
                res = (ret < 0) ? -errno : 0;
                break;
            }
            case BF_ASYNC_OP_NOP:
            default:
                res = 0;
                break;
            }

            uint32_t cq_idx = async->cq_tail & (async->cq_capacity - 1U);
            async->cq_entries[cq_idx].user_data = sqe->user_data;
            async->cq_entries[cq_idx].res = res;
            async->cq_entries[cq_idx].flags = 0U;
            async->cq_tail++;
        }

        async->sq_head = async->sq_tail;
        if (out_submitted != NULL) {
            *out_submitted = to_submit;
        }
        (void)pthread_mutex_unlock(&async->lock);
        return BF_STATUS_OK;
    }

    /* Asynchronous dispatch via thread pool */
    for (uint32_t i = 0U; i < to_submit; i++) {
        uint32_t idx = (async->sq_head + i) & sq_mask;
        async->tasks[idx].async = async;
        async->tasks[idx].sqe = async->sq_entries[idx];

        (void)atomic_fetch_add_explicit(&async->in_flight, 1U, memory_order_relaxed);
        bf_status_t sub_st = bf_thread_pool_submit(async->thread_pool,
                                                   async_worker_task,
                                                   &async->tasks[idx]);
        if (sub_st != BF_STATUS_OK) {
            (void)atomic_fetch_sub_explicit(&async->in_flight, 1U, memory_order_relaxed);
            uint32_t cq_idx = async->cq_tail & (async->cq_capacity - 1U);
            async->cq_entries[cq_idx].user_data = async->sq_entries[idx].user_data;
            async->cq_entries[cq_idx].res = -EAGAIN;
            async->cq_entries[cq_idx].flags = 0U;
            async->cq_tail++;
        }
    }

    async->sq_head = async->sq_tail;
    if (out_submitted != NULL) {
        *out_submitted = to_submit;
    }

    while (wait_nr > 0U && (async->cq_tail - async->cq_head) < wait_nr) {
        (void)pthread_cond_wait(&async->cond_cq, &async->lock);
    }

    (void)pthread_mutex_unlock(&async->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_async_peek_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe)
{
    if (async == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_peek_cqe(async->uring_engine, out_cqe);
    }

    (void)pthread_mutex_lock(&async->lock);
    if (async->cq_head == async->cq_tail) {
        (void)pthread_mutex_unlock(&async->lock);
        return BF_ERR_NOT_FOUND;
    }

    uint32_t cq_mask = async->cq_capacity - 1U;
    *out_cqe = async->cq_entries[async->cq_head & cq_mask];
    (void)pthread_mutex_unlock(&async->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_async_reap_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe)
{
    bf_status_t status = bf_async_peek_cqe(async, out_cqe);
    if (status == BF_STATUS_OK) {
        bf_async_cqe_seen(async);
    }
    return status;
}

bf_status_t bf_async_wait_cqe(bf_async_t *async, bf_async_cqe_t *out_cqe)
{
    if (async == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_wait_cqe(async->uring_engine, out_cqe);
    }

    (void)pthread_mutex_lock(&async->lock);
    while (async->cq_head == async->cq_tail) {
        (void)pthread_cond_wait(&async->cond_cq, &async->lock);
    }

    uint32_t cq_mask = async->cq_capacity - 1U;
    *out_cqe = async->cq_entries[async->cq_head & cq_mask];
    (void)pthread_mutex_unlock(&async->lock);
    return BF_STATUS_OK;
}

bf_status_t bf_async_wait_cqe_timeout(bf_async_t *async, bf_async_cqe_t *out_cqe, uint32_t timeout_ms)
{
    if (async == NULL || out_cqe == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_wait_cqe_timeout(async->uring_engine, out_cqe, timeout_ms);
    }

    struct timespec ts;
    (void)clock_gettime(CLOCK_REALTIME, &ts);

    uint64_t sec_add = (uint64_t)timeout_ms / 1000ULL;
    uint64_t nsec_add = ((uint64_t)timeout_ms % 1000ULL) * 1000000ULL;

    ts.tv_sec += (time_t)sec_add;
    ts.tv_nsec += (long)nsec_add;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    (void)pthread_mutex_lock(&async->lock);
    while (async->cq_head == async->cq_tail) {
        int ret = pthread_cond_timedwait(&async->cond_cq, &async->lock, &ts);
        if (ret == ETIMEDOUT) {
            if (async->cq_head == async->cq_tail) {
                (void)pthread_mutex_unlock(&async->lock);
                return BF_ERR_TIMEOUT;
            }
            break;
        }
    }

    uint32_t cq_mask = async->cq_capacity - 1U;
    *out_cqe = async->cq_entries[async->cq_head & cq_mask];
    (void)pthread_mutex_unlock(&async->lock);
    return BF_STATUS_OK;
}

void bf_async_cqe_seen(bf_async_t *async)
{
    if (async == NULL) {
        return;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        bf_io_uring_cqe_seen(async->uring_engine);
        return;
    }

    (void)pthread_mutex_lock(&async->lock);
    if (async->cq_head != async->cq_tail) {
        async->cq_head++;
    }
    (void)pthread_mutex_unlock(&async->lock);
}

uint32_t bf_async_sq_ready(const bf_async_t *async)
{
    if (async == NULL) {
        return 0U;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_sq_ready(async->uring_engine);
    }

    return async->sq_tail - async->sq_head;
}

uint32_t bf_async_sq_space(const bf_async_t *async)
{
    if (async == NULL) {
        return 0U;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_sq_space(async->uring_engine);
    }

    uint32_t used = async->sq_tail - async->sq_head;
    if (used >= async->sq_capacity) {
        return 0U;
    }
    return async->sq_capacity - used;
}

uint32_t bf_async_cq_ready(const bf_async_t *async)
{
    if (async == NULL) {
        return 0U;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        return bf_io_uring_cq_ready(async->uring_engine);
    }

    return async->cq_tail - async->cq_head;
}

bf_async_backend_t bf_async_get_backend(const bf_async_t *async)
{
    if (async == NULL) {
        return BF_ASYNC_BACKEND_AUTO;
    }
    return async->backend;
}

void bf_async_destroy(bf_async_t *async)
{
    if (async == NULL) {
        return;
    }

    if (async->backend == BF_ASYNC_BACKEND_IO_URING) {
        bf_io_uring_destroy(async->uring_engine);
        free(async);
        return;
    }

    if (async->thread_pool != NULL) {
        (void)bf_thread_pool_wait_idle(async->thread_pool);
        bf_thread_pool_destroy(async->thread_pool);
    }

    free(async->tasks);
    free(async->sq_entries);
    free(async->cq_entries);

    (void)pthread_cond_destroy(&async->cond_cq);
    (void)pthread_mutex_destroy(&async->lock);

    free(async);
}
