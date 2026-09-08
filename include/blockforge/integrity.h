/**
 * @file integrity.h
 * @brief Block-level data integrity tags, bit-rot detection, and self-healing interface.
 */

#ifndef BLOCKFORGE_INTEGRITY_H
#define BLOCKFORGE_INTEGRITY_H

#include "blockforge/block_device.h"
#include "blockforge/core.h"
#include "blockforge/crc32.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BF_INTEGRITY_MAGIC 0x494E544754414731ULL /* "INTGTAG1" in ASCII */

#define BF_TAG_F_VALID     (1U << 0)
#define BF_TAG_F_HEALED    (1U << 1)
#define BF_TAG_F_CORRUPTED (1U << 2)

/**
 * @brief 64-byte block integrity tag stored per 4096-byte data block.
 */
typedef struct bf_integrity_tag {
    uint64_t magic;              /**< BF_INTEGRITY_MAGIC */
    uint32_t payload_crc32c;     /**< Castagnoli CRC32C over block data */
    uint32_t tag_crc32;          /**< CRC32 of this tag struct (with tag_crc32 = 0) */
    uint64_t lba;                /**< Target Logical Block Address (guards against misdirected writes) */
    uint64_t generation;         /**< Monotonically increasing write generation counter */
    uint64_t timestamp_ns;       /**< Monotonic timestamp at write time */
    uint32_t flags;              /**< BF_TAG_F_* */
    uint8_t  reserved[20];       /**< Padded to exactly 64 bytes */
} BF_PACKED bf_integrity_tag_t;

_Static_assert(sizeof(bf_integrity_tag_t) == 64, "bf_integrity_tag_t must be exactly 64 bytes");

typedef bf_status_t (*bf_heal_fn)(uint64_t lba, void *out_buf, void *user_ctx);

typedef struct bf_integrity_stats {
    uint64_t reads_verified;
    uint64_t checksum_passes;
    uint64_t bit_rot_detected;
    uint64_t misdirected_writes;
    uint64_t stale_reads;
    uint64_t blocks_healed;
    uint64_t unrecoverable_reads;
} bf_integrity_stats_t;

/**
 * @brief Computes self-checksum for an integrity tag.
 */
uint32_t bf_integrity_compute_tag_crc(const bf_integrity_tag_t *tag);

/**
 * @brief Creates an integrity-checking block device wrapping a data device.
 *
 * @param data_dev Underlying block device storing 4096-byte data payloads.
 * @param meta_path Path to file storing companion 64-byte integrity tags.
 * @param[out] out_dev Output pointer receiving newly allocated integrity device.
 * @return BF_STATUS_OK on success, or error status code.
 */
BF_WARN_UNUSED
bf_status_t bf_integrity_device_create(bf_block_device_t *data_dev,
                                       const char *meta_path,
                                       bf_block_device_t **out_dev);

/**
 * @brief Registers an automatic self-healing callback for recovering corrupted blocks.
 */
bf_status_t bf_integrity_device_set_healer(bf_block_device_t *dev,
                                           bf_heal_fn heal_fn,
                                           void *user_ctx);

/**
 * @brief Retrieves runtime integrity statistics.
 */
bf_status_t bf_integrity_device_get_stats(const bf_block_device_t *dev,
                                          bf_integrity_stats_t *out_stats);

/**
 * @brief Unwraps the integrity device, destroying the wrapper while keeping the underlying device open.
 */
bf_status_t bf_integrity_device_unwrap(bf_block_device_t *dev,
                                       bf_block_device_t **out_underlying);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_INTEGRITY_H */
