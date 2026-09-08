/**
 * @file crc32.h
 * @brief Fast table-driven CRC32 (IEEE 802.3) and CRC32C (Castagnoli) checksums.
 */

#ifndef BLOCKFORGE_CRC32_H
#define BLOCKFORGE_CRC32_H

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Computes standard IEEE 802.3 CRC32 checksum over a buffer.
 *
 * @param buf Pointer to memory buffer.
 * @param len Length in bytes.
 * @return 32-bit computed checksum.
 */
uint32_t bf_crc32(const void *buf, size_t len);

/**
 * @brief Incrementally updates an IEEE 802.3 CRC32 checksum over a chunk.
 *
 * @param crc Running CRC value (pass 0 for first chunk).
 * @param buf Pointer to memory chunk.
 * @param len Length in bytes.
 * @return Updated 32-bit checksum.
 */
uint32_t bf_crc32_update(uint32_t crc, const void *buf, size_t len);

/**
 * @brief Computes Castagnoli CRC32C checksum (standard in Linux block layer and NVMe).
 *
 * @param buf Pointer to memory buffer.
 * @param len Length in bytes.
 * @return 32-bit computed checksum.
 */
uint32_t bf_crc32c(const void *buf, size_t len);

/**
 * @brief Incrementally updates a Castagnoli CRC32C checksum over a chunk.
 *
 * @param crc Running CRC value (pass 0 for first chunk).
 * @param buf Pointer to memory chunk.
 * @param len Length in bytes.
 * @return Updated 32-bit checksum.
 */
uint32_t bf_crc32c_update(uint32_t crc, const void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_CRC32_H */
