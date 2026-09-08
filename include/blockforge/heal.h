/**
 * @file heal.h
 * @brief WAL-driven self-healing engine for repairing corrupted storage blocks.
 */

#ifndef BLOCKFORGE_HEAL_H
#define BLOCKFORGE_HEAL_H

#include "blockforge/core.h"
#include "blockforge/integrity.h"
#include "blockforge/wal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bf_wal_healer bf_wal_healer_t;

/**
 * @brief Initializes a WAL-based self-healing lookup engine for a given WAL path.
 *
 * @param wal_path Path to the WAL journal.
 * @param[out] out_healer Output pointer receiving newly allocated healer context.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_wal_healer_create(const char *wal_path, bf_wal_healer_t **out_healer);

/**
 * @brief Implementation of bf_heal_fn: searches the WAL for the latest committed version of lba.
 *
 * @param lba Target Logical Block Address to heal.
 * @param out_buf 4096-byte aligned output buffer receiving clean data.
 * @param user_ctx Pointer to bf_wal_healer_t instance.
 * @return BF_STATUS_OK if block was found and verified clean in WAL, or BF_ERR_NOT_FOUND.
 */
bf_status_t bf_wal_heal_lookup(uint64_t lba, void *out_buf, void *user_ctx);

/**
 * @brief Destroys the healer context and frees resources.
 */
void bf_wal_healer_destroy(bf_wal_healer_t *healer);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_HEAL_H */
