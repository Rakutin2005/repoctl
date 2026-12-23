#ifndef REPOLIB_STORAGE_H
#define REPOLIB_STORAGE_H

#include "repolib/types.h"

/*
 * Static on-disk layout of a repository directory. The filesystem IS the
 * register: there is no state file.
 *
 *   <repo>/pool/<name>/<version>/<file>          enabled package file
 *   <repo>/pool/<name>/<version>.disabled/<file> disabled (kept, not indexed)
 *   <repo>/pool/<name>/<alias> -> <version>      alias (relative symlink)
 *   <repo>/<metadata...>                         rendered by the module
 *
 * <name> may contain '/' (e.g. docker "org/app"); every directory that holds
 * regular files directly is a version directory, its parent path is the name.
 * Names, versions and file names are restricted to a safe character set
 * (see the *_valid helpers) so they can be used in URLs and shell-free paths.
 */

#define REPOLIB_STORAGE_POOL "pool"
#define REPOLIB_STORAGE_DISABLED_SUFFIX ".disabled"

typedef struct repolib_storage_item {
    const char *name;        /* package name (relative to pool/) */
    const char *version;     /* version directory name, suffix stripped */
    const char *file;        /* file name */
    const char *relpath;     /* pool/<name>/<version>[.disabled]/<file> */
    const char *abspath;     /* <repo>/<relpath> */
    int disabled;
    unsigned long long size;
    long long mtime;
    unsigned long long inode;
    unsigned long long device;
} repolib_storage_item_t;

typedef int (*repolib_storage_visit_fn)(void *ctx, const repolib_storage_item_t *item);
typedef int (*repolib_storage_alias_fn)(void *ctx, const char *name,
                                        const char *alias, const char *version);

/*
 * Walk the pool in sorted order. Hidden entries (".*") are skipped.
 * A non-zero return value of `visit` stops the walk and is returned.
 */
int repolib_storage_scan(const char *repo_dir, repolib_storage_visit_fn visit, void *ctx);
int repolib_storage_aliases(const char *repo_dir, repolib_storage_alias_fn visit,
                            void *ctx);

/* 1 if acceptable, 0 otherwise. */
int repolib_storage_name_valid(const char *name);
int repolib_storage_version_valid(const char *version);
int repolib_storage_file_valid(const char *file);

/*
 * Build "<repo>/pool/<name>[/<version>[<suffix>][/<file>]]". Pass NULL for
 * trailing parts that are not needed. *out is malloc()ed; free with
 * repolib_string_free().
 */
int repolib_storage_path(const char *repo_dir, const char *name, const char *version,
                         int disabled, const char *file, char **out);

#endif /* REPOLIB_STORAGE_H */
