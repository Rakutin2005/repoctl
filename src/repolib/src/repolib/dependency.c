#include "repolib/dependency.h"

#include "internal.h"

#include "packlib/dependency.h"

#include <stdlib.h>

int repolib_repository_dependencies(const repolib_repository_t *repository,
                                    const char *name,
                                    const package_meta_ver_t *version,
                                    package_dependency_t ***out, size_t *count)
{
    repolib_package_record_t *record;
    repolib_version_node_t *node;
    package_dependency_t **list;
    size_t index;
    size_t total;

    if (!repository || !name || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    record = rp_record_find(repository, name);
    if (!record) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    node = rp_version_select(record, version);
    if (!node || !node->package) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    total = node->package->ndeps;
    if (!total) {
        return REPOLIB_OK;
    }
    list = (package_dependency_t **)calloc(total, sizeof(*list));
    if (!list) {
        return REPOLIB_ERR_NOMEM;
    }
    for (index = 0; index < total; index++) {
        list[index] = (package_dependency_t *)malloc(sizeof(**list));
        if (!list[index]) {
            repolib_repository_dependencies_free(list, index);
            return REPOLIB_ERR_NOMEM;
        }
        if (rp_dependency_copy(&node->package->deps[index], list[index]) != REPOLIB_OK) {
            free(list[index]);
            list[index] = NULL;
            repolib_repository_dependencies_free(list, index);
            return REPOLIB_ERR_NOMEM;
        }
    }
    *out = list;
    *count = total;
    return REPOLIB_OK;
}

void repolib_repository_dependencies_free(package_dependency_t **dependencies,
                                          size_t count)
{
    size_t index;

    if (!dependencies) {
        return;
    }
    for (index = 0; index < count; index++) {
        rp_dependency_free(dependencies[index]);
        free(dependencies[index]);
    }
    free(dependencies);
}

int repolib_repository_missing(const repolib_repository_t *repository,
                               const package_dependency_t *dependency,
                               int *out)
{
    repolib_package_record_t *record;
    repolib_version_node_t *node;
    int satisfied = 0;

    if (!repository || !dependency || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    record = rp_resolve(repository, dependency);
    (void)node;
    satisfied = record != NULL;
    *out = satisfied ? 0 : 1;
    return REPOLIB_OK;
}

int repolib_repository_satisfies(const repolib_repository_t *repository,
                                 const char *name,
                                 const package_meta_ver_t *version,
                                 const package_dependency_t *dependency,
                                 int *out)
{
    repolib_package_record_t *record;
    repolib_version_node_t *node;

    if (!repository || !name || !dependency || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    record = rp_record_find(repository, name);
    if (!record) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    node = rp_version_select(record, version);
    if (!node || !node->package) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    *out = packlib_package_dependency_satisfies(node->package, dependency) ? 1 : 0;
    return REPOLIB_OK;
}
