#define _GNU_SOURCE
#include "repolib/index.h"
#include "repolib/registry.h"
#include "repolib/repository.h"
#include "repolib/storage.h"

#include "internal.h"

#include "packlib/attr.h"
#include "packlib/package.h"
#include "packlib/package/file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct rp_known {
    const char *location;
    const package_t *package;
    int used;
} rp_known_t;

typedef struct rp_sync {
    const package_parser_t *parser;
    repolib_repository_t *out;
    rp_known_t *known;
    size_t nknown;
    repolib_sync_stats_t *stats;
    int rc;
} rp_sync_t;

static int rp_known_cmp(const void *a, const void *b)
{
    return strcmp(((const rp_known_t *)a)->location, ((const rp_known_t *)b)->location);
}

static int rp_sync_add(repolib_repository_t *repository, const package_t *package)
{
    repolib_package_record_t *record = NULL;
    repolib_version_node_t *node = NULL;
    int rc;

    rc = repolib_repository_record_find(repository, package->name, &record);
    if (rc != REPOLIB_OK || !record) {
        rc = repolib_repository_record_add(repository, package->name, &record);
        if (rc != REPOLIB_OK) {
            return rc;
        }
    }
    rc = repolib_version_node_create(package, REPOLIB_ENTRY_CLONE_PACKAGE, &node);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    rc = repolib_version_line_insert_sorted(record, node);
    if (rc != REPOLIB_OK) {
        repolib_version_node_free(node);
    }
    return rc;
}

static int rp_sync_visit(void *ctx, const repolib_storage_item_t *item)
{
    rp_sync_t *s = (rp_sync_t *)ctx;
    rp_known_t key;
    rp_known_t *hit = NULL;
    package_t pkg;
    char size[32];

    if (item->disabled) {
        return 0;
    }
    s->stats->files++;
    if (s->nknown) {
        key.location = item->relpath;
        hit = (rp_known_t *)bsearch(&key, s->known, s->nknown, sizeof(*s->known),
                                    rp_known_cmp);
    }
    snprintf(size, sizeof(size), "%llu", item->size);
    if (hit && !hit->used) {
        const char *isize = packlib_package_attr_get(hit->package, REPOLIB_ATTR_FILE_SIZE);
        if (isize && !strcmp(isize, size)) {
            hit->used = 1;
            s->stats->indexed++;
            s->rc = rp_sync_add(s->out, hit->package);
            return s->rc != REPOLIB_OK;
        }
    }
    pkg = packlib_package_fload(s->parser, item->abspath);
    if (!pkg.name || !*pkg.name) {
        s->stats->invalid++;
        packlib_package_destroy(&pkg);
        return 0;
    }
    s->stats->parsed++;
    packlib_package_attr_set(&pkg, REPOLIB_ATTR_LOCATION, item->relpath);
    packlib_package_attr_set(&pkg, REPOLIB_ATTR_FILE_SIZE, size);
    s->rc = rp_sync_add(s->out, &pkg);
    packlib_package_destroy(&pkg);
    return s->rc != REPOLIB_OK;
}

/* Every package of `index` with a location, sorted by location. */
static int rp_known_collect(const repolib_repository_t *index, rp_known_t **out, size_t *n)
{
    repolib_package_record_t **records = NULL;
    size_t count = 0;
    size_t cap = 0;
    rp_known_t *known = NULL;
    size_t i;
    int rc;

    *out = NULL;
    *n = 0;
    rc = repolib_repository_records(index, &records, &count);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    for (i = 0; i < count && rc == REPOLIB_OK; i++) {
        const repolib_version_node_t *v;

        for (v = records[i]->head; v; v = v->next) {
            const char *loc = v->package
                                  ? packlib_package_attr_get(v->package, REPOLIB_ATTR_LOCATION)
                                  : NULL;
            if (!loc) {
                continue;
            }
            if (*n == cap) {
                void *grown = rp_grow(known, &cap, *n + 1, sizeof(*known));
                if (!grown) {
                    rc = REPOLIB_ERR_NOMEM;
                    break;
                }
                known = (rp_known_t *)grown;
            }
            known[*n].location = loc;
            known[*n].package = v->package;
            known[*n].used = 0;
            (*n)++;
        }
    }
    repolib_repository_records_free(records);
    if (rc != REPOLIB_OK) {
        free(known);
        *n = 0;
        return rc;
    }
    if (*n) {
        qsort(known, *n, sizeof(*known), rp_known_cmp);
    }
    *out = known;
    return REPOLIB_OK;
}

int repolib_repository_sync(const package_parser_t *parser, const char *dir,
                            unsigned flags, repolib_repository_t **out,
                            repolib_sync_stats_t *stats)
{
    repolib_sync_stats_t local;
    repolib_repository_t *index = NULL;
    rp_sync_t s;
    const char *base;
    size_t i;
    int rc;

    if (!parser || !dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!stats) {
        stats = &local;
    }
    memset(stats, 0, sizeof(*stats));
    memset(&s, 0, sizeof(s));
    s.parser = parser;
    s.stats = stats;
    if (!(flags & REPOLIB_SYNC_FULL)) {
        rc = repolib_repository_index(parser, dir, &index);
        if (rc == REPOLIB_OK) {
            stats->has_index = 1;
            rc = rp_known_collect(index, &s.known, &s.nknown);
            if (rc != REPOLIB_OK) {
                repolib_repository_destroy(index);
                return rc;
            }
        } else if (rc != REPOLIB_ERR_NOT_FOUND && rc != REPOLIB_ERR_NOT_IMPLEMENTED) {
            /* unreadable metadata: fall back to the package files */
            index = NULL;
        }
    }
    base = strrchr(dir, '/');
    base = base && base[1] ? base + 1 : dir;
    rc = repolib_repository_create(base, &s.out);
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(s.out, parser);
        rc = repolib_repository_attr_set(s.out, REPOLIB_ATTR_RENDER_BASE, dir);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_storage_scan(dir, rp_sync_visit, &s);
        if (s.rc != REPOLIB_OK) {
            rc = s.rc;
        }
    }
    for (i = 0; i < s.nknown; i++) {
        stats->stale += !s.known[i].used;
    }
    stats->changed = !stats->has_index || stats->parsed || stats->stale;
    free(s.known);
    repolib_repository_destroy(index);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(s.out);
        return rc;
    }
    *out = s.out;
    return REPOLIB_OK;
}
