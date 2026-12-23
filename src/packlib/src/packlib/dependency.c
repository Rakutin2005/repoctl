#include "packlib/dependency.h"

#include "model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int packlib_package_dependency_add(package_t *package, const package_t *dependency)
{
    char *ver;
    char *range;
    int rc;

    if (!package || !dependency) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    ver = pk_ver_format(&dependency->version);
    if (!ver) {
        return PACKLIB_ERR_NOMEM;
    }
    range = (char *)malloc(strlen(ver) + 2);
    if (!range) {
        free(ver);
        return PACKLIB_ERR_NOMEM;
    }
    sprintf(range, "=%s", ver);
    free(ver);
    rc = pk_dep_add(package, dependency->name ? dependency->name : "", range,
                    dependency->arch);
    free(range);
    return rc;
}

int packlib_package_dependency_discover(const package_t *package, const package_t *candidate)
{
    size_t i;
    int added = 0;

    if (!package || !candidate) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < candidate->ndeps; i++) {
        const package_dependency_t *dep = &candidate->deps[i];
        if (pk_dep_satisfied(package, dep)) {
            if (pk_dep_add_ex((package_t *)package, dep->kind, dep->name,
                              dep->version_range, dep->arch,
                              dep->flags) == PACKLIB_OK) {
                added++;
            }
        }
    }
    return added;
}

int packlib_package_dependency_remove(package_t *package, const package_t *dependency)
{
    size_t i;

    if (!package || !dependency) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < package->ndeps; i++) {
        package_dependency_t *d = &package->deps[i];
        int same_name = !strcmp(d->name, dependency->name ? dependency->name : "");
        int same_arch = d->arch == dependency->arch;

        if (same_name && same_arch && d->kind == PACKLIB_DEP_REQUIRES) {
            free(d->name);
            free(d->version_range);
            memmove(&package->deps[i], &package->deps[i + 1],
                    (package->ndeps - i - 1) * sizeof(*package->deps));
            package->ndeps--;
            return PACKLIB_OK;
        }
    }
    return PACKLIB_ERR_NOT_FOUND;
}

int packlib_package_dependency_list(const package_t *package,
                                    package_dependency_t **deps, size_t *count)
{
    package_dependency_t *out;
    size_t i;

    if (!package || !deps || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    out = package->ndeps
        ? (package_dependency_t *)calloc(package->ndeps, sizeof(*out))
        : NULL;
    if (package->ndeps && !out) {
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < package->ndeps; i++) {
        out[i].name = pk_strdup(package->deps[i].name ? package->deps[i].name : "");
        out[i].version_range = pk_strdup(package->deps[i].version_range
                                         ? package->deps[i].version_range : "");
        out[i].arch = package->deps[i].arch;
        out[i].kind = package->deps[i].kind;
        out[i].flags = package->deps[i].flags;
        if (!out[i].name || !out[i].version_range) {
            packlib_package_dependency_list_free(out, i + 1);
            return PACKLIB_ERR_NOMEM;
        }
    }
    *deps = out;
    *count = package->ndeps;
    return PACKLIB_OK;
}

void packlib_package_dependency_list_free(package_dependency_t *deps, size_t count)
{
    size_t i;

    if (!deps) {
        return;
    }
    for (i = 0; i < count; i++) {
        free(deps[i].name);
        free(deps[i].version_range);
    }
    free(deps);
}

int packlib_package_dependency_count(const package_t *package, size_t *count)
{
    if (!package || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *count = package->ndeps;
    return PACKLIB_OK;
}

int packlib_package_dependency_satisfies(const package_t *package,
                                         const package_dependency_t *dependency)
{
    return package && dependency && pk_dep_satisfied(package, dependency);
}

void packlib_package_dependency_clear(package_t *package)
{
    if (package) {
        pk_dep_clear(package);
    }
}

int packlib_package_relation_add(package_t *package, packlib_dep_kind_t kind,
                                 const char *name, const char *version_range,
                                 package_architecture_t arch, unsigned flags)
{
    if (!package || !name || !*name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    return pk_dep_add_ex(package, kind, name, version_range, arch, flags);
}

int packlib_package_relation_count(const package_t *package, packlib_dep_kind_t kind,
                                   size_t *count)
{
    size_t i;
    size_t n = 0;

    if (!package || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < package->ndeps; i++) {
        if (package->deps[i].kind == kind) {
            n++;
        }
    }
    *count = n;
    return PACKLIB_OK;
}

int packlib_dependency_range_split(const char *version_range, int *op,
                                   const char **version)
{
    int o = 0;
    const char *v = "";

    if (!op || !version) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    pk_range_split(version_range, &o, &v);
    *op = o;
    *version = v;
    return PACKLIB_OK;
}

const char *packlib_dep_kind_str(packlib_dep_kind_t kind)
{
    switch (kind) {
    case PACKLIB_DEP_REQUIRES: return "requires";
    case PACKLIB_DEP_PROVIDES: return "provides";
    case PACKLIB_DEP_CONFLICTS: return "conflicts";
    case PACKLIB_DEP_OBSOLETES: return "obsoletes";
    case PACKLIB_DEP_RECOMMENDS: return "recommends";
    case PACKLIB_DEP_SUGGESTS: return "suggests";
    case PACKLIB_DEP_SUPPLEMENTS: return "supplements";
    case PACKLIB_DEP_ENHANCES: return "enhances";
    case PACKLIB_DEP_REPLACES: return "replaces";
    case PACKLIB_DEP_BREAKS: return "breaks";
    case PACKLIB_DEP_OPTIONAL: return "optional";
    case PACKLIB_DEP_BUILD_REQUIRES: return "build-requires";
    }
    return "unknown";
}
