/**
 * @file slab.h
 * @brief High-performance object slab allocator inspired by the Linux kernel SLUB allocator.
 */

#ifndef BLOCKFORGE_SLAB_H
#define BLOCKFORGE_SLAB_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Slab Allocator Types & Callbacks                                           */
/* ========================================================================== */

/**
 * @brief Object constructor callback invoked when an object slot is initialized in a new slab.
 */
typedef void (*bf_obj_ctor_fn)(void *obj, void *user_data);

/**
 * @brief Object destructor callback invoked before an object slot is released with its slab.
 */
typedef void (*bf_obj_dtor_fn)(void *obj, void *user_data);

/**
 * @brief Real-time slab cache statistics.
 */
typedef struct bf_slab_stats {
    size_t   total_slabs;     /**< Total active slab pages currently allocated */
    size_t   total_objects;   /**< Total object capacity across all slabs */
    size_t   active_objects;  /**< Number of currently checked-out objects */
    size_t   peak_objects;    /**< Maximum concurrently allocated objects */
    uint64_t total_alloc_ops; /**< Cumulative allocation requests */
    uint64_t total_free_ops;  /**< Cumulative deallocation requests */
} bf_slab_stats_t;

/* Opaque slab cache handle */
typedef struct bf_slab_cache bf_slab_cache_t;

/* ========================================================================== */
/* Slab Cache Public API                                                      */
/* ========================================================================== */

/**
 * @brief Creates a new slab cache for fixed-size objects.
 *
 * Each slab chunk manages a contiguous block of memory housing `objs_per_slab`
 * slots, aligned and padded to prevent cache-line false sharing.
 *
 * @param name Diagnostic name for the slab cache (e.g., "bf_request_cache").
 * @param obj_size Raw size of the client object in bytes.
 * @param alignment Required alignment in bytes (must be power of two, or 0 for 64-byte cache line).
 * @param objs_per_slab Number of objects housed in each slab chunk (pass 0 for default 64).
 * @param ctor Optional constructor callback invoked on object slot creation.
 * @param dtor Optional destructor callback invoked on object slot release.
 * @param user_data Caller context passed to constructor/destructor callbacks.
 * @param[out] out_cache Pointer to receive created slab cache handle.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_slab_cache_create(const char *name,
                                 size_t obj_size,
                                 size_t alignment,
                                 size_t objs_per_slab,
                                 bf_obj_ctor_fn ctor,
                                 bf_obj_dtor_fn dtor,
                                 void *user_data,
                                 bf_slab_cache_t **out_cache);

/**
 * @brief Allocates a fixed-size object from the slab cache in O(1) time.
 *
 * Checks partial slabs first; if none exist, checks empty slabs; if none exist,
 * dynamically allocates a new slab chunk.
 *
 * @param cache Pointer to the slab cache.
 * @return Pointer to the allocated object, or NULL on memory exhaustion.
 */
BF_WARN_UNUSED
void *bf_slab_alloc(bf_slab_cache_t *cache);

/**
 * @brief Releases an allocated object back to its owning slab in O(1) time.
 *
 * Returns the object slot to the slab's free list and performs slab list
 * transitions (full -> partial, partial -> empty). If the count of empty
 * slabs exceeds the watermark, excess slabs are freed back to the OS.
 *
 * @param cache Pointer to the slab cache.
 * @param obj Pointer to object previously allocated via bf_slab_alloc.
 * @return BF_STATUS_OK on success,
 *         BF_ERR_INVALID_ARG if obj does not belong to cache or was double-freed.
 */
bf_status_t bf_slab_free(bf_slab_cache_t *cache, void *obj);

/**
 * @brief Retrieves real-time statistics from the slab cache.
 *
 * @param cache Pointer to the slab cache.
 * @param[out] out_stats Pointer to structure to populate with metrics.
 * @return BF_STATUS_OK on success, BF_ERR_INVALID_ARG if arguments are NULL.
 */
bf_status_t bf_slab_cache_get_stats(const bf_slab_cache_t *cache,
                                    bf_slab_stats_t *out_stats);

/**
 * @brief Returns the number of currently active (allocated) objects.
 *
 * @param cache Pointer to the slab cache.
 * @return Count of active objects.
 */
size_t bf_slab_cache_active_count(const bf_slab_cache_t *cache);

/**
 * @brief Destroys the slab cache, freeing all allocated slabs and metadata.
 *
 * @param cache Pointer to the slab cache to destroy. Safe to pass NULL.
 */
void bf_slab_cache_destroy(bf_slab_cache_t *cache);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_SLAB_H */
