/**
 * @file argparse.c
 * @brief Implementation of POSIX CLI Argument Parser.
 */

#include "blockforge/argparse.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bf_argparse_init(bf_argparser_t *parser,
                      const char *prog_name,
                      const char *description,
                      const char *version)
{
    if (parser == NULL) return;
    memset(parser, 0, sizeof(*parser));
    parser->prog_name = prog_name ? prog_name : "blockforge";
    parser->description = description ? description : "";
    parser->version = version ? version : "1.0.0";
}

bf_status_t bf_argparse_add_flag(bf_argparser_t *parser,
                                 char short_opt,
                                 const char *long_opt,
                                 const char *help,
                                 bool *target)
{
    if (parser == NULL || target == NULL || parser->num_options >= BF_ARGPARSE_MAX_OPTS) {
        return BF_ERR_INVALID_ARG;
    }

    bf_arg_opt_t *opt = &parser->options[parser->num_options++];
    opt->short_opt = short_opt;
    opt->long_opt = long_opt;
    opt->help = help ? help : "";
    opt->type = BF_OPT_FLAG;
    opt->target = (void *)target;
    opt->required = false;
    opt->set = false;
    *target = false;
    return BF_STATUS_OK;
}

bf_status_t bf_argparse_add_string(bf_argparser_t *parser,
                                   char short_opt,
                                   const char *long_opt,
                                   const char *help,
                                   const char **target,
                                   bool required)
{
    if (parser == NULL || target == NULL || parser->num_options >= BF_ARGPARSE_MAX_OPTS) {
        return BF_ERR_INVALID_ARG;
    }

    bf_arg_opt_t *opt = &parser->options[parser->num_options++];
    opt->short_opt = short_opt;
    opt->long_opt = long_opt;
    opt->help = help ? help : "";
    opt->type = BF_OPT_STRING;
    opt->target = (void *)target;
    opt->required = required;
    opt->set = false;
    return BF_STATUS_OK;
}

bf_status_t bf_argparse_add_int(bf_argparser_t *parser,
                                char short_opt,
                                const char *long_opt,
                                const char *help,
                                int64_t *target,
                                bool required)
{
    if (parser == NULL || target == NULL || parser->num_options >= BF_ARGPARSE_MAX_OPTS) {
        return BF_ERR_INVALID_ARG;
    }

    bf_arg_opt_t *opt = &parser->options[parser->num_options++];
    opt->short_opt = short_opt;
    opt->long_opt = long_opt;
    opt->help = help ? help : "";
    opt->type = BF_OPT_INT;
    opt->target = (void *)target;
    opt->required = required;
    opt->set = false;
    return BF_STATUS_OK;
}

bf_status_t bf_argparse_add_double(bf_argparser_t *parser,
                                   char short_opt,
                                   const char *long_opt,
                                   const char *help,
                                   double *target,
                                   bool required)
{
    if (parser == NULL || target == NULL || parser->num_options >= BF_ARGPARSE_MAX_OPTS) {
        return BF_ERR_INVALID_ARG;
    }

    bf_arg_opt_t *opt = &parser->options[parser->num_options++];
    opt->short_opt = short_opt;
    opt->long_opt = long_opt;
    opt->help = help ? help : "";
    opt->type = BF_OPT_DOUBLE;
    opt->target = (void *)target;
    opt->required = required;
    opt->set = false;
    return BF_STATUS_OK;
}

bf_status_t bf_argparse_add_subcommand(bf_argparser_t *parser,
                                       const char *name,
                                       const char *help,
                                       bf_subcommand_fn_t handler)
{
    if (parser == NULL || name == NULL || parser->num_subcommands >= BF_ARGPARSE_MAX_SUBS) {
        return BF_ERR_INVALID_ARG;
    }

    bf_subcommand_t *sub = &parser->subcommands[parser->num_subcommands++];
    sub->name = name;
    sub->help = help ? help : "";
    sub->handler = handler;
    return BF_STATUS_OK;
}

static bf_arg_opt_t *find_long_opt(bf_argparser_t *parser, const char *name, size_t len)
{
    for (size_t i = 0; i < parser->num_options; ++i) {
        if (parser->options[i].long_opt != NULL) {
            if (strncmp(parser->options[i].long_opt, name, len) == 0 &&
                parser->options[i].long_opt[len] == '\0') {
                return &parser->options[i];
            }
        }
    }
    return NULL;
}

static bf_arg_opt_t *find_short_opt(bf_argparser_t *parser, char c)
{
    for (size_t i = 0; i < parser->num_options; ++i) {
        if (parser->options[i].short_opt == c) {
            return &parser->options[i];
        }
    }
    return NULL;
}

static bf_status_t assign_opt_val(bf_arg_opt_t *opt, const char *val_str)
{
    opt->set = true;
    switch (opt->type) {
    case BF_OPT_FLAG:
        *(bool *)opt->target = true;
        return BF_STATUS_OK;

    case BF_OPT_STRING:
        *(const char **)opt->target = val_str;
        return BF_STATUS_OK;

    case BF_OPT_INT: {
        char *endptr = NULL;
        errno = 0;
        int64_t v = strtoll(val_str, &endptr, 10);
        if (errno != 0 || endptr == val_str || *endptr != '\0') {
            fprintf(stderr, "Error: Invalid integer value '%s'\n", val_str);
            return BF_ERR_INVALID_ARG;
        }
        *(int64_t *)opt->target = v;
        return BF_STATUS_OK;
    }

    case BF_OPT_DOUBLE: {
        char *endptr = NULL;
        errno = 0;
        double d = strtod(val_str, &endptr);
        if (errno != 0 || endptr == val_str || *endptr != '\0') {
            fprintf(stderr, "Error: Invalid float value '%s'\n", val_str);
            return BF_ERR_INVALID_ARG;
        }
        *(double *)opt->target = d;
        return BF_STATUS_OK;
    }
    }
    return BF_ERR_INVALID_ARG;
}

bf_status_t bf_argparse_parse(bf_argparser_t *parser,
                              int argc,
                              char **argv,
                              int *out_subcommand_idx)
{
    if (parser == NULL || argc < 1 || argv == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    if (out_subcommand_idx != NULL) {
        *out_subcommand_idx = -1;
    }

    parser->help_requested = false;
    parser->version_requested = false;
    parser->num_positionals = 0;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];

        /* Check help and version */
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            parser->help_requested = true;
            return BF_STATUS_OK;
        }
        if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
            parser->version_requested = true;
            return BF_STATUS_OK;
        }

        /* Check for subcommand at positional position */
        if (arg[0] != '-') {
            for (size_t s = 0; s < parser->num_subcommands; ++s) {
                if (strcmp(arg, parser->subcommands[s].name) == 0) {
                    if (out_subcommand_idx != NULL) {
                        *out_subcommand_idx = (int)s;
                    }
                    return BF_STATUS_OK;
                }
            }

            if (parser->num_positionals < BF_ARGPARSE_MAX_POS) {
                parser->positionals[parser->num_positionals++] = arg;
            }
            continue;
        }

        /* Long Option: --option or --option=val */
        if (arg[0] == '-' && arg[1] == '-') {
            const char *opt_name = arg + 2;
            const char *eq = strchr(opt_name, '=');
            size_t name_len = eq ? (size_t)(eq - opt_name) : strlen(opt_name);

            bf_arg_opt_t *opt = find_long_opt(parser, opt_name, name_len);
            if (opt == NULL) {
                fprintf(stderr, "Error: Unknown option '--%.*s'\n", (int)name_len, opt_name);
                return BF_ERR_INVALID_ARG;
            }

            if (opt->type == BF_OPT_FLAG) {
                *(bool *)opt->target = true;
                opt->set = true;
            } else {
                const char *val = NULL;
                if (eq != NULL) {
                    val = eq + 1;
                } else if (i + 1 < argc) {
                    val = argv[++i];
                } else {
                    fprintf(stderr, "Error: Option '--%s' requires a value\n", opt->long_opt);
                    return BF_ERR_INVALID_ARG;
                }
                bf_status_t st = assign_opt_val(opt, val);
                if (st != BF_STATUS_OK) return st;
            }
            continue;
        }

        /* Short Option: -o or -abc */
        if (arg[0] == '-' && arg[1] != '\0') {
            for (size_t c = 1; arg[c] != '\0'; ++c) {
                char ch = arg[c];
                bf_arg_opt_t *opt = find_short_opt(parser, ch);
                if (opt == NULL) {
                    fprintf(stderr, "Error: Unknown short option '-%c'\n", ch);
                    return BF_ERR_INVALID_ARG;
                }

                if (opt->type == BF_OPT_FLAG) {
                    *(bool *)opt->target = true;
                    opt->set = true;
                } else {
                    const char *val = NULL;
                    if (arg[c + 1] != '\0') {
                        val = &arg[c + 1];
                    } else if (i + 1 < argc) {
                        val = argv[++i];
                    } else {
                        fprintf(stderr, "Error: Option '-%c' requires a value\n", ch);
                        return BF_ERR_INVALID_ARG;
                    }
                    bf_status_t st = assign_opt_val(opt, val);
                    if (st != BF_STATUS_OK) return st;
                    break;
                }
            }
            continue;
        }
    }

    /* Verify required arguments were set */
    for (size_t i = 0; i < parser->num_options; ++i) {
        if (parser->options[i].required && !parser->options[i].set) {
            fprintf(stderr, "Error: Required option '--%s' not provided\n",
                    parser->options[i].long_opt ? parser->options[i].long_opt : "unknown");
            return BF_ERR_INVALID_ARG;
        }
    }

    return BF_STATUS_OK;
}

void bf_argparse_print_help(const bf_argparser_t *parser, FILE *stream)
{
    if (parser == NULL || stream == NULL) return;

    fprintf(stream, "Usage: %s [OPTIONS]", parser->prog_name);
    if (parser->num_subcommands > 0) {
        fprintf(stream, " [SUBCOMMAND]");
    }
    fprintf(stream, "\n\n");

    if (parser->description && parser->description[0] != '\0') {
        fprintf(stream, "%s\n\n", parser->description);
    }

    fprintf(stream, "Options:\n");
    fprintf(stream, "  -h, --help                  Print this help message and exit\n");
    fprintf(stream, "  -V, --version               Print version information and exit\n");

    for (size_t i = 0; i < parser->num_options; ++i) {
        const bf_arg_opt_t *opt = &parser->options[i];
        char opt_buf[64];
        if (opt->short_opt && opt->long_opt) {
            snprintf(opt_buf, sizeof(opt_buf), "-%c, --%s", opt->short_opt, opt->long_opt);
        } else if (opt->long_opt) {
            snprintf(opt_buf, sizeof(opt_buf), "    --%s", opt->long_opt);
        } else if (opt->short_opt) {
            snprintf(opt_buf, sizeof(opt_buf), "-%c", opt->short_opt);
        } else {
            snprintf(opt_buf, sizeof(opt_buf), "    <unnamed>");
        }

        const char *type_hint = "";
        switch (opt->type) {
        case BF_OPT_STRING: type_hint = " <string>"; break;
        case BF_OPT_INT:    type_hint = " <int>"; break;
        case BF_OPT_DOUBLE: type_hint = " <num>"; break;
        case BF_OPT_FLAG:   type_hint = ""; break;
        }

        char full_opt[80];
        snprintf(full_opt, sizeof(full_opt), "%s%s", opt_buf, type_hint);
        fprintf(stream, "  %-26s %s%s\n", full_opt, opt->help, opt->required ? " (required)" : "");
    }

    if (parser->num_subcommands > 0) {
        fprintf(stream, "\nSubcommands:\n");
        for (size_t s = 0; s < parser->num_subcommands; ++s) {
            fprintf(stream, "  %-12s %s\n", parser->subcommands[s].name, parser->subcommands[s].help);
        }
    }
    fprintf(stream, "\n");
}

void bf_argparse_print_version(const bf_argparser_t *parser, FILE *stream)
{
    if (parser == NULL || stream == NULL) return;
    fprintf(stream, "%s version %s\n", parser->prog_name, parser->version);
}
