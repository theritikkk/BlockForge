/**
 * @file request_queue.c
 * @brief Circular ring buffer request queue implementation with power-of-two capacity.
 */

#include <stdlib.h>
#include <string.h>

#include "blockforge/request_queue.h"

struct bf_request_queue {
    bf_request_t **entries;
    uint32_t       capacity;
    uint32_t       mask;
    uint32_t       head;
    uint32_t       tail;
    uint32_t       count;
};

bf_status_t bf_request_queue_create(uint32_t capacity, bf_request_queue_t **out_q)
{
    if (out_q == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    *out_q = NULL;

    if (capacity < 2U || !BF_IS_POWER_OF_TWO(capacity)) {
        return BF_ERR_INVALID_ARG;
    }

    bf_request_queue_t *q = (bf_request_queue_t *)calloc(1U, sizeof(bf_request_queue_t));
    if (q == NULL) {
        return BF_ERR_NO_MEM;
    }

    q->entries = (bf_request_t **)calloc(capacity, sizeof(bf_request_t *));
    if (q->entries == NULL) {
        free(q);
        return BF_ERR_NO_MEM;
    }

    q->capacity = capacity;
    q->mask     = capacity - 1U;
    q->head     = 0U;
    q->tail     = 0U;
    q->count    = 0U;

    *out_q = q;
    return BF_STATUS_OK;
}

bf_status_t bf_request_queue_enqueue(bf_request_queue_t *q, bf_request_t *req)
{
    if (q == NULL || req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (q->count >= q->capacity) {
        return BF_ERR_BUSY;
    }

    q->entries[q->tail & q->mask] = req;
    q->tail++;
    q->count++;

    return BF_STATUS_OK;
}

bf_status_t bf_request_queue_dequeue(bf_request_queue_t *q, bf_request_t **out_req)
{
    if (q == NULL || out_req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (q->count == 0U) {
        *out_req = NULL;
        return BF_ERR_NOT_FOUND;
    }

    *out_req = q->entries[q->head & q->mask];
    q->entries[q->head & q->mask] = NULL;
    q->head++;
    q->count--;

    return BF_STATUS_OK;
}

bf_status_t bf_request_queue_peek(const bf_request_queue_t *q, bf_request_t **out_req)
{
    if (q == NULL || out_req == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (q->count == 0U) {
        *out_req = NULL;
        return BF_ERR_NOT_FOUND;
    }

    *out_req = q->entries[q->head & q->mask];
    return BF_STATUS_OK;
}

uint32_t bf_request_queue_size(const bf_request_queue_t *q)
{
    return (q != NULL) ? q->count : 0U;
}

uint32_t bf_request_queue_capacity(const bf_request_queue_t *q)
{
    return (q != NULL) ? q->capacity : 0U;
}

bool bf_request_queue_is_empty(const bf_request_queue_t *q)
{
    return (q == NULL) || (q->count == 0U);
}

bool bf_request_queue_is_full(const bf_request_queue_t *q)
{
    return (q != NULL) && (q->count >= q->capacity);
}

void bf_request_queue_destroy(bf_request_queue_t *q)
{
    if (q == NULL) {
        return;
    }

    if (q->entries != NULL) {
        free(q->entries);
        q->entries = NULL;
    }

    free(q);
}
