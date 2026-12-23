#define _GNU_SOURCE
#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/package.h"
#include "repolib/bundle.h"
#include "repolib/registry.h"
#include "repolib/repository.h"
#include "repolib/storage.h"

#include <stdlib.h>
#include <string.h>

int mc_repo_add_package(repolib_repository_t *repository, const package_t *package)
{
    repolib_package_record_t *record = NULL;
    repolib_version_node_t *node = NULL;
    int rc;

    if (!repository || !package || !package->name || !*package->name) {
        return REPOLIB_ERR_INVALID_ARG;
    }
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

typedef struct mc_load {
    const package_parser_t *parser;
    mc_parse_file_fn parse;
    repolib_repository_t *repository;
    int rc;
} mc_load_t;

static int mc_load_visit(void *ctx, const repolib_storage_item_t *item)
{
    mc_load_t *l = (mc_load_t *)ctx;
    package_t pkg;
    int rc;

    if (item->disabled) {
        return 0;
    }
    pkg = packlib_package_create(l->parser);
    rc = l->parse(l->parser, item->abspath, &pkg);
    if (rc == PACKLIB_OK && pkg.name && *pkg.name) {
        packlib_package_attr_set(&pkg, "location", item->relpath);
        rc = mc_repo_add_package(l->repository, &pkg);
        if (rc != REPOLIB_OK) {
            l->rc = rc;
        }
    }
    /* unparsable files are skipped: a repository must survive foreign files */
    packlib_package_destroy(&pkg);
    return l->rc != REPOLIB_OK ? 1 : 0;
}

int mc_repo_load_dir(const package_parser_t *parser, const char *dir,
                     mc_parse_file_fn parse, repolib_repository_t **out)
{
    mc_load_t l;
    const char *base;
    int rc;

    if (!parser || !dir || !parse || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    base = strrchr(dir, '/');
    base = base && base[1] ? base + 1 : dir;
    memset(&l, 0, sizeof(l));
    l.parser = parser;
    l.parse = parse;
    rc = repolib_repository_create(base, &l.repository);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    repolib_repository_set_parser(l.repository, parser);
    rc = repolib_storage_scan(dir, mc_load_visit, &l);
    if (l.rc != REPOLIB_OK) {
        rc = l.rc;
    }
    if (rc != REPOLIB_OK && rc != 1) {
        repolib_repository_destroy(l.repository);
        return rc;
    }
    *out = l.repository;
    return REPOLIB_OK;
}

static int mc_record_cmp(const void *a, const void *b)
{
    const repolib_package_record_t *ra = *(const repolib_package_record_t *const *)a;
    const repolib_package_record_t *rb = *(const repolib_package_record_t *const *)b;
    return strcmp(ra->name ? ra->name : "", rb->name ? rb->name : "");
}

int mc_repo_each(const repolib_repository_t *repository, mc_pkg_visit_fn visit, void *ctx)
{
    repolib_package_record_t **records = NULL;
    size_t count = 0;
    size_t i;
    int rc;

    if (!repository || !visit) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    rc = repolib_repository_records(repository, &records, &count);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    if (count) {
        qsort(records, count, sizeof(*records), mc_record_cmp);
    }
    for (i = 0; i < count && rc == REPOLIB_OK; i++) {
        repolib_version_node_t **list = NULL;
        size_t n = 0;
        size_t j;

        if (repolib_version_line_list(records[i], &list, &n) != REPOLIB_OK) {
            continue;
        }
        /* version lines are newest-first: visit oldest first */
        for (j = n; j > 0 && rc == REPOLIB_OK; j--) {
            if (list[j - 1]->package) {
                rc = visit(ctx, list[j - 1]->package);
            }
        }
        repolib_version_line_list_free(list);
    }
    repolib_repository_records_free(records);
    return rc;
}

static int mc_count_visit(void *ctx, const package_t *package)
{
    (void)package;
    (*(size_t *)ctx)++;
    return 0;
}

size_t mc_repo_count(const repolib_repository_t *repository)
{
    size_t n = 0;
    mc_repo_each(repository, mc_count_visit, &n);
    return n;
}

int mc_repo_render(const package_parser_t *parser, const repolib_repository_t *repository,
                   const char *target, mc_render_bundle_fn fill,
                   size_t *size, char **data)
{
    repolib_bundle_t *bundle = NULL;
    int rc;

    if (!repository || !fill || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rc = repolib_bundle_create(&bundle);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    rc = fill(parser, repository, bundle);
    if (rc == REPOLIB_OK) {
        if (!target || !*target) {
            rc = repolib_bundle_mflush(bundle, size, data);
        } else {
            long index = repolib_bundle_find(bundle, target);
            const repolib_bundle_entry_t *e =
                index >= 0 ? repolib_bundle_entry(bundle, (size_t)index) : NULL;

            if (!e || e->kind != REPOLIB_BUNDLE_FILE) {
                rc = REPOLIB_ERR_NOT_FOUND;
            } else {
                *data = (char *)malloc(e->size + 1);
                if (!*data) {
                    rc = REPOLIB_ERR_NOMEM;
                } else {
                    if (e->size) {
                        memcpy(*data, e->data, e->size);
                    }
                    (*data)[e->size] = '\0';
                    *size = e->size;
                }
            }
        }
    }
    repolib_bundle_destroy(bundle);
    return rc;
}

int mc_repo_fflush(const package_parser_t *parser, const repolib_repository_t *repository,
                   const char *dir, mc_render_bundle_fn fill)
{
    repolib_bundle_t *bundle = NULL;
    int rc;

    if (!repository || !dir || !fill) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    rc = repolib_bundle_create(&bundle);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    rc = fill(parser, repository, bundle);
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_fflush(bundle, dir, 0, NULL);
    }
    repolib_bundle_destroy(bundle);
    return rc;
}
