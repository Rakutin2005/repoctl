#ifndef PACKLIB_DEPENDENCY_H
#define PACKLIB_DEPENDENCY_H

#include "packlib/types.h"

int packlib_package_dependency_add(package_t *package, const package_t *dependency);
int packlib_package_dependency_discover(const package_t *package, const package_t *candidate);
int packlib_package_dependency_remove(package_t *package, const package_t *dependency);

int packlib_package_dependency_list(const package_t *package, package_dependency_t **deps, size_t *count);
void packlib_package_dependency_list_free(package_dependency_t *deps, size_t count);
int packlib_package_dependency_count(const package_t *package, size_t *count);
int packlib_package_dependency_satisfies(const package_t *package, const package_dependency_t *dependency);
void packlib_package_dependency_clear(package_t *package);

/*
 * Relations of any kind (requires/provides/conflicts/...). The legacy
 * packlib_package_dependency_* calls above operate on PACKLIB_DEP_REQUIRES
 * entries when they add or remove, and on all entries when they list.
 */
int packlib_package_relation_add(package_t *package, packlib_dep_kind_t kind,
                                 const char *name, const char *version_range,
                                 package_architecture_t arch, unsigned flags);
int packlib_package_relation_count(const package_t *package, packlib_dep_kind_t kind,
                                   size_t *count);
const char *packlib_dep_kind_str(packlib_dep_kind_t kind);

/* op: 0 none, 1 '=', 2 '>=', 3 '<=', 4 '>', 5 '<'; version points into range. */
int packlib_dependency_range_split(const char *version_range, int *op,
                                   const char **version);

#endif /* PACKLIB_DEPENDENCY_H */
