#ifndef RC_CONF_H
#define RC_CONF_H

/*
 * nginx-style configuration parser shared by repoctld, repoctl, repoctlws.
 *
 *   # comment
 *   directive arg1 "arg 2" 'arg3';
 *   block arg {
 *       directive value;
 *   }
 *   include conf.d/GLOB;      # e.g. *.conf, relative to the including file
 *
 * Every directive ends with ';' or is a block. Quoted strings support the
 * escapes \" \' \\ \n \t. No JSON, no YAML, no state.
 */

#include <stddef.h>

typedef struct rc_conf_node {
    char *name;                     /* NULL for the root node */
    char **args;
    size_t nargs;
    struct rc_conf_node **children;
    size_t nchildren;
    size_t cap_children;
    int block;                      /* 1 if written as "name ... { }" */
    char *file;
    int line;
} rc_conf_node_t;

/* *error (malloc()ed) describes "file:line: message" on failure. */
int rc_conf_load(const char *path, rc_conf_node_t **root, char **error);
int rc_conf_parse_text(const char *text, const char *origin, rc_conf_node_t **root,
                       char **error);
void rc_conf_free(rc_conf_node_t *node);

/* First child named `name` or NULL. */
const rc_conf_node_t *rc_conf_child(const rc_conf_node_t *node, const char *name);
/* First argument of the first child named `name`, or `def`. */
const char *rc_conf_value(const rc_conf_node_t *node, const char *name, const char *def);
/* on/off/yes/no/true/false/1/0; `def` when absent; -1 when invalid. */
int rc_conf_flag(const rc_conf_node_t *node, const char *name, int def);

/* "123", "10k", "5m", "2g", "1t" (binary multiples). 0 on success. */
int rc_parse_size(const char *text, unsigned long long *out);
/* Plain non-negative integer with optional base prefix (0755). 0 on success. */
int rc_parse_uint(const char *text, unsigned long long *out);

/* Serialize one directive (quoted when needed) into a malloc()ed string. */
char *rc_conf_quote(const char *text);

#endif /* RC_CONF_H */
