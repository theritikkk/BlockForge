/**
 * @file test_request.c
 * @brief Unit tests for BlockForge request descriptors, queues, and execution engine.
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blockforge/block_device.h"
#include "blockforge/engine.h"
#include "blockforge/request.h"
#include "blockforge/request_queue.h"
#include "test_framework.h"

#define TEST_ENGINE_IMG "test_engine_dev.img"

static void cleanup_engine_file(void)
{
    (void)unlink(TEST_ENGINE_IMG);
}

static void test_request_primitives(void)
{
    bf_request_t req;
    char dummy_buf[4096];

    /* Valid write initialization */
    ASSERT_OK(bf_request_init(&req, BF_OP_WRITE, 10ULL, 1U, dummy_buf, NULL, NULL));
    ASSERT_EQ(req.op, BF_OP_WRITE);
    ASSERT_EQ(req.state, BF_REQ_STATE_INIT);
    ASSERT_EQ(req.lba, 10ULL);
    ASSERT_EQ(req.num_blocks, 1U);
    ASSERT_EQ(req.buf, dummy_buf);
    ASSERT_EQ(req.status, BF_STATUS_OK);
    ASSERT_EQ(strcmp(bf_op_type_str(BF_OP_WRITE), "WRITE"), 0);
    ASSERT_EQ(strcmp(bf_req_state_str(BF_REQ_STATE_INIT), "INIT"), 0);

    /* Valid flush initialization (buffer can be NULL, num_blocks 0) */
    ASSERT_OK(bf_request_init(&req, BF_OP_FLUSH, 0ULL, 0U, NULL, NULL, NULL));
    ASSERT_EQ(req.op, BF_OP_FLUSH);

    /* Invalid arguments */
    ASSERT_EQ(bf_request_init(NULL, BF_OP_READ, 0, 1, dummy_buf, NULL, NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_request_init(&req, (bf_op_type_t)99, 0, 1, dummy_buf, NULL, NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_request_init(&req, BF_OP_READ, 0, 1, NULL, NULL, NULL), BF_ERR_INVALID_ARG);
    ASSERT_EQ(bf_request_init(&req, BF_OP_READ, 0, 0, dummy_buf, NULL, NULL), BF_ERR_INVALID_ARG);

    /* Reset */
    req.id = 42ULL;
    req.state = BF_REQ_STATE_COMPLETED;
    req.submit_time_ns = 1000ULL;
    req.complete_time_ns = 5000ULL;
    ASSERT_EQ(bf_request_get_latency_ns(&req), 4000ULL);

    bf_request_reset(&req);
    ASSERT_EQ(req.id, 0ULL);
    ASSERT_EQ(req.state, BF_REQ_STATE_INIT);
    ASSERT_EQ(req.submit_time_ns, 0ULL);
    ASSERT_EQ(req.complete_time_ns, 0ULL);
}

static void test_request_queue_fifo(void)
{
    bf_request_queue_t *q = NULL;
    ASSERT_OK(bf_request_queue_create(8U, &q));
    ASSERT_NOT_NULL(q);

    ASSERT_EQ(bf_request_queue_capacity(q), 8U);
    ASSERT_EQ(bf_request_queue_size(q), 0U);
    ASSERT_TRUE(bf_request_queue_is_empty(q));
    ASSERT_FALSE(bf_request_queue_is_full(q));

    bf_request_t req1, req2, req3;
    ASSERT_OK(bf_request_init(&req1, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&req2, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&req3, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));

    ASSERT_OK(bf_request_queue_enqueue(q, &req1));
    ASSERT_OK(bf_request_queue_enqueue(q, &req2));
    ASSERT_OK(bf_request_queue_enqueue(q, &req3));

    ASSERT_EQ(bf_request_queue_size(q), 3U);
    ASSERT_FALSE(bf_request_queue_is_empty(q));

    /* Peek front */
    bf_request_t *peeked = NULL;
    ASSERT_OK(bf_request_queue_peek(q, &peeked));
    ASSERT_EQ(peeked, &req1);

    /* Dequeue in FIFO order */
    bf_request_t *out = NULL;
    ASSERT_OK(bf_request_queue_dequeue(q, &out));
    ASSERT_EQ(out, &req1);

    ASSERT_OK(bf_request_queue_dequeue(q, &out));
    ASSERT_EQ(out, &req2);

    ASSERT_OK(bf_request_queue_dequeue(q, &out));
    ASSERT_EQ(out, &req3);

    ASSERT_TRUE(bf_request_queue_is_empty(q));
    ASSERT_EQ(bf_request_queue_dequeue(q, &out), BF_ERR_NOT_FOUND);

    bf_request_queue_destroy(q);
}

static void test_request_queue_backpressure(void)
{
    bf_request_queue_t *q = NULL;
    ASSERT_OK(bf_request_queue_create(4U, &q));

    bf_request_t r[5];
    for (size_t i = 0; i < 5; ++i) {
        ASSERT_OK(bf_request_init(&r[i], BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    }

    /* Fill to capacity */
    ASSERT_OK(bf_request_queue_enqueue(q, &r[0]));
    ASSERT_OK(bf_request_queue_enqueue(q, &r[1]));
    ASSERT_OK(bf_request_queue_enqueue(q, &r[2]));
    ASSERT_OK(bf_request_queue_enqueue(q, &r[3]));

    ASSERT_TRUE(bf_request_queue_is_full(q));

    /* 5th enqueue must encounter backpressure */
    ASSERT_EQ(bf_request_queue_enqueue(q, &r[4]), BF_ERR_BUSY);

    /* Dequeue one */
    bf_request_t *out = NULL;
    ASSERT_OK(bf_request_queue_dequeue(q, &out));
    ASSERT_EQ(out, &r[0]);
    ASSERT_FALSE(bf_request_queue_is_full(q));

    /* Enqueue 5th now succeeds */
    ASSERT_OK(bf_request_queue_enqueue(q, &r[4]));
    ASSERT_TRUE(bf_request_queue_is_full(q));

    bf_request_queue_destroy(q);
}

typedef struct cb_context {
    uint32_t call_count;
    uint64_t last_req_id;
} cb_context_t;

static void test_callback_fn(bf_request_t *req, void *user_data)
{
    cb_context_t *ctx = (cb_context_t *)user_data;
    if (ctx != NULL) {
        ctx->call_count++;
        ctx->last_req_id = req->id;
    }
}

static void test_engine_end_to_end(void)
{
    cleanup_engine_file();

    bf_block_device_t *dev = NULL;
    const uint64_t size_bytes = 64ULL * 1024ULL;
    const uint32_t block_size = 4096U;

    ASSERT_OK(bf_file_device_open(TEST_ENGINE_IMG,
                                  size_bytes,
                                  block_size,
                                  BF_DEV_F_CREATE | BF_DEV_F_TRUNC,
                                  &dev));

    bf_engine_t *engine = NULL;
    ASSERT_OK(bf_engine_create(dev, 16U, &engine));
    ASSERT_NOT_NULL(engine);

    void *wbuf = NULL;
    void *rbuf = NULL;
    ASSERT_EQ(posix_memalign(&wbuf, block_size, block_size * 2U), 0);
    ASSERT_EQ(posix_memalign(&rbuf, block_size, block_size * 2U), 0);

    memset(wbuf, 0x5A, block_size * 2U);
    memset(rbuf, 0, block_size * 2U);

    cb_context_t cb_ctx = { .call_count = 0, .last_req_id = 0 };

    /* 1. Submit write request */
    bf_request_t w_req;
    ASSERT_OK(bf_request_init(&w_req, BF_OP_WRITE, 4ULL, 2U, wbuf, test_callback_fn, &cb_ctx));
    ASSERT_OK(bf_engine_submit(engine, &w_req));
    ASSERT_EQ(w_req.state, BF_REQ_STATE_QUEUED);
    ASSERT_EQ(w_req.id, 1ULL);
    ASSERT_EQ(bf_engine_get_pending_count(engine), 1U);

    /* Process write */
    uint32_t processed = 0U;
    ASSERT_OK(bf_engine_process(engine, 0U, &processed));
    ASSERT_EQ(processed, 1U);
    ASSERT_EQ(w_req.state, BF_REQ_STATE_COMPLETED);
    ASSERT_OK(w_req.status);
    ASSERT_EQ(cb_ctx.call_count, 1U);
    ASSERT_EQ(cb_ctx.last_req_id, 1ULL);
    ASSERT_TRUE(w_req.complete_time_ns >= w_req.submit_time_ns);

    /* Reap write completion */
    bf_request_t *reaped = NULL;
    ASSERT_OK(bf_engine_reap(engine, &reaped));
    ASSERT_EQ(reaped, &w_req);
    ASSERT_EQ(bf_engine_get_completed_count(engine), 0U);

    /* 2. Submit read request */
    bf_request_t r_req;
    ASSERT_OK(bf_request_init(&r_req, BF_OP_READ, 4ULL, 2U, rbuf, test_callback_fn, &cb_ctx));
    ASSERT_OK(bf_engine_submit(engine, &r_req));
    ASSERT_EQ(r_req.id, 2ULL);

    ASSERT_OK(bf_engine_process(engine, 1U, &processed));
    ASSERT_EQ(processed, 1U);
    ASSERT_EQ(r_req.state, BF_REQ_STATE_COMPLETED);
    ASSERT_OK(r_req.status);
    ASSERT_EQ(cb_ctx.call_count, 2U);
    ASSERT_EQ(memcmp(rbuf, wbuf, block_size * 2U), 0);

    ASSERT_OK(bf_engine_reap(engine, &reaped));
    ASSERT_EQ(reaped, &r_req);

    /* 3. Flush request */
    bf_request_t f_req;
    ASSERT_OK(bf_request_init(&f_req, BF_OP_FLUSH, 0ULL, 0U, NULL, NULL, NULL));
    ASSERT_OK(bf_engine_submit(engine, &f_req));
    ASSERT_OK(bf_engine_process(engine, 0U, &processed));
    ASSERT_EQ(f_req.state, BF_REQ_STATE_COMPLETED);

    bf_engine_destroy(engine);
    bf_dev_destroy(dev);
    free(wbuf);
    free(rbuf);
    cleanup_engine_file();
}

static void test_engine_cancellation(void)
{
    cleanup_engine_file();

    bf_block_device_t *dev = NULL;
    ASSERT_OK(bf_file_device_open(TEST_ENGINE_IMG, 64ULL * 1024ULL, 4096U, BF_DEV_F_CREATE | BF_DEV_F_TRUNC, &dev));

    bf_engine_t *engine = NULL;
    ASSERT_OK(bf_engine_create(dev, 8U, &engine));

    bf_request_t r1, r2, r3;
    ASSERT_OK(bf_request_init(&r1, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&r2, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));
    ASSERT_OK(bf_request_init(&r3, BF_OP_FLUSH, 0, 0, NULL, NULL, NULL));

    ASSERT_OK(bf_engine_submit(engine, &r1));
    ASSERT_OK(bf_engine_submit(engine, &r2));
    ASSERT_OK(bf_engine_submit(engine, &r3));
    ASSERT_EQ(bf_engine_get_pending_count(engine), 3U);

    uint32_t canceled = 0U;
    ASSERT_OK(bf_engine_cancel_all(engine, &canceled));
    ASSERT_EQ(canceled, 3U);
    ASSERT_EQ(bf_engine_get_pending_count(engine), 0U);
    ASSERT_EQ(bf_engine_get_completed_count(engine), 3U);

    ASSERT_EQ(r1.state, BF_REQ_STATE_CANCELED);
    ASSERT_EQ(r2.state, BF_REQ_STATE_CANCELED);
    ASSERT_EQ(r3.state, BF_REQ_STATE_CANCELED);

    bf_engine_destroy(engine);
    bf_dev_destroy(dev);
    cleanup_engine_file();
}

int main(void)
{
    TEST_SUITE_INIT("Request Engine Tests");

    RUN_TEST(test_request_primitives);
    RUN_TEST(test_request_queue_fifo);
    RUN_TEST(test_request_queue_backpressure);
    RUN_TEST(test_engine_end_to_end);
    RUN_TEST(test_engine_cancellation);

    TEST_SUITE_SUMMARY();
}
