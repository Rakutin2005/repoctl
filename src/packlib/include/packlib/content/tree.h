#ifndef PACKLIB_CONTENT_TREE_H
#define PACKLIB_CONTENT_TREE_H

#include "packlib/types.h"

/*
 * Path based access to the package content tree.
 *
 * packlib_package_content_import() creates `path` (absolute or relative to the
 * package root) with all missing parent directories. `data` may be NULL for
 * metadata-only entries (file lists parsed from a package header).
 */
int packlib_package_content_import(package_t *package, const char *path,
                                   const packlib_stat_t *stat,
                                   const void *data, size_t size);

/*
 * Visit every node below the root in depth-first pre-order. `path` is
 * absolute ("/usr/bin/tool"); `size` is the stored data size. A non-zero
 * return value of `visit` stops the walk and is returned.
 */
typedef int (*packlib_content_visit_fn)(void *ctx, const char *path,
                                        const packlib_stat_t *stat, size_t size);
int packlib_package_content_walk(const package_t *package,
                                 packlib_content_visit_fn visit, void *ctx);

/* Number of nodes below the root (directories included). */
size_t packlib_package_content_count(const package_t *package);

#endif /* PACKLIB_CONTENT_TREE_H */
