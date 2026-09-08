/**
 * @file core.c
 * @brief Core engine initialization, lifecycle, and status mapping.
 */

#include "blockforge/core.h"
#include "blockforge/version.h"

static bool s_initialized = false;

const char *bf_version_string(void)
{
    return BLOCKFORGE_VERSION_STRING;
}

const char *bf_status_str(bf_status_t status)
{
    switch (status) {
    case BF_STATUS_OK:
        return "Success (BF_STATUS_OK)";
    case BF_ERR_IO:
        return "I/O error (BF_ERR_IO)";
    case BF_ERR_INVALID_ARG:
        return "Invalid argument (BF_ERR_INVALID_ARG)";
    case BF_ERR_NO_MEM:
        return "Out of memory (BF_ERR_NO_MEM)";
    case BF_ERR_OUT_OF_BOUNDS:
        return "Out of bounds access (BF_ERR_OUT_OF_BOUNDS)";
    case BF_ERR_ALIGNMENT:
        return "Alignment constraint violation (BF_ERR_ALIGNMENT)";
    case BF_ERR_NOT_FOUND:
        return "Resource not found (BF_ERR_NOT_FOUND)";
    case BF_ERR_CORRUPT:
        return "Data corruption detected (BF_ERR_CORRUPT)";
    case BF_ERR_BUSY:
        return "Resource busy / queue full (BF_ERR_BUSY)";
    case BF_ERR_UNSUPPORTED:
        return "Operation unsupported (BF_ERR_UNSUPPORTED)";
    case BF_ERR_DEVICE_CLOSED:
        return "Device is closed (BF_ERR_DEVICE_CLOSED)";
    case BF_ERR_INTERNAL:
        return "Internal engine error (BF_ERR_INTERNAL)";
    case BF_ERR_TIMEOUT:
        return "Operation timed out (BF_ERR_TIMEOUT)";
    default:
        return "Unknown error status";
    }
}

bf_status_t bf_init(void)
{
    if (s_initialized) {
        return BF_STATUS_OK;
    }

    s_initialized = true;
    return BF_STATUS_OK;
}

void bf_shutdown(void)
{
    s_initialized = false;
}
