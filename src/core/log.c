/**
 * @file log.c
 * @brief Implementation of Structured Logging Subsystem.
 */

#include "blockforge/log.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define BF_LOG_MSG_MAX 2048

static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static bf_log_level_t  g_log_level = BF_LOG_INFO;
static bf_log_format_t g_log_format = BF_LOG_FORMAT_TEXT;
static FILE           *g_custom_stream = NULL;
static FILE           *g_file_sink = NULL;
static bool            g_initialized = false;

/* ANSI Color Escape Codes */
#define COLOR_RESET   "\033[0m"
#define COLOR_TRACE   "\033[36m"      /* Cyan */
#define COLOR_DEBUG   "\033[34m"      /* Blue */
#define COLOR_INFO    "\033[32m"      /* Green */
#define COLOR_WARN    "\033[33m"      /* Yellow */
#define COLOR_ERROR   "\033[31m"      /* Red */
#define COLOR_FATAL   "\033[1;35m"    /* Bold Magenta */

static const char *level_color(bf_log_level_t level)
{
    switch (level) {
    case BF_LOG_TRACE: return COLOR_TRACE;
    case BF_LOG_DEBUG: return COLOR_DEBUG;
    case BF_LOG_INFO:  return COLOR_INFO;
    case BF_LOG_WARN:  return COLOR_WARN;
    case BF_LOG_ERROR: return COLOR_ERROR;
    case BF_LOG_FATAL: return COLOR_FATAL;
    default:           return COLOR_RESET;
    }
}

const char *bf_log_level_str(bf_log_level_t level)
{
    switch (level) {
    case BF_LOG_TRACE: return "TRACE";
    case BF_LOG_DEBUG: return "DEBUG";
    case BF_LOG_INFO:  return "INFO";
    case BF_LOG_WARN:  return "WARN";
    case BF_LOG_ERROR: return "ERROR";
    case BF_LOG_FATAL: return "FATAL";
    default:           return "UNKNOWN";
    }
}

bf_log_level_t bf_log_level_parse(const char *str)
{
    if (str == NULL) return BF_LOG_INFO;
    if (strcasecmp(str, "trace") == 0) return BF_LOG_TRACE;
    if (strcasecmp(str, "debug") == 0) return BF_LOG_DEBUG;
    if (strcasecmp(str, "info") == 0)  return BF_LOG_INFO;
    if (strcasecmp(str, "warn") == 0 || strcasecmp(str, "warning") == 0) return BF_LOG_WARN;
    if (strcasecmp(str, "error") == 0) return BF_LOG_ERROR;
    if (strcasecmp(str, "fatal") == 0) return BF_LOG_FATAL;
    if (strcasecmp(str, "off") == 0)   return BF_LOG_OFF;
    return BF_LOG_INFO;
}

bf_status_t bf_log_init(bf_log_level_t level, bf_log_format_t format)
{
    pthread_mutex_lock(&g_log_mutex);
    g_log_level = level;
    g_log_format = format;
    g_initialized = true;
    pthread_mutex_unlock(&g_log_mutex);
    return BF_STATUS_OK;
}

void bf_log_destroy(void)
{
    pthread_mutex_lock(&g_log_mutex);
    if (g_file_sink != NULL) {
        fflush(g_file_sink);
        fclose(g_file_sink);
        g_file_sink = NULL;
    }
    g_custom_stream = NULL;
    g_initialized = false;
    pthread_mutex_unlock(&g_log_mutex);
}

void bf_log_set_level(bf_log_level_t level)
{
    pthread_mutex_lock(&g_log_mutex);
    g_log_level = level;
    pthread_mutex_unlock(&g_log_mutex);
}

bf_log_level_t bf_log_get_level(void)
{
    pthread_mutex_lock(&g_log_mutex);
    bf_log_level_t lvl = g_log_level;
    pthread_mutex_unlock(&g_log_mutex);
    return lvl;
}

void bf_log_set_format(bf_log_format_t format)
{
    pthread_mutex_lock(&g_log_mutex);
    g_log_format = format;
    pthread_mutex_unlock(&g_log_mutex);
}

void bf_log_set_stream(FILE *stream)
{
    pthread_mutex_lock(&g_log_mutex);
    g_custom_stream = stream;
    pthread_mutex_unlock(&g_log_mutex);
}

bf_status_t bf_log_set_file(const char *filepath)
{
    if (filepath == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    FILE *f = fopen(filepath, "a");
    if (f == NULL) {
        return BF_ERR_IO;
    }

    pthread_mutex_lock(&g_log_mutex);
    if (g_file_sink != NULL) {
        fclose(g_file_sink);
    }
    g_file_sink = f;
    pthread_mutex_unlock(&g_log_mutex);
    return BF_STATUS_OK;
}

void bf_log_flush(void)
{
    pthread_mutex_lock(&g_log_mutex);
    if (g_custom_stream != NULL) {
        fflush(g_custom_stream);
    } else {
        fflush(stdout);
        fflush(stderr);
    }
    if (g_file_sink != NULL) {
        fflush(g_file_sink);
    }
    pthread_mutex_unlock(&g_log_mutex);
}

static void escape_json_string(const char *src, char *dst, size_t dst_size)
{
    size_t out_idx = 0;
    while (*src && out_idx + 2 < dst_size) {
        if (*src == '"') {
            dst[out_idx++] = '\\';
            dst[out_idx++] = '"';
        } else if (*src == '\\') {
            dst[out_idx++] = '\\';
            dst[out_idx++] = '\\';
        } else if (*src == '\n') {
            dst[out_idx++] = '\\';
            dst[out_idx++] = 'n';
        } else if (*src == '\r') {
            dst[out_idx++] = '\\';
            dst[out_idx++] = 'r';
        } else if (*src == '\t') {
            dst[out_idx++] = '\\';
            dst[out_idx++] = 't';
        } else {
            dst[out_idx++] = *src;
        }
        src++;
    }
    dst[out_idx] = '\0';
}

void bf_log_write_va(bf_log_level_t level,
                     const char *module,
                     const char *file,
                     int line,
                     const char *fmt,
                     va_list args)
{
    pthread_mutex_lock(&g_log_mutex);

    if (level < g_log_level || g_log_level == BF_LOG_OFF) {
        pthread_mutex_unlock(&g_log_mutex);
        return;
    }

    /* Extract file basename */
    const char *base_file = strrchr(file, '/');
    base_file = (base_file != NULL) ? base_file + 1 : file;

    /* Timestamp calculation */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_buf;
    gmtime_r(&ts.tv_sec, &tm_buf);
    uint32_t usec = (uint32_t)(ts.tv_nsec / 1000);

    char msg_buf[BF_LOG_MSG_MAX];
    vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);

    /* Determine output target stream */
    FILE *target = g_custom_stream;
    if (target == NULL) {
        target = (level >= BF_LOG_ERROR) ? stderr : stdout;
    }

    if (g_log_format == BF_LOG_FORMAT_JSON) {
        char escaped_msg[BF_LOG_MSG_MAX * 2];
        escape_json_string(msg_buf, escaped_msg, sizeof(escaped_msg));

        char json_line[BF_LOG_MSG_MAX * 3];
        snprintf(json_line, sizeof(json_line),
                 "{\"timestamp\":\"%04d-%02d-%02dT%02d:%02d:%02d.%06uZ\","
                 "\"level\":\"%s\",\"module\":\"%s\",\"file\":\"%s\",\"line\":%d,"
                 "\"msg\":\"%s\"}\n",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                 tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, usec,
                 bf_log_level_str(level), module ? module : "root",
                 base_file, line, escaped_msg);

        fputs(json_line, target);
        if (g_file_sink != NULL) {
            fputs(json_line, g_file_sink);
        }
    } else {
        /* Text Format */
        const char *color = level_color(level);
        const char *reset = COLOR_RESET;
        if (target != stdout && target != stderr) {
            color = "";
            reset = "";
        }

        char text_line[BF_LOG_MSG_MAX + 256];
        snprintf(text_line, sizeof(text_line),
                 "[%04d-%02d-%02d %02d:%02d:%02d.%06u] %s[%-5s]%s [%s] (%s:%d): %s\n",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                 tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, usec,
                 color, bf_log_level_str(level), reset,
                 module ? module : "core",
                 base_file, line, msg_buf);

        fputs(text_line, target);
        if (g_file_sink != NULL) {
            /* Strip ANSI codes for file output */
            char file_line[BF_LOG_MSG_MAX + 256];
            snprintf(file_line, sizeof(file_line),
                     "[%04d-%02d-%02d %02d:%02d:%02d.%06u] [%-5s] [%s] (%s:%d): %s\n",
                     tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                     tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, usec,
                     bf_log_level_str(level),
                     module ? module : "core",
                     base_file, line, msg_buf);
            fputs(file_line, g_file_sink);
        }
    }

    pthread_mutex_unlock(&g_log_mutex);
}

void bf_log_write(bf_log_level_t level,
                  const char *module,
                  const char *file,
                  int line,
                  const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    bf_log_write_va(level, module, file, line, fmt, args);
    va_end(args);
}
