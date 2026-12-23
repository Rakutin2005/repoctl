#ifndef REPOLIB_DEPENDENCY_H
#define REPOLIB_DEPENDENCY_H

#include "repolib/types.h"

/*
 * Dependency queries are explicit: the caller names a record and, optionally,
 * a concrete version from that record's version line. NULL version means the
 * best (first) version in the line.
 */

int repolib_repository_dependencies(const repolib_repository_t *repository,
                                    const char *name,
                                    const package_meta_ver_t *version,
                                    package_dependency_t ***out, size_t *count);
void repolib_repository_dependencies_free(package_dependency_t **dependencies,
                                          size_t count);

int repolib_repository_missing(const repolib_repository_t *repository,
                               const package_dependency_t *dependency,
                               int *out);
int repolib_repository_satisfies(const repolib_repository_t *repository,
                                 const char *name,
                                 const package_meta_ver_t *version,
                                 const package_dependency_t *dependency,
                                 int *out);

#endif /* REPOLIB_DEPENDENCY_H */
