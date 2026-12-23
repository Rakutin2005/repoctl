#define _GNU_SOURCE
#include "repoctld.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int cfg_err(char **error, const rc_conf_node_t *n, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int cfg_err(char **error, const rc_conf_node_t *n, const char *fmt, ...)
{
    va_list ap;
    char *msg = NULL;

    if (error && !*error) {
        va_start(ap, fmt);
        if (vasprintf(&msg, fmt, ap) < 0) {
            msg = NULL;
        }
        va_end(ap);
        if (asprintf(error, "%s:%d: %s", n && n->file ? n->file : "<config>",
                     n ? n->line : 0, msg ? msg : "invalid configuration") < 0) {
            *error = NULL;
        }
        free(msg);
    }
    return -1;
}

static char *cfg_join_args(const rc_conf_node_t *n)
{
    size_t len = 1;
    size_t i;
    char *out;

    for (i = 0; i < n->nargs; i++) {
        len += strlen(n->args[i]) + 1;
    }
    out = (char *)malloc(len);
    if (!out) {
        return NULL;
    }
    out[0] = '\0';
    for (i = 0; i < n->nargs; i++) {
        if (i) {
            strcat(out, " ");
        }
        strcat(out, n->args[i]);
    }
    return out;
}

static char *cfg_abs(const char *root, const char *path)
{
    char *out = NULL;

    if (path[0] == '/') {
        return strdup(path);
    }
    if (asprintf(&out, "%s/%s", root, path) < 0) {
        return NULL;
    }
    return out;
}

static int cfg_push_str(char ***arr, size_t *n, const char *value)
{
    char **grown = (char **)realloc(*arr, (*n + 1) * sizeof(char *));

    if (!grown) {
        return -1;
    }
    *arr = grown;
    grown[*n] = strdup(value);
    if (!grown[*n]) {
        return -1;
    }
    (*n)++;
    return 0;
}

static int cfg_name_ok(const char *name)
{
    const char *p;

    if (!name || !*name || strlen(name) > 64 || name[0] == '.' || name[0] == '-') {
        return 0;
    }
    for (p = name; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.')) {
            return 0;
        }
    }
    return 1;
}

static int cfg_daemon(const rc_conf_node_t *blk, rd_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        const char *a0 = n->nargs ? n->args[0] : NULL;
        unsigned long long v = 0;

        if (n->block) {
            return cfg_err(error, n, "unexpected block \"%s\" in daemon", n->name);
        }
        if (!a0) {
            return cfg_err(error, n, "directive \"%s\" needs an argument", n->name);
        }
        if (!strcmp(n->name, "root")) {
            free(cfg->root);
            cfg->root = strdup(a0);
        } else if (!strcmp(n->name, "socket")) {
            free(cfg->socket);
            cfg->socket = strdup(a0);
        } else if (!strcmp(n->name, "socket_mode")) {
            if (rc_parse_uint(a0, &v) != 0 || v > 07777) {
                return cfg_err(error, n, "invalid socket_mode \"%s\"", a0);
            }
            if (a0[0] != '0') { /* nginx-style octal like 0660 or 660 */
                v = strtoull(a0, NULL, 8);
            }
            cfg->socket_mode = (unsigned)v;
        } else if (!strcmp(n->name, "socket_group")) {
            free(cfg->socket_group);
            cfg->socket_group = strdup(a0);
        } else if (!strcmp(n->name, "allow_user")) {
            size_t k;
            for (k = 0; k < n->nargs; k++) {
                if (cfg_push_str(&cfg->allow_users, &cfg->nallow_users, n->args[k])) {
                    return cfg_err(error, n, "out of memory");
                }
            }
        } else if (!strcmp(n->name, "allow_group")) {
            size_t k;
            for (k = 0; k < n->nargs; k++) {
                if (cfg_push_str(&cfg->allow_groups, &cfg->nallow_groups, n->args[k])) {
                    return cfg_err(error, n, "out of memory");
                }
            }
        } else if (!strcmp(n->name, "max_upload")) {
            if (rc_parse_size(a0, &cfg->max_upload) != 0) {
                return cfg_err(error, n, "invalid size \"%s\"", a0);
            }
        } else if (!strcmp(n->name, "timeout")) {
            if (rc_parse_uint(a0, &v) != 0 || v > 86400) {
                return cfg_err(error, n, "invalid timeout \"%s\"", a0);
            }
            cfg->timeout = (unsigned)v;
        } else if (!strcmp(n->name, "repository_dir")) {
            free(cfg->repository_dir);
            cfg->repository_dir = strdup(a0);
        } else if (!strcmp(n->name, "start_from")) {
            if ((cfg->start_from = rd_start_parse(a0)) < 0) {
                return cfg_err(error, n, "start_from expects auto|metadata|pool");
            }
        } else if (!strcmp(n->name, "render_on_start")) {
            /* "on" (the old default) means: render what is not up to date */
            if (!strcmp(a0, "auto") || !strcmp(a0, "on") || !strcmp(a0, "yes")) {
                cfg->render_on_start = RD_RENDER_AUTO;
            } else if (!strcmp(a0, "always")) {
                cfg->render_on_start = RD_RENDER_ALWAYS;
            } else if (!strcmp(a0, "never") || !strcmp(a0, "off") || !strcmp(a0, "no")) {
                cfg->render_on_start = RD_RENDER_NEVER;
            } else {
                return cfg_err(error, n, "render_on_start expects auto|always|never");
            }
        } else if (!strcmp(n->name, "workers") || !strcmp(n->name, "max_clients") ||
                   !strcmp(n->name, "job_history")) {
            if (rc_parse_uint(a0, &v) != 0 || v < 1 || v > 4096) {
                return cfg_err(error, n, "invalid %s \"%s\" (1..4096)", n->name, a0);
            }
            if (!strcmp(n->name, "workers")) {
                cfg->workers = (unsigned)v;
            } else if (!strcmp(n->name, "max_clients")) {
                cfg->max_clients = (unsigned)v;
            } else {
                cfg->job_history = (unsigned)v;
            }
        } else if (!strcmp(n->name, "log_level")) {
            if (!strcmp(a0, "error")) {
                cfg->log_level = RD_LOG_ERROR;
            } else if (!strcmp(a0, "warn")) {
                cfg->log_level = RD_LOG_WARN;
            } else if (!strcmp(a0, "info")) {
                cfg->log_level = RD_LOG_INFO;
            } else if (!strcmp(a0, "debug")) {
                cfg->log_level = RD_LOG_DEBUG;
            } else {
                return cfg_err(error, n, "log_level expects error|warn|info|debug");
            }
        } else {
            return cfg_err(error, n, "unknown directive \"%s\" in daemon", n->name);
        }
    }
    return 0;
}

static int cfg_modules(const rc_conf_node_t *blk, rd_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        rd_module_cfg_t *grown;
        size_t k;

        if (n->block || n->nargs != 1) {
            return cfg_err(error, n, "expected \"<name> <path>;\" in modules");
        }
        if (!cfg_name_ok(n->name)) {
            return cfg_err(error, n, "invalid module name \"%s\"", n->name);
        }
        for (k = 0; k < cfg->nmodules; k++) {
            if (!strcmp(cfg->modules[k].name, n->name)) {
                return cfg_err(error, n, "duplicate module \"%s\"", n->name);
            }
        }
        grown = (rd_module_cfg_t *)realloc(cfg->modules, (cfg->nmodules + 1) * sizeof(*grown));
        if (!grown) {
            return cfg_err(error, n, "out of memory");
        }
        cfg->modules = grown;
        grown[cfg->nmodules].name = strdup(n->name);
        grown[cfg->nmodules].path = strdup(n->args[0]);
        cfg->nmodules++;
    }
    return 0;
}

static int cfg_group_id_ok(const char *s)
{
    size_t i;

    if (!s || !*s || strlen(s) > 64 || !(islower((unsigned char)s[0]) || isdigit((unsigned char)s[0]))) {
        return 0;
    }
    for (i = 0; s[i]; i++) {
        if (!islower((unsigned char)s[i]) && !isdigit((unsigned char)s[i]) && !strchr("._+-", s[i])) {
            return 0;
        }
    }
    return 1;
}

void rd_group_free(rd_group_t *g)
{
    size_t i;

    for (i = 0; i < g->npackages; i++) {
        free(g->packages[i]);
    }
    free(g->packages);
    free(g->id);
    free(g->name);
    free(g->description);
    free(g->version);
    memset(g, 0, sizeof(*g));
}

/* group <id> { type meta|semantic; name ...; description ...; version N; packages a b; } */
static int cfg_group(const rc_conf_node_t *blk, int editable, rd_repo_cfg_t *r, char **error)
{
    rd_group_t g;
    rd_group_t *grown;
    size_t i;
    size_t k;

    if (!blk->block || blk->nargs != 1 || !cfg_group_id_ok(blk->args[0])) {
        return cfg_err(error, blk, "expected \"group <id> { ... }\" with id [a-z0-9][a-z0-9._+-]*");
    }
    for (i = 0; i < r->ngroups; i++) {
        if (!strcmp(r->groups[i].id, blk->args[0])) {
            return cfg_err(error, blk, "duplicate group \"%s\" in repository \"%s\"",
                           blk->args[0], r->name);
        }
    }
    memset(&g, 0, sizeof(g));
    g.id = strdup(blk->args[0]);
    g.meta = 1;
    g.editable = editable;
    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];

        if (n->block) {
            rd_group_free(&g);
            return cfg_err(error, n, "unexpected block in group");
        }
        if (!strcmp(n->name, "type")) {
            if (n->nargs != 1 || (strcmp(n->args[0], "meta") && strcmp(n->args[0], "semantic"))) {
                rd_group_free(&g);
                return cfg_err(error, n, "type must be meta or semantic");
            }
            g.meta = !strcmp(n->args[0], "meta");
        } else if (!strcmp(n->name, "name") || !strcmp(n->name, "description") ||
                   !strcmp(n->name, "version")) {
            char **f = !strcmp(n->name, "name") ? &g.name
                       : !strcmp(n->name, "description") ? &g.description : &g.version;
            free(*f);
            *f = cfg_join_args(n);
        } else if (!strcmp(n->name, "packages")) {
            for (k = 0; k < n->nargs; k++) {
                char **gp = (char **)realloc(g.packages, (g.npackages + 1) * sizeof(char *));
                if (!gp) {
                    rd_group_free(&g);
                    return cfg_err(error, n, "out of memory");
                }
                g.packages = gp;
                g.packages[g.npackages++] = strdup(n->args[k]);
            }
        } else {
            rd_group_free(&g);
            return cfg_err(error, n, "unknown group directive \"%s\"", n->name);
        }
    }
    if (!g.version) {
        g.version = strdup("1");
    }
    if (g.version && !repolib_storage_version_valid(g.version)) {
        rd_group_free(&g);
        return cfg_err(error, blk, "group \"%s\": invalid version", blk->args[0]);
    }
    for (k = 0; k < g.npackages; k++) {
        if (!g.packages[k] || !repolib_storage_name_valid(g.packages[k])) {
            rd_group_free(&g);
            return cfg_err(error, blk, "group \"%s\": invalid package name", blk->args[0]);
        }
    }
    grown = (rd_group_t *)realloc(r->groups, (r->ngroups + 1) * sizeof(*grown));
    if (!grown || !g.id || !g.version) {
        rd_group_free(&g);
        return cfg_err(error, blk, "out of memory");
    }
    r->groups = grown;
    r->groups[r->ngroups++] = g;
    return 0;
}

static int cfg_repository(const rc_conf_node_t *blk, rd_config_t *cfg, char **error)
{
    rd_repo_cfg_t r;
    rd_repo_cfg_t *grown;
    const char *path = NULL;
    size_t i;

    if (blk->nargs != 1 || !cfg_name_ok(blk->args[0])) {
        return cfg_err(error, blk, "expected \"repository <name> { ... }\" with a simple name");
    }
    if (rd_config_repo(cfg, blk->args[0])) {
        return cfg_err(error, blk, "duplicate repository \"%s\"", blk->args[0]);
    }
    memset(&r, 0, sizeof(r));
    r.start_from = -1;
    r.name = strdup(blk->args[0]);
    r.origin = strdup(blk->file ? blk->file : "");
    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];

        if (n->block && !strcmp(n->name, "group")) {
            if (cfg_group(n, 0, &r, error) != 0) {
                rd_repo_cfg_free(&r);
                return -1;
            }
            continue;
        }
        if (n->block) {
            return cfg_err(error, n, "unexpected block in repository");
        }
        if (!n->nargs) {
            return cfg_err(error, n, "directive \"%s\" needs an argument", n->name);
        }
        if (!strcmp(n->name, "format")) {
            free(r.format);
            r.format = strdup(n->args[0]);
        } else if (!strcmp(n->name, "path")) {
            path = n->args[0];
        } else if (!strcmp(n->name, "start_from")) {
            if ((r.start_from = rd_start_parse(n->args[0])) < 0) {
                return cfg_err(error, n, "start_from expects auto|metadata|pool");
            }
        } else {
            char *v = cfg_join_args(n);
            char **gk = (char **)realloc(r.keys, (r.nattrs + 1) * sizeof(char *));
            char **gv = gk ? (char **)realloc(r.values, (r.nattrs + 1) * sizeof(char *)) : NULL;
            if (gk) {
                r.keys = gk;
            }
            if (gv) {
                r.values = gv;
            }
            if (!v || !gk || !gv) {
                free(v);
                return cfg_err(error, n, "out of memory");
            }
            r.keys[r.nattrs] = strdup(n->name);
            r.values[r.nattrs] = v;
            r.nattrs++;
        }
    }
    if (!r.format) {
        return cfg_err(error, blk, "repository \"%s\" has no format", r.name);
    }
    if (!path) {
        char *rel = NULL;
        /* default layout: <root>/repos/<name> */
        if (asprintf(&rel, "repos/%s", r.name) < 0) {
            return cfg_err(error, blk, "out of memory");
        }
        r.path = cfg_abs(cfg->root, rel);
        free(rel);
    } else {
        if (strstr(path, "..")) {
            return cfg_err(error, blk, "repository path must not contain \"..\"");
        }
        r.path = cfg_abs(cfg->root, path);
    }
    grown = (rd_repo_cfg_t *)realloc(cfg->repos, (cfg->nrepos + 1) * sizeof(*grown));
    if (!grown || !r.path || !r.name) {
        return cfg_err(error, blk, "out of memory");
    }
    cfg->repos = grown;
    grown[cfg->nrepos++] = r;
    return 0;
}

const rd_repo_cfg_t *rd_config_repo(const rd_config_t *cfg, const char *name)
{
    size_t i;

    for (i = 0; cfg && name && i < cfg->nrepos; i++) {
        if (!strcmp(cfg->repos[i].name, name)) {
            return &cfg->repos[i];
        }
    }
    return NULL;
}

int rd_config_load(const char *path, rd_config_t *cfg, char **error)
{
    rc_conf_node_t *root = NULL;
    size_t i;
    int rc = 0;

    memset(cfg, 0, sizeof(*cfg));
    if (error) {
        *error = NULL;
    }
    cfg->file = strdup(path);
    cfg->root = strdup("/var/lib/repoctl");
    cfg->socket = strdup("/run/repoctld.sock");
    cfg->socket_mode = 0660;
    cfg->max_upload = 4ULL << 30;
    cfg->timeout = 300;
    cfg->render_on_start = RD_RENDER_AUTO;
    cfg->start_from = RD_START_AUTO;
    cfg->log_level = RD_LOG_INFO;
    cfg->workers = 4;
    cfg->max_clients = 128;
    cfg->job_history = 256;
    if (rc_conf_load(path, &root, error) != 0) {
        rd_config_free(cfg);
        return -1;
    }
    /* pass 1: daemon block (root is needed to resolve repository paths) */
    for (i = 0; i < root->nchildren && rc == 0; i++) {
        const rc_conf_node_t *n = root->children[i];
        if (!strcmp(n->name, "daemon")) {
            rc = n->block ? cfg_daemon(n, cfg, error)
                          : cfg_err(error, n, "daemon must be a block");
        }
    }
    for (i = 0; i < root->nchildren && rc == 0; i++) {
        const rc_conf_node_t *n = root->children[i];

        if (!strcmp(n->name, "daemon")) {
            continue;
        } else if (!strcmp(n->name, "modules")) {
            rc = n->block ? cfg_modules(n, cfg, error)
                          : cfg_err(error, n, "modules must be a block");
        } else if (!strcmp(n->name, "repository")) {
            rc = n->block ? cfg_repository(n, cfg, error)
                          : cfg_err(error, n, "repository must be a block");
        } else if (!strcmp(n->name, "groups")) {
            continue; /* pass 3: needs every repository */
        } else if (!strcmp(n->name, "client") || !strcmp(n->name, "server") ||
                   !strcmp(n->name, "auth") || !strcmp(n->name, "users") ||
                   !strcmp(n->name, "roles") || !strcmp(n->name, "acl")) {
            continue; /* sections owned by repoctl / repoctlws */
        } else {
            rc = cfg_err(error, n, "unknown directive \"%s\"", n->name);
        }
    }
    /* pass 3: groups <repo> { group ... } from <repository_dir>/<repo>.groups.conf;
     * only files in repository_dir are editable through GROUP-SET */
    for (i = 0; i < root->nchildren && rc == 0; i++) {
        const rc_conf_node_t *n = root->children[i];
        rd_repo_cfg_t *r = NULL;
        size_t k;
        int editable = 0;

        if (strcmp(n->name, "groups")) {
            continue;
        }
        if (!n->block || n->nargs != 1) {
            rc = cfg_err(error, n, "expected \"groups <repository> { group ... }\"");
            break;
        }
        for (k = 0; k < cfg->nrepos; k++) {
            if (!strcmp(cfg->repos[k].name, n->args[0])) {
                r = &cfg->repos[k];
            }
        }
        if (!r) {
            rc = cfg_err(error, n, "groups for unknown repository \"%s\"", n->args[0]);
            break;
        }
        if (cfg->repository_dir && n->file) {
            char *expect = NULL;
            if (asprintf(&expect, "%s/%s.groups.conf", cfg->repository_dir, r->name) >= 0) {
                editable = !strcmp(expect, n->file);
            }
            free(expect);
        }
        for (k = 0; k < n->nchildren && rc == 0; k++) {
            if (strcmp(n->children[k]->name, "group")) {
                rc = cfg_err(error, n->children[k], "only group blocks are allowed in groups");
            } else {
                rc = cfg_group(n->children[k], editable, r, error);
            }
        }
    }
    if (rc == 0 && cfg->root[0] != '/') {
        rc = cfg_err(error, NULL, "daemon root must be an absolute path");
    }
    for (i = 0; rc == 0 && i < cfg->nrepos; i++) {
        size_t k;
        int found = 0;
        for (k = 0; k < cfg->nmodules; k++) {
            if (!strcmp(cfg->modules[k].name, cfg->repos[i].format)) {
                found = 1;
            }
        }
        if (!found) {
            rc = cfg_err(error, NULL, "repository \"%s\": format \"%s\" is not in modules",
                         cfg->repos[i].name, cfg->repos[i].format);
        }
        for (k = 0; rc == 0 && k < i; k++) {
            if (!strcmp(cfg->repos[k].path, cfg->repos[i].path)) {
                rc = cfg_err(error, NULL, "repositories \"%s\" and \"%s\" share a path",
                             cfg->repos[k].name, cfg->repos[i].name);
            }
        }
    }
    rc_conf_free(root);
    if (rc != 0) {
        rd_config_free(cfg);
    }
    return rc;
}

void rd_config_free(rd_config_t *cfg)
{
    size_t i;

    if (!cfg) {
        return;
    }
    for (i = 0; i < cfg->nmodules; i++) {
        free(cfg->modules[i].name);
        free(cfg->modules[i].path);
    }
    for (i = 0; i < cfg->nrepos; i++) {
        rd_repo_cfg_free(&cfg->repos[i]);
    }
    for (i = 0; i < cfg->nallow_users; i++) {
        free(cfg->allow_users[i]);
    }
    for (i = 0; i < cfg->nallow_groups; i++) {
        free(cfg->allow_groups[i]);
    }
    free(cfg->allow_users);
    free(cfg->allow_groups);
    free(cfg->modules);
    free(cfg->repos);
    free(cfg->file);
    free(cfg->root);
    free(cfg->socket);
    free(cfg->socket_group);
    free(cfg->repository_dir);
    memset(cfg, 0, sizeof(*cfg));
}

int rd_repo_cfg_copy(const rd_repo_cfg_t *src, rd_repo_cfg_t *dst)
{
    size_t i;

    memset(dst, 0, sizeof(*dst));
    dst->start_from = src->start_from;
    dst->name = strdup(src->name);
    dst->format = strdup(src->format);
    dst->path = strdup(src->path);
    dst->origin = strdup(src->origin ? src->origin : "");
    if (src->nattrs) {
        dst->keys = (char **)calloc(src->nattrs, sizeof(char *));
        dst->values = (char **)calloc(src->nattrs, sizeof(char *));
    }
    if (!dst->name || !dst->format || !dst->path || !dst->origin ||
        (src->nattrs && (!dst->keys || !dst->values))) {
        rd_repo_cfg_free(dst);
        return -1;
    }
    dst->nattrs = src->nattrs;
    for (i = 0; i < src->nattrs; i++) {
        dst->keys[i] = strdup(src->keys[i]);
        dst->values[i] = strdup(src->values[i]);
        if (!dst->keys[i] || !dst->values[i]) {
            rd_repo_cfg_free(dst);
            return -1;
        }
    }
    if (src->ngroups) {
        dst->groups = (rd_group_t *)calloc(src->ngroups, sizeof(rd_group_t));
        if (!dst->groups) {
            rd_repo_cfg_free(dst);
            return -1;
        }
        dst->ngroups = src->ngroups;
    }
    for (i = 0; i < src->ngroups; i++) {
        const rd_group_t *g = &src->groups[i];
        rd_group_t *o = &dst->groups[i];
        size_t k;

        o->id = strdup(g->id);
        o->meta = g->meta;
        o->editable = g->editable;
        o->name = g->name ? strdup(g->name) : NULL;
        o->description = g->description ? strdup(g->description) : NULL;
        o->version = strdup(g->version ? g->version : "1");
        o->packages = g->npackages ? (char **)calloc(g->npackages, sizeof(char *)) : NULL;
        if (!o->id || !o->version || (g->npackages && !o->packages)) {
            rd_repo_cfg_free(dst);
            return -1;
        }
        o->npackages = g->npackages;
        for (k = 0; k < g->npackages; k++) {
            if (!(o->packages[k] = strdup(g->packages[k]))) {
                rd_repo_cfg_free(dst);
                return -1;
            }
        }
    }
    return 0;
}

/* Meta groups as the module sees them (repository attributes); semantic
 * groups never reach the module. Calls `fn` for every key/value pair. */
int rd_group_attrs(const rd_repo_cfg_t *r, int (*fn)(void *, const char *, const char *),
                   void *ctx)
{
    char *ids = NULL;
    size_t len = 0;
    size_t i;
    int rc = 0;

    for (i = 0; i < r->ngroups && rc == 0; i++) {
        const rd_group_t *g = &r->groups[i];
        char *key = NULL;
        char *pk = NULL;
        size_t k;
        size_t plen = 0;

        if (!g->meta) {
            continue;
        }
        {
            char *grown = (char *)realloc(ids, len + strlen(g->id) + 2);
            if (!grown) {
                free(ids);
                return -1;
            }
            ids = grown;
        }
        len += (size_t)sprintf(ids + len, "%s%s", len ? " " : "", g->id);
        for (k = 0; k < g->npackages; k++) {
            plen += strlen(g->packages[k]) + 1;
        }
        pk = (char *)calloc(plen + 1, 1);
        for (k = 0; pk && k < g->npackages; k++) {
            strcat(pk, k ? " " : "");
            strcat(pk, g->packages[k]);
        }
        if (!pk) {
            free(ids);
            return -1;
        }
        if (asprintf(&key, "group.%s.name", g->id) >= 0) {
            rc |= fn(ctx, key, g->name && *g->name ? g->name : g->id);
            free(key);
        }
        if (g->description && asprintf(&key, "group.%s.description", g->id) >= 0) {
            rc |= fn(ctx, key, g->description);
            free(key);
        }
        if (asprintf(&key, "group.%s.version", g->id) >= 0) {
            rc |= fn(ctx, key, g->version ? g->version : "1");
            free(key);
        }
        if (asprintf(&key, "group.%s.packages", g->id) >= 0) {
            rc |= fn(ctx, key, pk);
            free(key);
        }
        free(pk);
    }
    if (rc == 0 && ids) {
        rc = fn(ctx, "groups", ids);
    }
    free(ids);
    return rc;
}

static int rd_group_meta_equal(const rd_group_t *a, const rd_group_t *b)
{
    size_t k;

    if (strcmp(a->id, b->id) || a->meta != b->meta || a->npackages != b->npackages ||
        strcmp(a->name ? a->name : "", b->name ? b->name : "") ||
        strcmp(a->description ? a->description : "", b->description ? b->description : "") ||
        strcmp(a->version ? a->version : "", b->version ? b->version : "")) {
        return 0;
    }
    for (k = 0; k < a->npackages; k++) {
        if (strcmp(a->packages[k], b->packages[k])) {
            return 0;
        }
    }
    return 1;
}

void rd_repo_cfg_free(rd_repo_cfg_t *cfg)
{
    size_t i;

    for (i = 0; i < cfg->nattrs; i++) {
        free(cfg->keys ? cfg->keys[i] : NULL);
        free(cfg->values ? cfg->values[i] : NULL);
    }
    free(cfg->keys);
    free(cfg->values);
    free(cfg->name);
    free(cfg->format);
    free(cfg->path);
    free(cfg->origin);
    for (i = 0; i < cfg->ngroups; i++) {
        rd_group_free(&cfg->groups[i]);
    }
    free(cfg->groups);
    memset(cfg, 0, sizeof(*cfg));
}

int rd_repo_cfg_attrs_equal(const rd_repo_cfg_t *a, const rd_repo_cfg_t *b)
{
    size_t i;

    size_t ga = 0;
    size_t gb = 0;

    /* meta groups are rendered by the module: they count as attributes */
    for (;;) {
        while (ga < a->ngroups && !a->groups[ga].meta) {
            ga++;
        }
        while (gb < b->ngroups && !b->groups[gb].meta) {
            gb++;
        }
        if (ga >= a->ngroups || gb >= b->ngroups) {
            if (ga < a->ngroups || gb < b->ngroups) {
                return 0;
            }
            break;
        }
        if (!rd_group_meta_equal(&a->groups[ga], &b->groups[gb])) {
            return 0;
        }
        ga++;
        gb++;
    }
    if (a->nattrs != b->nattrs) {
        return 0;
    }
    for (i = 0; i < a->nattrs; i++) {
        if (strcmp(a->keys[i], b->keys[i]) || strcmp(a->values[i], b->values[i])) {
            return 0;
        }
    }
    return 1;
}

/* Everything a reload may change without re-creating the repository object:
 * attributes and every group (semantic ones included). */
const char *rd_start_str(int mode)
{
    switch (mode) {
    case RD_START_METADATA: return "metadata";
    case RD_START_POOL: return "pool";
    default: return "auto";
    }
}

int rd_start_parse(const char *s)
{
    if (!strcmp(s, "auto")) {
        return RD_START_AUTO;
    }
    if (!strcmp(s, "metadata")) {
        return RD_START_METADATA;
    }
    if (!strcmp(s, "pool")) {
        return RD_START_POOL;
    }
    return -1;
}

int rd_repo_cfg_same(const rd_repo_cfg_t *a, const rd_repo_cfg_t *b)
{
    size_t i;

    if (!rd_repo_cfg_attrs_equal(a, b) || a->ngroups != b->ngroups ||
        a->start_from != b->start_from ||
        strcmp(a->origin ? a->origin : "", b->origin ? b->origin : "")) {
        return 0;
    }
    for (i = 0; i < a->ngroups; i++) {
        if (!rd_group_meta_equal(&a->groups[i], &b->groups[i]) ||
            a->groups[i].editable != b->groups[i].editable) {
            return 0;
        }
    }
    return 1;
}
