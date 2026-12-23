#define _GNU_SOURCE
#include "repoctl_mc.h"

#include "repolib/registry.h"
#include "repolib/repository.h"

#include <stdlib.h>
#include <string.h>

/*
 * Package groups arrive as repository attributes (written by repoctld from
 * its configuration; only groups of type "meta" are passed to modules):
 *
 *   groups                  space separated ids, configuration order
 *   group.<id>.name         display name          (default: id)
 *   group.<id>.description  text                  (default: "")
 *   group.<id>.version      meta-package version  (default: "1")
 *   group.<id>.packages     space separated member package names
 */

static int mc_group_id_valid(const char *id)
{
    const char *p;

    if (!id || !((*id >= 'a' && *id <= 'z') || (*id >= '0' && *id <= '9'))) {
        return 0;
    }
    for (p = id; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '.' ||
              *p == '_' || *p == '+' || *p == '-')) {
            return 0;
        }
    }
    return 1;
}

static const char *mc_group_attr(const repolib_repository_t *repo, const char *id,
                                 const char *field, const char *def)
{
    mc_buf_t key;
    const char *v;

    mc_buf_init(&key);
    mc_buf_printf(&key, "group.%s.%s", id, field);
    v = key.failed ? NULL : repolib_repository_attr_get(repo, key.data);
    mc_buf_free(&key);
    return v && *v ? v : def;
}

static int mc_has_record(const repolib_repository_t *repo, const char *name)
{
    repolib_package_record_t *rec = NULL;

    return repolib_repository_record_find(repo, name, &rec) == REPOLIB_OK && rec;
}

static int mc_group_members(const repolib_repository_t *repo, const char *list,
                            mc_group_t *g)
{
    char *copy = strdup(list ? list : "");
    char *save = NULL;
    char *tok;
    size_t j;

    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    for (tok = strtok_r(copy, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
        char **grown;
        int dup = 0;

        if (!mc_has_record(repo, tok)) {
            continue; /* unknown names are skipped */
        }
        for (j = 0; j < g->npackages && !dup; j++) {
            dup = !strcmp(g->packages[j], tok);
        }
        if (dup) {
            continue;
        }
        grown = realloc(g->packages, (g->npackages + 1) * sizeof(*grown));
        if (!grown) {
            free(copy);
            return PACKLIB_ERR_NOMEM;
        }
        g->packages = grown;
        g->packages[g->npackages] = strdup(tok);
        if (!g->packages[g->npackages]) {
            free(copy);
            return PACKLIB_ERR_NOMEM;
        }
        g->npackages++;
    }
    free(copy);
    return PACKLIB_OK;
}

int mc_groups_load(const repolib_repository_t *repo, mc_groups_t *out)
{
    const char *ids;
    char *copy;
    char *save = NULL;
    char *tok;
    int rc = PACKLIB_OK;

    if (!out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    ids = repo ? repolib_repository_attr_get(repo, "groups") : NULL;
    if (!ids || !*ids) {
        return PACKLIB_OK;
    }
    copy = strdup(ids);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    for (tok = strtok_r(copy, " \t", &save); tok && rc == PACKLIB_OK;
         tok = strtok_r(NULL, " \t", &save)) {
        mc_group_t *grown;
        mc_group_t *g;
        size_t j;
        int dup = 0;

        if (!mc_group_id_valid(tok)) {
            continue;
        }
        for (j = 0; j < out->count && !dup; j++) {
            dup = !strcmp(out->items[j].id, tok);
        }
        if (dup) {
            continue;
        }
        grown = realloc(out->items, (out->count + 1) * sizeof(*grown));
        if (!grown) {
            rc = PACKLIB_ERR_NOMEM;
            break;
        }
        out->items = grown;
        g = &out->items[out->count++];
        memset(g, 0, sizeof(*g));
        g->id = strdup(tok);
        g->name = strdup(mc_group_attr(repo, tok, "name", tok));
        g->description = strdup(mc_group_attr(repo, tok, "description", ""));
        g->version = strdup(mc_group_attr(repo, tok, "version", "1"));
        if (!g->id || !g->name || !g->description || !g->version) {
            rc = PACKLIB_ERR_NOMEM;
            break;
        }
        rc = mc_group_members(repo, mc_group_attr(repo, tok, "packages", ""), g);
    }
    free(copy);
    if (rc != PACKLIB_OK) {
        mc_groups_free(out);
    }
    return rc;
}

void mc_groups_free(mc_groups_t *groups)
{
    size_t i;
    size_t j;

    if (!groups) {
        return;
    }
    for (i = 0; i < groups->count; i++) {
        mc_group_t *g = &groups->items[i];

        for (j = 0; j < g->npackages; j++) {
            free(g->packages[j]);
        }
        free(g->packages);
        free(g->id);
        free(g->name);
        free(g->description);
        free(g->version);
    }
    free(groups->items);
    memset(groups, 0, sizeof(*groups));
}

int mc_group_has(const mc_group_t *group, const char *name)
{
    size_t j;

    for (j = 0; group && name && j < group->npackages; j++) {
        if (!strcmp(group->packages[j], name)) {
            return 1;
        }
    }
    return 0;
}
