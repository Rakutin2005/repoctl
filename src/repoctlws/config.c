#define _GNU_SOURCE
#include "ws.h"

#include "rc_conf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ws_err(char **error, const rc_conf_node_t *n, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int ws_err(char **error, const rc_conf_node_t *n, const char *fmt, ...)
{
    va_list ap;
    char *msg = NULL;

    if (error && !*error) {
        va_start(ap, fmt);
        if (vasprintf(&msg, fmt, ap) < 0) {
            msg = NULL;
        }
        va_end(ap);
        if (asprintf(error, "%s:%d: %s", n && n->file ? n->file : "<config>", n ? n->line : 0,
                     msg ? msg : "invalid configuration") < 0) {
            *error = NULL;
        }
        free(msg);
    }
    return -1;
}

static int ws_push(char ***arr, size_t *n, const char *v)
{
    char **g = (char **)realloc(*arr, (*n + 1) * sizeof(char *));

    if (!g) {
        return -1;
    }
    *arr = g;
    g[*n] = strdup(v);
    if (!g[*n]) {
        return -1;
    }
    (*n)++;
    return 0;
}

/* "a,b c" -> ["a","b","c"] */
static int ws_push_list(char ***arr, size_t *n, const rc_conf_node_t *node, size_t first,
                        size_t last)
{
    size_t i;

    for (i = first; i < last && i < node->nargs; i++) {
        char *copy = strdup(node->args[i]);
        char *save = NULL;
        char *tok;

        if (!copy) {
            return -1;
        }
        for (tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            if (*tok && ws_push(arr, n, tok) != 0) {
                free(copy);
                return -1;
            }
        }
        free(copy);
    }
    return 0;
}

static char *ws_dup_value(const rc_conf_node_t *blk, const char *name, const char *def)
{
    const char *v = rc_conf_value(blk, name, def);
    return v ? strdup(v) : NULL;
}

static int ws_role_ok(const char *r)
{
    return !strcmp(r, "admin") || !strcmp(r, "maintainer") || !strcmp(r, "reader");
}

static int ws_cfg_server(const rc_conf_node_t *blk, ws_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        unsigned long long v = 0;

        if (!n->nargs) {
            return ws_err(error, n, "\"%s\" needs an argument", n->name);
        }
        if (!strcmp(n->name, "listen")) {
            if (ws_push(&cfg->listen, &cfg->nlisten, n->args[0]) != 0) {
                return ws_err(error, n, "out of memory");
            }
        } else if (!strcmp(n->name, "repoctld")) {
            free(cfg->repoctld);
    free(cfg->repo_url);
            cfg->repoctld = strdup(n->args[0]);
        } else if (!strcmp(n->name, "max_body")) {
            if (rc_parse_size(n->args[0], &cfg->max_body) != 0) {
                return ws_err(error, n, "invalid size");
            }
        } else if (!strcmp(n->name, "timeout")) {
            if (rc_parse_uint(n->args[0], &v) != 0 || v > 86400) {
                return ws_err(error, n, "invalid timeout");
            }
            cfg->timeout = (unsigned)v;
        } else if (!strcmp(n->name, "max_connections")) {
            if (rc_parse_uint(n->args[0], &v) != 0 || !v || v > 100000) {
                return ws_err(error, n, "invalid max_connections");
            }
            cfg->max_connections = (unsigned)v;
        } else if (!strcmp(n->name, "repo_url")) {
            if (!strstr(n->args[0], "{name}")) {
                return ws_err(error, n, "repo_url must contain {name}");
            }
            free(cfg->repo_url);
            cfg->repo_url = strdup(n->args[0]);
        } else if (!strcmp(n->name, "unix_mode")) {
            cfg->unix_mode = (unsigned)strtoul(n->args[0], NULL, 8);
        } else {
            return ws_err(error, n, "unknown directive \"%s\" in server", n->name);
        }
    }
    return 0;
}

static int ws_cfg_auth(const rc_conf_node_t *blk, ws_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];

        if (!strcmp(n->name, "realm")) {
            free(cfg->realm);
            cfg->realm = ws_dup_value(blk, "realm", "repoctl");
        } else if (!strcmp(n->name, "basic")) {
            cfg->basic = rc_conf_flag(blk, "basic", 1);
            if (cfg->basic < 0) {
                return ws_err(error, n, "basic expects on|off");
            }
        } else if (!strcmp(n->name, "cache")) {
            /* auth { cache <seconds> [max_entries]; } -- 0 disables */
            char *end = NULL;
            unsigned long v = n->nargs ? strtoul(n->args[0], &end, 10) : 0;
            if (!n->nargs || !end || *end || v > 86400) {
                return ws_err(error, n, "cache expects seconds (0..86400) [max entries]");
            }
            cfg->auth_cache = (unsigned)v;
            if (n->nargs > 1) {
                v = strtoul(n->args[1], &end, 10);
                if (!end || *end || v < 1 || v > 1000000) {
                    return ws_err(error, n, "cache: max entries 1..1000000");
                }
                cfg->auth_cache_max = (unsigned)v;
            }
        } else if (!strcmp(n->name, "pam_service")) {
            free(cfg->pam_service);
            cfg->pam_service = NULL;
            if (n->nargs && strcmp(n->args[0], "off")) {
                cfg->pam_service = strdup(n->args[0]);
            }
        } else if (!strcmp(n->name, "oauth") && n->block) {
            const char *leeway = rc_conf_value(n, "leeway", "60");
            size_t k;

            for (k = 0; k < n->nchildren; k++) {
                const char *d = n->children[k]->name;
                if (strcmp(d, "issuer") && strcmp(d, "audience") && strcmp(d, "hs256_secret") &&
                    strcmp(d, "secret") && strcmp(d, "public_key") && strcmp(d, "user_claim") &&
                    strcmp(d, "groups_claim") && strcmp(d, "leeway")) {
                    return ws_err(error, n->children[k], "unknown directive \"%s\" in oauth", d);
                }
            }
            cfg->oauth = 1;
            cfg->oauth_issuer = ws_dup_value(n, "issuer", NULL);
            cfg->oauth_audience = ws_dup_value(n, "audience", NULL);
            cfg->oauth_secret = ws_dup_value(n, "secret", rc_conf_value(n, "hs256_secret", NULL));
            cfg->oauth_public_key = ws_dup_value(n, "public_key", NULL);
            cfg->oauth_user_claim = ws_dup_value(n, "user_claim", "preferred_username");
            cfg->oauth_groups_claim = ws_dup_value(n, "groups_claim", "groups");
            cfg->oauth_leeway = strtol(leeway, NULL, 10);
            if (!cfg->oauth_secret && !cfg->oauth_public_key) {
                return ws_err(error, n, "oauth needs secret or public_key");
            }
        } else if (!strcmp(n->name, "kerberos") && n->block) {
            cfg->kerberos = 1;
            cfg->krb_keytab = ws_dup_value(n, "keytab", NULL);
            cfg->krb_service = ws_dup_value(n, "service", NULL);
            cfg->krb_strip_realm = rc_conf_flag(n, "strip_realm", 1);
        } else {
            return ws_err(error, n, "unknown directive \"%s\" in auth", n->name);
        }
    }
    return 0;
}

static int ws_cfg_users(const rc_conf_node_t *blk, ws_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        ws_user_t u;
        ws_user_t *grown;
        size_t k;

        if (strcmp(n->name, "user") || !n->block || n->nargs != 1) {
            return ws_err(error, n, "expected \"user <name> { ... }\"");
        }
        memset(&u, 0, sizeof(u));
        u.name = strdup(n->args[0]);
        for (k = 0; k < n->nchildren; k++) {
            const rc_conf_node_t *d = n->children[k];
            if (!strcmp(d->name, "password") && d->nargs == 1) {
                u.password_hash = strdup(d->args[0]);
            } else if (!strcmp(d->name, "roles")) {
                size_t r;
                ws_push_list(&u.roles, &u.nroles, d, 0, d->nargs);
                for (r = 0; r < u.nroles; r++) {
                    if (!ws_role_ok(u.roles[r])) {
                        return ws_err(error, d, "unknown role \"%s\"", u.roles[r]);
                    }
                }
            } else if (!strcmp(d->name, "groups")) {
                ws_push_list(&u.groups, &u.ngroups, d, 0, d->nargs);
            } else {
                return ws_err(error, d, "unknown directive \"%s\" in user", d->name);
            }
        }
        grown = (ws_user_t *)realloc(cfg->users, (cfg->nusers + 1) * sizeof(*grown));
        if (!grown) {
            return ws_err(error, n, "out of memory");
        }
        cfg->users = grown;
        grown[cfg->nusers++] = u;
    }
    return 0;
}

static int ws_cfg_roles(const rc_conf_node_t *blk, ws_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        ws_role_map_t *grown;

        if (!strcmp(n->name, "default") && n->nargs == 1) {
            free(cfg->default_role);
            cfg->default_role = strcmp(n->args[0], "none") ? strdup(n->args[0]) : NULL;
            if (cfg->default_role && !ws_role_ok(cfg->default_role)) {
                return ws_err(error, n, "unknown role \"%s\"", n->args[0]);
            }
            continue;
        }
        if ((strcmp(n->name, "user") && strcmp(n->name, "group")) || n->nargs != 2) {
            return ws_err(error, n, "expected \"user|group <name> <role>;\" or \"default <role>;\"");
        }
        if (!ws_role_ok(n->args[1])) {
            return ws_err(error, n, "unknown role \"%s\"", n->args[1]);
        }
        grown = (ws_role_map_t *)realloc(cfg->maps, (cfg->nmaps + 1) * sizeof(*grown));
        if (!grown) {
            return ws_err(error, n, "out of memory");
        }
        cfg->maps = grown;
        grown[cfg->nmaps].kind = !strcmp(n->name, "user") ? WS_MAP_USER : WS_MAP_GROUP;
        grown[cfg->nmaps].subject = strdup(n->args[0]);
        grown[cfg->nmaps].role = strdup(n->args[1]);
        cfg->nmaps++;
    }
    return 0;
}

/* allow|deny <who> <ops> [repos]; */
static int ws_cfg_acl(const rc_conf_node_t *blk, ws_config_t *cfg, char **error)
{
    size_t i;

    for (i = 0; i < blk->nchildren; i++) {
        const rc_conf_node_t *n = blk->children[i];
        ws_acl_rule_t r;
        ws_acl_rule_t *grown;

        if ((strcmp(n->name, "allow") && strcmp(n->name, "deny")) || n->nargs < 2 ||
            n->nargs > 3) {
            return ws_err(error, n, "expected \"allow|deny <who> <ops> [repos];\"");
        }
        memset(&r, 0, sizeof(r));
        r.allow = !strcmp(n->name, "allow");
        r.who = strdup(n->args[0]);
        if (strcmp(r.who, "*") && strncmp(r.who, "user:", 5) && strncmp(r.who, "group:", 6) &&
            strncmp(r.who, "role:", 5)) {
            return ws_err(error, n, "who must be *, user:<name>, group:<name> or role:<name>");
        }
        ws_push_list(&r.ops, &r.nops, n, 1, 2);
        if (n->nargs == 3) {
            ws_push_list(&r.repos, &r.nrepos, n, 2, 3);
        } else {
            ws_push(&r.repos, &r.nrepos, "*");
        }
        grown = (ws_acl_rule_t *)realloc(cfg->acl, (cfg->nacl + 1) * sizeof(*grown));
        if (!grown) {
            return ws_err(error, n, "out of memory");
        }
        cfg->acl = grown;
        grown[cfg->nacl++] = r;
    }
    return 0;
}

int ws_config_load(const char *path, ws_config_t *cfg, char **error)
{
    rc_conf_node_t *root = NULL;
    size_t i;
    int rc = 0;

    memset(cfg, 0, sizeof(*cfg));
    if (error) {
        *error = NULL;
    }
    cfg->file = strdup(path);
    cfg->repoctld = strdup("/run/repoctld.sock");
    cfg->max_body = 4ULL << 30;
    cfg->timeout = 300;
    cfg->max_connections = 64;
    cfg->unix_mode = 0660;
    cfg->realm = strdup("repoctl");
    cfg->basic = 1;
    cfg->pam_service = strdup("repoctlws");
    cfg->auth_cache = 300;
    cfg->auth_cache_max = 4096;
    cfg->krb_strip_realm = 1;
    if (rc_conf_load(path, &root, error) != 0) {
        ws_config_free(cfg);
        return -1;
    }
    for (i = 0; i < root->nchildren && rc == 0; i++) {
        const rc_conf_node_t *n = root->children[i];

        if (!n->block) {
            rc = ws_err(error, n, "unknown top-level directive \"%s\"", n->name);
        } else if (!strcmp(n->name, "server")) {
            rc = ws_cfg_server(n, cfg, error);
        } else if (!strcmp(n->name, "auth")) {
            rc = ws_cfg_auth(n, cfg, error);
        } else if (!strcmp(n->name, "users")) {
            rc = ws_cfg_users(n, cfg, error);
        } else if (!strcmp(n->name, "roles")) {
            rc = ws_cfg_roles(n, cfg, error);
        } else if (!strcmp(n->name, "acl")) {
            rc = ws_cfg_acl(n, cfg, error);
        } else {
            rc = ws_err(error, n, "unknown block \"%s\"", n->name);
        }
    }
    if (rc == 0 && !cfg->nlisten) {
        ws_push(&cfg->listen, &cfg->nlisten, "127.0.0.1:8080");
    }
    rc_conf_free(root);
    if (rc != 0) {
        ws_config_free(cfg);
    }
    return rc;
}

static void ws_strv_free(char **v, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        free(v[i]);
    }
    free(v);
}

void ws_config_free(ws_config_t *cfg)
{
    size_t i;

    if (!cfg) {
        return;
    }
    ws_strv_free(cfg->listen, cfg->nlisten);
    for (i = 0; i < cfg->nusers; i++) {
        free(cfg->users[i].name);
        free(cfg->users[i].password_hash);
        ws_strv_free(cfg->users[i].roles, cfg->users[i].nroles);
        ws_strv_free(cfg->users[i].groups, cfg->users[i].ngroups);
    }
    for (i = 0; i < cfg->nmaps; i++) {
        free(cfg->maps[i].subject);
        free(cfg->maps[i].role);
    }
    for (i = 0; i < cfg->nacl; i++) {
        free(cfg->acl[i].who);
        ws_strv_free(cfg->acl[i].ops, cfg->acl[i].nops);
        ws_strv_free(cfg->acl[i].repos, cfg->acl[i].nrepos);
    }
    free(cfg->users);
    free(cfg->maps);
    free(cfg->acl);
    free(cfg->file);
    free(cfg->repoctld);
    free(cfg->realm);
    free(cfg->pam_service);
    free(cfg->oauth_issuer);
    free(cfg->oauth_audience);
    free(cfg->oauth_secret);
    free(cfg->oauth_public_key);
    free(cfg->oauth_user_claim);
    free(cfg->oauth_groups_claim);
    free(cfg->krb_keytab);
    free(cfg->krb_service);
    free(cfg->default_role);
    memset(cfg, 0, sizeof(*cfg));
}
