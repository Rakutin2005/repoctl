#define _GNU_SOURCE
#include "rc_conf.h"

#include <ctype.h>
#include <errno.h>
#include <glob.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define RC_CONF_MAX_DEPTH 16

typedef struct rc_lexer {
    const char *p;
    const char *origin;
    int line;
    char *error;
} rc_lexer_t;

typedef enum rc_tok_kind {
    RC_TOK_EOF,
    RC_TOK_WORD,
    RC_TOK_SEMI,
    RC_TOK_OPEN,
    RC_TOK_CLOSE,
    RC_TOK_ERROR
} rc_tok_kind_t;

static void rc_set_error(char **error, const char *origin, int line, const char *fmt, ...)
{
    va_list ap;
    char *msg = NULL;
    char *full = NULL;

    if (!error || *error) {
        return;
    }
    va_start(ap, fmt);
    if (vasprintf(&msg, fmt, ap) < 0) {
        msg = NULL;
    }
    va_end(ap);
    if (asprintf(&full, "%s:%d: %s", origin ? origin : "<config>", line,
                 msg ? msg : "error") < 0) {
        full = NULL;
    }
    free(msg);
    *error = full;
}

static rc_tok_kind_t rc_next(rc_lexer_t *lx, char **word)
{
    *word = NULL;
    for (;;) {
        while (*lx->p && isspace((unsigned char)*lx->p)) {
            if (*lx->p == '\n') {
                lx->line++;
            }
            lx->p++;
        }
        if (*lx->p == '#') {
            while (*lx->p && *lx->p != '\n') {
                lx->p++;
            }
            continue;
        }
        break;
    }
    if (!*lx->p) {
        return RC_TOK_EOF;
    }
    if (*lx->p == ';') {
        lx->p++;
        return RC_TOK_SEMI;
    }
    if (*lx->p == '{') {
        lx->p++;
        return RC_TOK_OPEN;
    }
    if (*lx->p == '}') {
        lx->p++;
        return RC_TOK_CLOSE;
    }
    {
        size_t cap = 32;
        size_t len = 0;
        char *out = (char *)malloc(cap);

        if (!out) {
            rc_set_error(&lx->error, lx->origin, lx->line, "out of memory");
            return RC_TOK_ERROR;
        }
        while (*lx->p) {
            char c = *lx->p;

            if (c == '"' || c == '\'') {
                char quote = c;
                int start_line = lx->line;

                lx->p++;
                for (;;) {
                    c = *lx->p;
                    if (!c) {
                        free(out);
                        rc_set_error(&lx->error, lx->origin, start_line,
                                     "unterminated quoted string");
                        return RC_TOK_ERROR;
                    }
                    lx->p++;
                    if (c == quote) {
                        break;
                    }
                    if (c == '\n') {
                        lx->line++;
                    }
                    if (c == '\\' && *lx->p) {
                        c = *lx->p++;
                        if (c == 'n') {
                            c = '\n';
                        } else if (c == 't') {
                            c = '\t';
                        }
                    }
                    if (len + 2 > cap) {
                        char *grown = (char *)realloc(out, cap * 2);
                        if (!grown) {
                            free(out);
                            rc_set_error(&lx->error, lx->origin, lx->line, "out of memory");
                            return RC_TOK_ERROR;
                        }
                        out = grown;
                        cap *= 2;
                    }
                    out[len++] = c;
                }
                continue;
            }
            if (isspace((unsigned char)c) || c == ';' || c == '{' || c == '}' || c == '#') {
                break;
            }
            if (c == '\\' && lx->p[1]) {
                lx->p++;
                c = *lx->p;
            }
            if (len + 2 > cap) {
                char *grown = (char *)realloc(out, cap * 2);
                if (!grown) {
                    free(out);
                    rc_set_error(&lx->error, lx->origin, lx->line, "out of memory");
                    return RC_TOK_ERROR;
                }
                out = grown;
                cap *= 2;
            }
            out[len++] = c;
            lx->p++;
        }
        out[len] = '\0';
        *word = out;
        return RC_TOK_WORD;
    }
}

static rc_conf_node_t *rc_node_new(const char *origin, int line)
{
    rc_conf_node_t *n = (rc_conf_node_t *)calloc(1, sizeof(*n));

    if (n) {
        n->file = strdup(origin ? origin : "<config>");
        n->line = line;
        if (!n->file) {
            free(n);
            n = NULL;
        }
    }
    return n;
}

void rc_conf_free(rc_conf_node_t *node)
{
    size_t i;

    if (!node) {
        return;
    }
    for (i = 0; i < node->nargs; i++) {
        free(node->args[i]);
    }
    for (i = 0; i < node->nchildren; i++) {
        rc_conf_free(node->children[i]);
    }
    free(node->args);
    free(node->children);
    free(node->name);
    free(node->file);
    free(node);
}

static int rc_node_add(rc_conf_node_t *parent, rc_conf_node_t *child)
{
    if (parent->nchildren == parent->cap_children) {
        size_t cap = parent->cap_children ? parent->cap_children * 2 : 8;
        rc_conf_node_t **grown =
            (rc_conf_node_t **)realloc(parent->children, cap * sizeof(*grown));
        if (!grown) {
            return -1;
        }
        parent->children = grown;
        parent->cap_children = cap;
    }
    parent->children[parent->nchildren++] = child;
    return 0;
}

static int rc_node_arg(rc_conf_node_t *node, char *word)
{
    char **grown = (char **)realloc(node->args, (node->nargs + 1) * sizeof(*grown));

    if (!grown) {
        return -1;
    }
    node->args = grown;
    node->args[node->nargs++] = word;
    return 0;
}

static int rc_include(rc_conf_node_t *parent, const char *pattern, const char *origin,
                      int line, int depth, char **error);
static int rc_parse_file(const char *path, rc_conf_node_t *parent, int depth, char **error);

/* Parse statements until EOF (top level) or '}' (block). */
static int rc_parse_block(rc_lexer_t *lx, rc_conf_node_t *parent, int nested, int depth,
                          char **error)
{
    for (;;) {
        char *word = NULL;
        rc_tok_kind_t t = rc_next(lx, &word);
        rc_conf_node_t *node;
        int line;

        if (t == RC_TOK_ERROR) {
            return -1;
        }
        if (t == RC_TOK_EOF) {
            if (nested) {
                rc_set_error(error, lx->origin, lx->line, "unexpected end of file, expecting '}'");
                return -1;
            }
            return 0;
        }
        if (t == RC_TOK_CLOSE) {
            if (!nested) {
                rc_set_error(error, lx->origin, lx->line, "unexpected '}'");
                return -1;
            }
            return 0;
        }
        if (t != RC_TOK_WORD) {
            rc_set_error(error, lx->origin, lx->line, "unexpected '%c'",
                         t == RC_TOK_SEMI ? ';' : '{');
            return -1;
        }
        line = lx->line;
        node = rc_node_new(lx->origin, line);
        if (!node) {
            free(word);
            rc_set_error(error, lx->origin, line, "out of memory");
            return -1;
        }
        node->name = word;
        for (;;) {
            t = rc_next(lx, &word);
            if (t == RC_TOK_WORD) {
                if (rc_node_arg(node, word) != 0) {
                    free(word);
                    rc_conf_free(node);
                    rc_set_error(error, lx->origin, line, "out of memory");
                    return -1;
                }
                continue;
            }
            break;
        }
        if (t == RC_TOK_SEMI) {
            if (!strcmp(node->name, "include")) {
                size_t i;
                int rc = 0;

                if (!node->nargs) {
                    rc_set_error(error, lx->origin, line, "include needs a path");
                    rc_conf_free(node);
                    return -1;
                }
                for (i = 0; i < node->nargs && rc == 0; i++) {
                    rc = rc_include(parent, node->args[i], lx->origin, line, depth, error);
                }
                rc_conf_free(node);
                if (rc != 0) {
                    return -1;
                }
                continue;
            }
        } else if (t == RC_TOK_OPEN) {
            node->block = 1;
            if (rc_parse_block(lx, node, 1, depth, error) != 0) {
                rc_conf_free(node);
                return -1;
            }
        } else {
            if (t != RC_TOK_ERROR) {
                rc_set_error(error, lx->origin, line,
                             "directive \"%s\" is not terminated by ';'", node->name);
            }
            rc_conf_free(node);
            return -1;
        }
        if (rc_node_add(parent, node) != 0) {
            rc_conf_free(node);
            rc_set_error(error, lx->origin, line, "out of memory");
            return -1;
        }
    }
}

static int rc_include(rc_conf_node_t *parent, const char *pattern, const char *origin,
                      int line, int depth, char **error)
{
    char *full = NULL;
    glob_t g;
    size_t i;
    int rc;

    if (depth >= RC_CONF_MAX_DEPTH) {
        rc_set_error(error, origin, line, "include nesting too deep");
        return -1;
    }
    if (pattern[0] == '/' || !origin || !strchr(origin, '/')) {
        full = strdup(pattern);
    } else {
        const char *slash = strrchr(origin, '/');
        if (asprintf(&full, "%.*s/%s", (int)(slash - origin), origin, pattern) < 0) {
            full = NULL;
        }
    }
    if (!full) {
        rc_set_error(error, origin, line, "out of memory");
        return -1;
    }
    memset(&g, 0, sizeof(g));
    rc = glob(full, 0, NULL, &g);
    if (rc == GLOB_NOMATCH) {
        int has_magic = strpbrk(full, "*?[") != NULL;
        free(full);
        globfree(&g);
        if (has_magic) {
            return 0; /* empty conf.d is fine, like nginx */
        }
        rc_set_error(error, origin, line, "include \"%s\" not found", pattern);
        return -1;
    }
    if (rc != 0) {
        free(full);
        globfree(&g);
        rc_set_error(error, origin, line, "include \"%s\" failed", pattern);
        return -1;
    }
    free(full);
    for (i = 0; i < g.gl_pathc; i++) {
        if (rc_parse_file(g.gl_pathv[i], parent, depth + 1, error) != 0) {
            globfree(&g);
            return -1;
        }
    }
    globfree(&g);
    return 0;
}

static int rc_read_all(const char *path, char **out)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;

    *out = NULL;
    if (!f) {
        return -1;
    }
    for (;;) {
        size_t n;
        if (len + 4097 > cap) {
            size_t ncap = cap ? cap * 2 : 8192;
            char *grown = (char *)realloc(buf, ncap);
            if (!grown) {
                free(buf);
                fclose(f);
                return -1;
            }
            buf = grown;
            cap = ncap;
        }
        n = fread(buf + len, 1, cap - len - 1, f);
        len += n;
        if (n == 0) {
            break;
        }
    }
    if (ferror(f)) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    buf[len] = '\0';
    if (memchr(buf, '\0', len)) {
        free(buf);
        errno = EINVAL;
        return -1;
    }
    *out = buf;
    return 0;
}

static int rc_parse_file(const char *path, rc_conf_node_t *parent, int depth, char **error)
{
    char *text;
    rc_lexer_t lx;
    int rc;

    if (rc_read_all(path, &text) != 0) {
        if (error && !*error) {
            if (asprintf(error, "%s: %s", path, strerror(errno)) < 0) {
                *error = NULL;
            }
        }
        return -1;
    }
    memset(&lx, 0, sizeof(lx));
    lx.p = text;
    lx.origin = path;
    lx.line = 1;
    rc = rc_parse_block(&lx, parent, 0, depth, error);
    if (lx.error && error && !*error) {
        *error = lx.error;
        lx.error = NULL;
    }
    free(lx.error);
    free(text);
    return rc;
}

int rc_conf_load(const char *path, rc_conf_node_t **root, char **error)
{
    rc_conf_node_t *r;

    if (error) {
        *error = NULL;
    }
    if (!path || !root) {
        return -1;
    }
    *root = NULL;
    r = rc_node_new(path, 0);
    if (!r) {
        return -1;
    }
    r->block = 1;
    if (rc_parse_file(path, r, 0, error) != 0) {
        rc_conf_free(r);
        return -1;
    }
    *root = r;
    return 0;
}

int rc_conf_parse_text(const char *text, const char *origin, rc_conf_node_t **root,
                       char **error)
{
    rc_conf_node_t *r;
    rc_lexer_t lx;
    int rc;

    if (error) {
        *error = NULL;
    }
    if (!text || !root) {
        return -1;
    }
    *root = NULL;
    r = rc_node_new(origin, 0);
    if (!r) {
        return -1;
    }
    r->block = 1;
    memset(&lx, 0, sizeof(lx));
    lx.p = text;
    lx.origin = origin ? origin : "<text>";
    lx.line = 1;
    rc = rc_parse_block(&lx, r, 0, 0, error);
    if (lx.error && error && !*error) {
        *error = lx.error;
        lx.error = NULL;
    }
    free(lx.error);
    if (rc != 0) {
        rc_conf_free(r);
        return -1;
    }
    *root = r;
    return 0;
}

const rc_conf_node_t *rc_conf_child(const rc_conf_node_t *node, const char *name)
{
    size_t i;

    if (!node || !name) {
        return NULL;
    }
    for (i = 0; i < node->nchildren; i++) {
        if (node->children[i]->name && !strcmp(node->children[i]->name, name)) {
            return node->children[i];
        }
    }
    return NULL;
}

const char *rc_conf_value(const rc_conf_node_t *node, const char *name, const char *def)
{
    const rc_conf_node_t *c = rc_conf_child(node, name);
    return c && c->nargs ? c->args[0] : def;
}

int rc_conf_flag(const rc_conf_node_t *node, const char *name, int def)
{
    const char *v = rc_conf_value(node, name, NULL);

    if (!v) {
        return def;
    }
    if (!strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true") ||
        !strcmp(v, "1")) {
        return 1;
    }
    if (!strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false") ||
        !strcmp(v, "0")) {
        return 0;
    }
    return -1;
}

int rc_parse_uint(const char *text, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long v;

    if (!text || !*text || !out || *text == '-') {
        return -1;
    }
    errno = 0;
    v = strtoull(text, &end, 0);
    if (errno || !end || *end) {
        return -1;
    }
    *out = v;
    return 0;
}

int rc_parse_size(const char *text, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long v;
    unsigned long long mult = 1;

    if (!text || !*text || !out || *text == '-') {
        return -1;
    }
    errno = 0;
    v = strtoull(text, &end, 10);
    if (errno || end == text) {
        return -1;
    }
    if (*end) {
        switch (tolower((unsigned char)*end)) {
        case 'k': mult = 1ULL << 10; break;
        case 'm': mult = 1ULL << 20; break;
        case 'g': mult = 1ULL << 30; break;
        case 't': mult = 1ULL << 40; break;
        default: return -1;
        }
        end++;
        if (*end == 'b' || *end == 'B') {
            end++;
        }
        if (*end) {
            return -1;
        }
    }
    if (v && mult > ~0ULL / v) {
        return -1;
    }
    *out = v * mult;
    return 0;
}

char *rc_conf_quote(const char *text)
{
    size_t len = 3;
    const char *p;
    char *out;
    char *q;
    int plain = text && *text;

    for (p = text ? text : ""; *p; p++) {
        len += (*p == '"' || *p == '\\' || *p == '\n' || *p == '\t') ? 2 : 1;
        if (isspace((unsigned char)*p) || strchr("\"';{}#\\", *p)) {
            plain = 0;
        }
    }
    if (plain) {
        return strdup(text);
    }
    out = (char *)malloc(len);
    if (!out) {
        return NULL;
    }
    q = out;
    *q++ = '"';
    for (p = text ? text : ""; *p; p++) {
        if (*p == '"' || *p == '\\') {
            *q++ = '\\';
            *q++ = *p;
        } else if (*p == '\n') {
            *q++ = '\\';
            *q++ = 'n';
        } else if (*p == '\t') {
            *q++ = '\\';
            *q++ = 't';
        } else {
            *q++ = *p;
        }
    }
    *q++ = '"';
    *q = '\0';
    return out;
}
