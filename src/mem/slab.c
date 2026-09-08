/**
 * @file slab.c
 * @brief Implementation of fixed-size object slab allocator.
 */

#include "blockforge/slab.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== */
/* Internal Slab Structures                                                   */
/* ========================================================================== */

typedef struct bf_slab {
    uint8_t             *memory;       /**< Contiguous chunk of aligned memory */
    size_t               in_use;       /**< Count of currently allocated objects in this slab */
    uint32_t            *free_stack;   /**< Free slot indices */
    size_t               free_top;     /**< Free stack head pointer */
    uint8_t             *alloc_bitmap; /**< Bitmap detecting double-frees within this slab */
    struct bf_slab      *prev;         /**< Previous slab in doubly-linked list */
    struct bf_slab      *next;         /**< Next slab in doubly-linked list */
} bf_slab_t;

struct bf_slab_cache {
    char                 name[32];
    size_t               obj_size;
    size_t               alignment;
    size_t               slot_size;     /**< Object size rounded up to alignment */
    size_t               objs_per_slab;
    bf_obj_ctor_fn       ctor;
    bf_obj_dtor_fn       dtor;
    void                *user_data;

    bf_slab_t           *slabs_empty;   /**< Slabs with in_use == 0 */
    bf_slab_t           *slabs_partial; /**< Slabs with 0 < in_use < objs_per_slab */
    bf_slab_t           *slabs_full;    /**< Slabs with in_use == objs_per_slab */

    size_t               empty_count;   /**< Number of currently cached empty slabs */
    size_t               max_empty;     /**< Maximum empty slabs retained before reaping */

    pthread_mutex_t      lock;          /**< Cache-wide synchronization lock */
    bf_slab_stats_t      stats;         /**< Metrics */
};

/* ========================================================================== */
/* List Helper Functions                                                      */
/* ========================================================================== */

static void slab_list_add(bf_slab_t **head, bf_slab_t *slab)
{
    slab->prev = NULL;
    slab->next = *head;
    if (*head != NULL) {
        (*head)->prev = slab;
    }
    *head = slab;
}

static void slab_list_remove(bf_slab_t **head, bf_slab_t *slab)
{
    if (slab->prev != NULL) {
        slab->prev->next = slab->next;
    } else {
        *head = slab->next;
    }

    if (slab->next != NULL) {
        slab->next->prev = slab->prev;
    }

    slab->prev = NULL;
    slab->next = NULL;
}

/* ========================================================================== */
/* Slab Allocation & Teardown Helpers                                         */
/* ========================================================================== */

static bf_slab_t *slab_create(bf_slab_cache_t *cache)
{
    bf_slab_t *slab = (bf_slab_t *)calloc(1, sizeof(bf_slab_t));
    if (slab == NULL) {
        return NULL;
    }

    size_t total_bytes = cache->objs_per_slab * cache->slot_size;
    int ret = posix_memalign((void **)&slab->memory, cache->alignment, total_bytes);
    if (ret != 0 || slab->memory == NULL) {
        free(slab);
        return NULL;
    }

    memset(slab->memory, 0, total_bytes);

    slab->free_stack = (uint32_t *)malloc(cache->objs_per_slab * sizeof(uint32_t));
    if (slab->free_stack == NULL) {
        free(slab->memory);
        free(slab);
        return NULL;
    }

    for (size_t i = 0; i < cache->objs_per_slab; ++i) {
        slab->free_stack[i] = (uint32_t)i;
    }
    slab->free_top = cache->objs_per_slab;

    size_t bitmap_bytes = (cache->objs_per_slab + 7) / 8;
    slab->alloc_bitmap = (uint8_t *)calloc(bitmap_bytes, sizeof(uint8_t));
    if (slab->alloc_bitmap == NULL) {
        free(slab->free_stack);
        free(slab->memory);
        free(slab);
        return NULL;
    }

    /* Run constructor on all slots if provided */
    if (cache->ctor != NULL) {
        for (size_t i = 0; i < cache->objs_per_slab; ++i) {
            void *obj = (void *)(slab->memory + i * cache->slot_size);
            cache->ctor(obj, cache->user_data);
        }
    }

    cache->stats.total_slabs++;
    cache->stats.total_objects += cache->objs_per_slab;

    return slab;
}

static void slab_destroy(bf_slab_cache_t *cache, bf_slab_t *slab)
{
    if (slab == NULL) {
        return;
    }

    /* Run destructor on all slots if provided */
    if (cache->dtor != NULL) {
        for (size_t i = 0; i < cache->objs_per_slab; ++i) {
            void *obj = (void *)(slab->memory + i * cache->slot_size);
            cache->dtor(obj, cache->user_data);
        }
    }

    cache->stats.total_slabs--;
    cache->stats.total_objects -= cache->objs_per_slab;

    free(slab->alloc_bitmap);
    free(slab->free_stack);
    free(slab->memory);
    free(slab);
}

/* ========================================================================== */
/* Public API Implementation                                                  */
/* ========================================================================== */

bf_status_t bf_slab_cache_create(const char *name,
                                 size_t obj_size,
                                 size_t alignment,
                                 size_t objs_per_slab,
                                 bf_obj_ctor_fn ctor,
                                 bf_obj_dtor_fn dtor,
                                 void *user_data,
                                 bf_slab_cache_t **out_cache)
{
    if (out_cache == NULL || obj_size == 0) {
        return BF_ERR_INVALID_ARG;
    }

    if (alignment == 0) {
        alignment = BF_CACHE_LINE_SIZE;
    }

    if (!BF_IS_POWER_OF_TWO(alignment) || alignment < sizeof(void *)) {
        return BF_ERR_INVALID_ARG;
    }

    if (objs_per_slab == 0) {
        objs_per_slab = 64;
    }

    bf_slab_cache_t *cache = (bf_slab_cache_t *)calloc(1, sizeof(bf_slab_cache_t));
    if (cache == NULL) {
        return BF_ERR_NO_MEM;
    }

    if (name != NULL) {
        strncpy(cache->name, name, sizeof(cache->name) - 1);
    } else {
        strncpy(cache->name, "anonymous_slab", sizeof(cache->name) - 1);
    }

    cache->obj_size = obj_size;
    cache->alignment = alignment;
    cache->slot_size = BF_ALIGN_UP(obj_size, alignment);
    cache->objs_per_slab = objs_per_slab;
    cache->ctor = ctor;
    cache->dtor = dtor;
    cache->user_data = user_data;
    cache->max_empty = 2; /* Cache up to 2 empty slabs before returning to OS */

    if (pthread_mutex_init(&cache->lock, NULL) != 0) {
        free(cache);
        return BF_ERR_INTERNAL;
    }

    /* Preallocate 1 initial slab */
    bf_slab_t *init_slab = slab_create(cache);
    if (init_slab == NULL) {
        pthread_mutex_destroy(&cache->lock);
        free(cache);
        return BF_ERR_NO_MEM;
    }

    slab_list_add(&cache->slabs_empty, init_slab);
    cache->empty_count = 1;

    *out_cache = cache;
    return BF_STATUS_OK;
}

void *bf_slab_alloc(bf_slab_cache_t *cache)
{
    if (cache == NULL) {
        return NULL;
    }

    pthread_mutex_lock(&cache->lock);

    bf_slab_t *slab = cache->slabs_partial;
    if (slab == NULL) {
        /* Check empty slabs */
        slab = cache->slabs_empty;
        if (slab != NULL) {
            slab_list_remove(&cache->slabs_empty, slab);
            cache->empty_count--;
            slab_list_add(&cache->slabs_partial, slab);
        } else {
            /* Slabs exhausted, dynamically allocate a new slab chunk */
            slab = slab_create(cache);
            if (slab == NULL) {
                pthread_mutex_unlock(&cache->lock);
                return NULL;
            }
            slab_list_add(&cache->slabs_partial, slab);
        }
    }

    /* Pop a free slot index from the slab */
    uint32_t slot = slab->free_stack[--slab->free_top];

    /* Mark slot in allocation bitmap */
    size_t byte_idx = (size_t)(slot / 8);
    uint8_t bit_mask = (uint8_t)(1u << (slot % 8));
    slab->alloc_bitmap[byte_idx] = (uint8_t)(slab->alloc_bitmap[byte_idx] | bit_mask);

    slab->in_use++;

    /* If slab became full, transition from slabs_partial to slabs_full */
    if (slab->in_use == cache->objs_per_slab) {
        slab_list_remove(&cache->slabs_partial, slab);
        slab_list_add(&cache->slabs_full, slab);
    }

    /* Update metrics */
    cache->stats.active_objects++;
    if (cache->stats.active_objects > cache->stats.peak_objects) {
        cache->stats.peak_objects = cache->stats.active_objects;
    }
    cache->stats.total_alloc_ops++;

    pthread_mutex_unlock(&cache->lock);

    return (void *)(slab->memory + ((size_t)slot * cache->slot_size));
}

bf_status_t bf_slab_free(bf_slab_cache_t *cache, void *obj)
{
    if (cache == NULL || obj == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    uintptr_t p = (uintptr_t)obj;
    size_t slab_bytes = cache->objs_per_slab * cache->slot_size;

    pthread_mutex_lock(&cache->lock);

    /* Locate the slab that owns this object address.
     * Check partial first (most likely for hot objects), then full. */
    bf_slab_t *target_slab = NULL;
    bool is_from_full = false;

    for (bf_slab_t *s = cache->slabs_partial; s != NULL; s = s->next) {
        uintptr_t base = (uintptr_t)s->memory;
        if (p >= base && p < (base + slab_bytes)) {
            target_slab = s;
            is_from_full = false;
            break;
        }
    }

    if (target_slab == NULL) {
        for (bf_slab_t *s = cache->slabs_full; s != NULL; s = s->next) {
            uintptr_t base = (uintptr_t)s->memory;
            if (p >= base && p < (base + slab_bytes)) {
                target_slab = s;
                is_from_full = true;
                break;
            }
        }
    }

    if (target_slab == NULL) {
        pthread_mutex_unlock(&cache->lock);
        return BF_ERR_INVALID_ARG; /* Pointer not found in this cache */
    }

    /* Verify slot alignment */
    uintptr_t offset = p - (uintptr_t)target_slab->memory;
    if ((offset % cache->slot_size) != 0) {
        pthread_mutex_unlock(&cache->lock);
        return BF_ERR_INVALID_ARG;
    }

    uint32_t slot = (uint32_t)(offset / cache->slot_size);

    /* Verify double-free */
    size_t byte_idx = (size_t)(slot / 8);
    uint8_t bit_mask = (uint8_t)(1u << (slot % 8));
    if ((target_slab->alloc_bitmap[byte_idx] & bit_mask) == 0) {
        pthread_mutex_unlock(&cache->lock);
        return BF_ERR_INVALID_ARG; /* Double-free or not allocated */
    }

    /* Clear allocation bit */
    target_slab->alloc_bitmap[byte_idx] = (uint8_t)(target_slab->alloc_bitmap[byte_idx] & (uint8_t)~bit_mask);

    /* Return slot to slab free stack */
    target_slab->free_stack[target_slab->free_top++] = slot;
    target_slab->in_use--;

    /* Handle slab list transitions */
    if (is_from_full) {
        /* Transitioned from full -> partial */
        slab_list_remove(&cache->slabs_full, target_slab);
        slab_list_add(&cache->slabs_partial, target_slab);
    }

    if (target_slab->in_use == 0) {
        /* Transitioned to completely empty */
        slab_list_remove(&cache->slabs_partial, target_slab);
        if (cache->empty_count < cache->max_empty) {
            slab_list_add(&cache->slabs_empty, target_slab);
            cache->empty_count++;
        } else {
            /* Excess empty slab above watermark: reclaim memory back to OS */
            slab_destroy(cache, target_slab);
        }
    }

    /* Update metrics */
    cache->stats.active_objects--;
    cache->stats.total_free_ops++;

    pthread_mutex_unlock(&cache->lock);

    return BF_STATUS_OK;
}

bf_status_t bf_slab_cache_get_stats(const bf_slab_cache_t *cache,
                                    bf_slab_stats_t *out_stats)
{
    if (cache == NULL || out_stats == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock((pthread_mutex_t *)&cache->lock);
    *out_stats = cache->stats;
    pthread_mutex_unlock((pthread_mutex_t *)&cache->lock);

    return BF_STATUS_OK;
}

size_t bf_slab_cache_active_count(const bf_slab_cache_t *cache)
{
    if (cache == NULL) {
        return 0;
    }

    pthread_mutex_lock((pthread_mutex_t *)&cache->lock);
    size_t count = cache->stats.active_objects;
    pthread_mutex_unlock((pthread_mutex_t *)&cache->lock);

    return count;
}

void bf_slab_cache_destroy(bf_slab_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }

    pthread_mutex_lock(&cache->lock);

    /* Destroy all full slabs */
    bf_slab_t *curr = cache->slabs_full;
    while (curr != NULL) {
        bf_slab_t *next = curr->next;
        slab_destroy(cache, curr);
        curr = next;
    }

    /* Destroy all partial slabs */
    curr = cache->slabs_partial;
    while (curr != NULL) {
        bf_slab_t *next = curr->next;
        slab_destroy(cache, curr);
        curr = next;
    }

    /* Destroy all empty slabs */
    curr = cache->slabs_empty;
    while (curr != NULL) {
        bf_slab_t *next = curr->next;
        slab_destroy(cache, curr);
        curr = next;
    }

    pthread_mutex_unlock(&cache->lock);
    pthread_mutex_destroy(&cache->lock);

    free(cache);
}
