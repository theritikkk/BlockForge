/**
 * @file crc32.c
 * @brief Implementation of IEEE 802.3 CRC32 and Castagnoli CRC32C checksums.
 */

#include "blockforge/crc32.h"

#include <pthread.h>

#define CRC32_IEEE_POLY 0xEDB88320U
#define CRC32_CAST_POLY 0x82F63B78U

static uint32_t s_crc32_table[256];
static uint32_t s_crc32c_table[256];
static pthread_once_t s_crc_once = PTHREAD_ONCE_INIT;

static void crc_init_tables(void)
{
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c_ieee = i;
        uint32_t c_cast = i;
        for (int j = 0; j < 8; ++j) {
            c_ieee = (c_ieee & 1U) ? (CRC32_IEEE_POLY ^ (c_ieee >> 1)) : (c_ieee >> 1);
            c_cast = (c_cast & 1U) ? (CRC32_CAST_POLY ^ (c_cast >> 1)) : (c_cast >> 1);
        }
        s_crc32_table[i] = c_ieee;
        s_crc32c_table[i] = c_cast;
    }
}

uint32_t bf_crc32_update(uint32_t crc, const void *buf, size_t len)
{
    pthread_once(&s_crc_once, crc_init_tables);

    if (buf == NULL || len == 0) {
        return crc;
    }

    const uint8_t *p = (const uint8_t *)buf;
    uint32_t c = ~crc;

    for (size_t i = 0; i < len; ++i) {
        c = s_crc32_table[(c ^ p[i]) & 0xFFU] ^ (c >> 8);
    }

    return ~c;
}

uint32_t bf_crc32(const void *buf, size_t len)
{
    return bf_crc32_update(0U, buf, len);
}

uint32_t bf_crc32c_update(uint32_t crc, const void *buf, size_t len)
{
    pthread_once(&s_crc_once, crc_init_tables);

    if (buf == NULL || len == 0) {
        return crc;
    }

    const uint8_t *p = (const uint8_t *)buf;
    uint32_t c = ~crc;

    for (size_t i = 0; i < len; ++i) {
        c = s_crc32c_table[(c ^ p[i]) & 0xFFU] ^ (c >> 8);
    }

    return ~c;
}

uint32_t bf_crc32c(const void *buf, size_t len)
{
    return bf_crc32c_update(0U, buf, len);
}
