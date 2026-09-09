/**
 * @file log.h
 * @brief Structured Logging Subsystem for BlockForge.
 *
 * Provides thread-safe, high-performance structured logging supporting both
 * human-readable ANSI-colored console output and structured JSON formatting
 * with microsecond timestamps and log level filtering.
 */

#ifndef BLOCKFORGE_LOG_H
#define BLOCKFORGE_LOG_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum bf_log_level {
    BF_LOG_TRACE = 0,
    BF_LOG_DEBUG = 1,
    BF_LOG_INFO  = 2,
    BF_LOG_WARN  = 3,
    BF_LOG_ERROR = 4,
    BF_LOG_FATAL = 5,
    BF_LOG_OFF   = 6
} bf_log_level_t;

typedef enum bf_log_format {
    BF_LOG_FORMAT_TEXT = 0, /**< Colored human-readable console format */
    BF_LOG_FORMAT_JSON = 1  /**< Machine-readable JSON format */
} bf_log_format_t;

/**
 * @brief Initializes the global logging subsystem.
 *
 * @param level Minimum log severity level to record.
 * @param format Output format (Text or JSON).
 * @return BF_STATUS_OK on success.
 */
BF_WARN_UNUSED
bf_status_t bf_log_init(bf_log_level_t level, bf_log_format_t format);

/**
 * @brief Flushes and shuts down the logging subsystem, closing file sinks if open.
 */
void bf_log_destroy(void);

/**
 * @brief Sets the minimum severity level dynamically at runtime.
 */
void bf_log_set_level(bf_log_level_t level);

/**
 * @brief Retrieves current active log level.
 */
bf_log_level_t bf_log_get_level(void);

/**
 * @brief Sets the output format dynamically (Text vs JSON).
 */
void bf_log_set_format(bf_log_format_t format);

/**
 * @brief Configures a custom output stream (e.g. stdout, stderr, or memory stream).
 */
void bf_log_set_stream(FILE *stream);

/**
 * @brief Configures a file path sink for logging output.
 */
BF_WARN_UNUSED
bf_status_t bf_log_set_file(const char *filepath);

/**
 * @brief Flushes all pending log buffers to sinks.
 */
void bf_log_flush(void);

/**
 * @brief Core formatted log entry writer.
 */
void bf_log_write(bf_log_level_t level,
                  const char *module,
                  const char *file,
                  int line,
                  const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));

/**
 * @brief Va-list variant of core log writer.
 */
void bf_log_write_va(bf_log_level_t level,
                     const char *module,
                     const char *file,
                     int line,
                     const char *fmt,
                     va_list args);

/**
 * @brief Converts log level enum to string representation.
 */
const char *bf_log_level_str(bf_log_level_t level);

/**
 * @brief Parses string to log level enum.
 */
bf_log_level_t bf_log_level_parse(const char *str);

/* ========================================================================== */
/* Convenience Logging Macros                                                 */
/* ========================================================================== */

#define BF_LOG_T(mod, ...) \
    bf_log_write(BF_LOG_TRACE, (mod), __FILE__, __LINE__, __VA_ARGS__)

#define BF_LOG_D(mod, ...) \
    bf_log_write(BF_LOG_DEBUG, (mod), __FILE__, __LINE__, __VA_ARGS__)

#define BF_LOG_I(mod, ...) \
    bf_log_write(BF_LOG_INFO, (mod), __FILE__, __LINE__, __VA_ARGS__)

#define BF_LOG_W(mod, ...) \
    bf_log_write(BF_LOG_WARN, (mod), __FILE__, __LINE__, __VA_ARGS__)

#define BF_LOG_E(mod, ...) \
    bf_log_write(BF_LOG_ERROR, (mod), __FILE__, __LINE__, __VA_ARGS__)

#define BF_LOG_F(mod, ...) \
    bf_log_write(BF_LOG_FATAL, (mod), __FILE__, __LINE__, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_LOG_H */
