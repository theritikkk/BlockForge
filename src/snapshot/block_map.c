/**
 * @file block_map.c
 * @brief Two-level hierarchical block mapping (Radix page table) and Change Block Tracking.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/snapshot.h"
#include "snapshot_internal.h"

bool bf_is_buffer_all_zero(const uint8_t *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return true;
    }

    /* Fast 64-bit word scan */
    size_t words = len / sizeof(uint64_t);
    const uint64_t *w = (const uint64_t *)(const void *)buf;
    for (size_t i = 0; i < words; i++) {
        if (w[i] != 0ULL) {
            return false;
        }
    }

    /* Remaining trailing bytes */
    for (size_t i = words * sizeof(uint64_t); i < len; i++) {
        if (buf[i] != 0U) {
            return false;
        }
    }

    return true;
}

bf_status_t bf_block_map_create(uint64_t virtual_blocks, bf_block_map_t **out_map)
{
    if (out_map == NULL || virtual_blocks == 0) {
        return BF_ERR_INVALID_ARG;
    }

    bf_block_map_t *map = (bf_block_map_t *)calloc(1, sizeof(bf_block_map_t));
    if (map == NULL) {
        return BF_ERR_NO_MEM;
    }

    size_t l1_entries = (size_t)((virtual_blocks + (uint64_t)BF_BLOCK_MAP_L2_SIZE - 1ULL) /
                                 (uint64_t)BF_BLOCK_MAP_L2_SIZE);
    map->l1_table = (uint64_t **)calloc(l1_entries, sizeof(uint64_t *));
    if (map->l1_table == NULL) {
        free(map);
        return BF_ERR_NO_MEM;
    }

    map->virtual_blocks = virtual_blocks;
    map->l1_entries = l1_entries;
    map->mapped_count = 0;

    *out_map = map;
    return BF_STATUS_OK;
}

bf_status_t bf_block_map_lookup(const bf_block_map_t *map, uint64_t lba, uint64_t *out_phys_block)
{
    if (map == NULL || out_phys_block == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (lba >= map->virtual_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    size_t l1_idx = (size_t)(lba / (uint64_t)BF_BLOCK_MAP_L2_SIZE);
    size_t l2_idx = (size_t)(lba % (uint64_t)BF_BLOCK_MAP_L2_SIZE);

    if (map->l1_table[l1_idx] == NULL) {
        *out_phys_block = BF_BLOCK_UNMAPPED;
        return BF_STATUS_OK;
    }

    *out_phys_block = map->l1_table[l1_idx][l2_idx];
    return BF_STATUS_OK;
}

bf_status_t bf_block_map_set(bf_block_map_t *map, uint64_t lba, uint64_t phys_block)
{
    if (map == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (lba >= map->virtual_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    size_t l1_idx = (size_t)(lba / (uint64_t)BF_BLOCK_MAP_L2_SIZE);
    size_t l2_idx = (size_t)(lba % (uint64_t)BF_BLOCK_MAP_L2_SIZE);

    if (map->l1_table[l1_idx] == NULL) {
        uint64_t *leaf = (uint64_t *)malloc(BF_BLOCK_MAP_L2_SIZE * sizeof(uint64_t));
        if (leaf == NULL) {
            return BF_ERR_NO_MEM;
        }
        for (size_t i = 0; i < BF_BLOCK_MAP_L2_SIZE; i++) {
            leaf[i] = BF_BLOCK_UNMAPPED;
        }
        map->l1_table[l1_idx] = leaf;
    }

    if (map->l1_table[l1_idx][l2_idx] == BF_BLOCK_UNMAPPED && phys_block != BF_BLOCK_UNMAPPED) {
        map->mapped_count++;
    } else if (map->l1_table[l1_idx][l2_idx] != BF_BLOCK_UNMAPPED &&
               phys_block == BF_BLOCK_UNMAPPED) {
        if (map->mapped_count > 0) {
            map->mapped_count--;
        }
    }

    map->l1_table[l1_idx][l2_idx] = phys_block;
    return BF_STATUS_OK;
}

bf_status_t bf_block_map_unmap(bf_block_map_t *map, uint64_t lba, uint64_t *out_old_phys)
{
    if (map == NULL || out_old_phys == NULL) {
        return BF_ERR_INVALID_ARG;
    }
    if (lba >= map->virtual_blocks) {
        return BF_ERR_OUT_OF_BOUNDS;
    }

    size_t l1_idx = (size_t)(lba / (uint64_t)BF_BLOCK_MAP_L2_SIZE);
    size_t l2_idx = (size_t)(lba % (uint64_t)BF_BLOCK_MAP_L2_SIZE);

    if (map->l1_table[l1_idx] == NULL) {
        *out_old_phys = BF_BLOCK_UNMAPPED;
        return BF_STATUS_OK;
    }

    uint64_t old = map->l1_table[l1_idx][l2_idx];
    if (old != BF_BLOCK_UNMAPPED) {
        map->l1_table[l1_idx][l2_idx] = BF_BLOCK_UNMAPPED;
        if (map->mapped_count > 0) {
            map->mapped_count--;
        }
    }

    *out_old_phys = old;
    return BF_STATUS_OK;
}

bf_status_t bf_block_map_clone(const bf_block_map_t *src, bf_block_map_t **out_dst)
{
    if (src == NULL || out_dst == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_block_map_t *dst = NULL;
    bf_status_t st = bf_block_map_create(src->virtual_blocks, &dst);
    if (st != BF_STATUS_OK) {
        return st;
    }

    for (size_t i = 0; i < src->l1_entries; i++) {
        if (src->l1_table[i] != NULL) {
            uint64_t *leaf = (uint64_t *)malloc(BF_BLOCK_MAP_L2_SIZE * sizeof(uint64_t));
            if (leaf == NULL) {
                bf_block_map_destroy(dst, NULL);
                return BF_ERR_NO_MEM;
            }
            memcpy(leaf, src->l1_table[i], BF_BLOCK_MAP_L2_SIZE * sizeof(uint64_t));
            dst->l1_table[i] = leaf;
        }
    }

    dst->mapped_count = src->mapped_count;
    *out_dst = dst;
    return BF_STATUS_OK;
}

void bf_block_map_destroy(bf_block_map_t *map, bf_storage_pool_t *pool_to_deref)
{
    if (map == NULL) {
        return;
    }

    for (size_t i = 0; i < map->l1_entries; i++) {
        uint64_t *leaf = map->l1_table[i];
        if (leaf != NULL) {
            if (pool_to_deref != NULL) {
                for (size_t j = 0; j < BF_BLOCK_MAP_L2_SIZE; j++) {
                    uint64_t phys = leaf[j];
                    if (phys != BF_BLOCK_UNMAPPED) {
                        (void)bf_pool_free_block(pool_to_deref, phys);
                    }
                }
            }
            free(leaf);
        }
    }

    free(map->l1_table);
    free(map);
}
