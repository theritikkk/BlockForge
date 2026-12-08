/**
 * @file core.h
 * @brief Core types, error codes, alignment macros, and compiler attributes for BlockForge.
 */

#ifndef BLOCKFORGE_CORE_H
#define BLOCKFORGE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* Hardware & Block Geometry Constants                                        */
/* ========================================================================== */

/** Standard physical sector size on legacy block devices (512 bytes). */
#define BF_SECTOR_SIZE        512ULL

/** Standard Linux 4 KiB page and block size. */
#define BF_DEFAULT_BLOCK_SIZE 4096ULL

/** Standard x86_64 and ARM64 CPU L1 cache line size (64 bytes). */
#define BF_CACHE_LINE_SIZE    64ULL

/* ========================================================================== */
/* Compiler Attributes & Optimization Hints                                   */
/* ========================================================================== */

#if defined(__GNUC__) || defined(__clang__)
    #define BF_LIKELY(x)      __builtin_expect(!!(x), 1)
    #define BF_UNLIKELY(x)    __builtin_expect(!!(x), 0)
    #define BF_CACHE_ALIGNED  __attribute__((aligned(BF_CACHE_LINE_SIZE)))
    #define BF_PACKED         __attribute__((packed))
    #define BF_UNUSED         __attribute__((unused))
    #define BF_WARN_UNUSED    __attribute__((warn_unused_result))
#else
    #define BF_LIKELY(x)      (x)
    #define BF_UNLIKELY(x)    (x)
    #define BF_CACHE_ALIGNED
    #define BF_PACKED
    #define BF_UNUSED
    #define BF_WARN_UNUSED
#endif

/* ========================================================================== */
/* Alignment & Bit Arithmetic Macros                                         */
/* ========================================================================== */

/**
 * @brief Checks whether a value is an integer power of two.
 */
#define BF_IS_POWER_OF_TWO(x) \
    (((x) != 0ULL) && ((((uint64_t)(x)) & (((uint64_t)(x)) - 1ULL)) == 0ULL))

/**
 * @brief Aligns a value upwards to the next multiple of alignment.
 * @note Alignment MUST be a power of two.
 */
#define BF_ALIGN_UP(val, align) \
    ((((uint64_t)(val)) + ((uint64_t)(align) - 1ULL)) & ~((uint64_t)(align) - 1ULL))

/**
 * @brief Aligns a value downwards to the previous multiple of alignment.
 * @note Alignment MUST be a power of two.
 */
#define BF_ALIGN_DOWN(val, align) \
    (((uint64_t)(val)) & ~((uint64_t)(align) - 1ULL))

/**
 * @brief Checks if a pointer or integer is aligned to the given boundary.
 * @note Alignment MUST be a power of two.
 */
#define BF_IS_ALIGNED(val, align) \
    ((((uintptr_t)(val)) & ((uintptr_t)(align) - 1ULL)) == 0ULL)

/**
 * @brief Rounds up a size in bytes to the nearest CPU cache-line boundary (64 bytes).
 */
#define BF_PAD_TO_CACHE_LINE(size) \
    BF_ALIGN_UP((size), BF_CACHE_LINE_SIZE)

/* ========================================================================== */
/* Core Status & Error Codes                                                  */
/* ========================================================================== */

typedef enum bf_status {
    BF_STATUS_OK             =  0,  /**< Operation succeeded. */
    BF_ERR_IO                = -1,  /**< Underlying I/O error occurred. */
    BF_ERR_INVALID_ARG       = -2,  /**< Invalid argument passed to API. */
    BF_ERR_NO_MEM            = -3,  /**< Memory allocation failure. */
    BF_ERR_OUT_OF_BOUNDS     = -4,  /**< LBA or offset out of storage bounds. */
    BF_ERR_ALIGNMENT         = -5,  /**< Buffer, offset, or length is not block-aligned. */
    BF_ERR_NOT_FOUND         = -6,  /**< Requested entity or file not found. */
    BF_ERR_CORRUPT           = -7,  /**< Checksum or data integrity violation. */
    BF_ERR_BUSY              = -8,  /**< Resource busy or queue depth exceeded. */
    BF_ERR_UNSUPPORTED       = -9,  /**< Feature or operation unsupported on this backend. */
    BF_ERR_DEVICE_CLOSED     = -10, /**< Block device is closed or uninitialized. */
    BF_ERR_INTERNAL          = -11, /**< Internal unexpected engine failure. */
    BF_ERR_TIMEOUT           = -12  /**< Operation timed out. */
} bf_status_t;

/**
 * @brief Explicitly discards a bf_status_t from a BF_WARN_UNUSED function.
 *
 * GCC does not let a (void) cast silence warn_unused_result (Clang does), so
 * best-effort calls such as cleanup in destructors must go through this macro.
 * Use it only where a failure genuinely has nothing to change.
 */
#define BF_IGNORE_STATUS(expr)                         \
    do {                                               \
        bf_status_t bf_ignored_status_ = (expr);       \
        (void)bf_ignored_status_;                      \
    } while (0)

/* ========================================================================== */
/* Core Lifecycle Functions                                                   */
/* ========================================================================== */

/**
 * @brief Converts a BlockForge status code to a human-readable string.
 * @param status The status code.
 * @return Constant string description.
 */
const char *bf_status_str(bf_status_t status);

/**
 * @brief Initializes the global BlockForge runtime subsystem.
 * @return BF_STATUS_OK on success, or appropriate error code.
 */
BF_WARN_UNUSED
bf_status_t bf_init(void);

/**
 * @brief Shuts down the BlockForge runtime subsystem and frees global state.
 */
void bf_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_CORE_H */
