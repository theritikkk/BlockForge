/**
 * @file argparse.h
 * @brief High-performance POSIX CLI Argument Parser for BlockForge.
 *
 * Supports short options (-c), combined short flags (-vvd), long options (--config / --config=val),
 * typed value parsing (flags, string, int, double), subcommands, and automatic --help / --version.
 */

#ifndef BLOCKFORGE_ARGPARSE_H
#define BLOCKFORGE_ARGPARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "blockforge/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum bf_opt_type {
    BF_OPT_FLAG   = 0,
    BF_OPT_STRING = 1,
    BF_OPT_INT    = 2,
    BF_OPT_DOUBLE = 3
} bf_opt_type_t;

typedef struct bf_arg_opt {
    char          short_opt;    /**< Single character (e.g. 'c'), or 0 if none */
    const char   *long_opt;     /**< Long string (e.g. "config"), or NULL if none */
    const char   *help;         /**< Human-readable option description */
    bf_opt_type_t type;         /**< Option value type */
    void         *target;       /**< Pointer to output variable */
    bool          required;     /**< Whether option must be provided */
    bool          set;          /**< True if option was specified in command line */
} bf_arg_opt_t;

typedef int (*bf_subcommand_fn_t)(int argc, char **argv, void *context);

typedef struct bf_subcommand {
    const char         *name;
    const char         *help;
    bf_subcommand_fn_t  handler;
} bf_subcommand_t;

#define BF_ARGPARSE_MAX_OPTS 32
#define BF_ARGPARSE_MAX_SUBS 16
#define BF_ARGPARSE_MAX_POS  16

typedef struct bf_argparser {
    const char      *prog_name;
    const char      *description;
    const char      *version;
    bf_arg_opt_t     options[BF_ARGPARSE_MAX_OPTS];
    size_t           num_options;
    bf_subcommand_t  subcommands[BF_ARGPARSE_MAX_SUBS];
    size_t           num_subcommands;
    const char      *positionals[BF_ARGPARSE_MAX_POS];
    size_t           num_positionals;
    bool             help_requested;
    bool             version_requested;
} bf_argparser_t;

/**
 * @brief Initializes an argument parser instance.
 */
void bf_argparse_init(bf_argparser_t *parser,
                      const char *prog_name,
                      const char *description,
                      const char *version);

/**
 * @brief Adds a boolean flag option (-v / --verbose).
 */
bf_status_t bf_argparse_add_flag(bf_argparser_t *parser,
                                 char short_opt,
                                 const char *long_opt,
                                 const char *help,
                                 bool *target);

/**
 * @brief Adds a string argument option (-c / --config <path>).
 */
bf_status_t bf_argparse_add_string(bf_argparser_t *parser,
                                   char short_opt,
                                   const char *long_opt,
                                   const char *help,
                                   const char **target,
                                   bool required);

/**
 * @brief Adds an integer argument option (-w / --workers <n>).
 */
bf_status_t bf_argparse_add_int(bf_argparser_t *parser,
                                char short_opt,
                                const char *long_opt,
                                const char *help,
                                int64_t *target,
                                bool required);

/**
 * @brief Adds a double floating-point argument option (-t / --threshold <val>).
 */
bf_status_t bf_argparse_add_double(bf_argparser_t *parser,
                                   char short_opt,
                                   const char *long_opt,
                                   const char *help,
                                   double *target,
                                   bool required);

/**
 * @brief Registers a subcommand (e.g. "bench", "server").
 */
bf_status_t bf_argparse_add_subcommand(bf_argparser_t *parser,
                                       const char *name,
                                       const char *help,
                                       bf_subcommand_fn_t handler);

/**
 * @brief Parses argv array starting from index 1.
 *
 * @param parser Initialized argument parser.
 * @param argc Argument count.
 * @param argv Argument vector.
 * @param out_subcommand_idx If a subcommand was matched, receives index; otherwise -1.
 * @return BF_STATUS_OK on success, BF_ERR_INVALID_ARG on syntax/type error.
 */
BF_WARN_UNUSED
bf_status_t bf_argparse_parse(bf_argparser_t *parser,
                              int argc,
                              char **argv,
                              int *out_subcommand_idx);

/**
 * @brief Prints formatted help output to the specified stream.
 */
void bf_argparse_print_help(const bf_argparser_t *parser, FILE *stream);

/**
 * @brief Prints formatted version output.
 */
void bf_argparse_print_version(const bf_argparser_t *parser, FILE *stream);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_ARGPARSE_H */
