#ifndef REPOLIB_BUNDLE_H
#define REPOLIB_BUNDLE_H

#include "repolib/types.h"

/*
 * A bundle is an explicit, in-memory list of filesystem operations that
 * materialise rendered repository metadata below one directory:
 *
 *   FILE   write `data` to `path` (atomic: temp file + fsync + rename;
 *          skipped when the destination already has identical content)
 *   LINK   make `path` a symlink to `target` (atomic replace)
 *   RANGE  copy `length` bytes at `offset` of `source` (path relative to
 *          the same root) into `path`; skipped when `path` already exists
 *          with the same size -- meant for content-addressed blobs
 *   KEEP   `path` is owned by the repository but not written by this
 *          bundle (e.g. a content-addressed layer stored at upload time):
 *          PRUNE leaves it alone
 *   PRUNE  after every other entry is applied, delete files and symlinks
 *          below directory `path` that this bundle did not produce or keep
 *
 * Atomicity: every FILE/LINK/RANGE is first written to "<path>.rndr-progress"
 * next to its destination (same directory, same filesystem), synced and then
 * renamed over the destination. A reader never sees a partial file; a
 * leftover *.rndr-progress after a crash is removed by the next PRUNE.
 *
 * Entries are applied in insertion order (PRUNE entries last), so a module
 * puts its index file (repomd.xml, Release, ...) after the files it lists.
 *
 * Every path is relative, must not contain "." / ".." components and must
 * not start with '/'. Symlink targets must stay inside the root.
 *
 * The serialized form (repolib_bundle_mflush) is what a module returns from
 * repolib_repository_render(); repolib_bundle_mload parses it back.
 */

typedef enum repolib_bundle_kind {
    REPOLIB_BUNDLE_FILE = 'f',
    REPOLIB_BUNDLE_LINK = 'l',
    REPOLIB_BUNDLE_RANGE = 'r',
    REPOLIB_BUNDLE_PRUNE = 'p',
    REPOLIB_BUNDLE_KEEP = 'k'
} repolib_bundle_kind_t;

#define REPOLIB_BUNDLE_PROGRESS_SUFFIX ".rndr-progress"

typedef struct repolib_bundle_entry {
    repolib_bundle_kind_t kind;
    char *path;
    unsigned char *data;        /* FILE */
    size_t size;                /* FILE */
    unsigned mode;              /* FILE, 0 means 0644 */
    char *target;               /* LINK target or RANGE source */
    unsigned long long offset;  /* RANGE */
    unsigned long long length;  /* RANGE */
} repolib_bundle_entry_t;

typedef struct repolib_bundle repolib_bundle_t;

typedef enum repolib_bundle_flag {
    REPOLIB_BUNDLE_FLAG_NONE = 0,
    /* Validate and report, change nothing on disk. */
    REPOLIB_BUNDLE_FLAG_DRY_RUN = 1u << 0,
    /* Do not fsync written files and directories. */
    REPOLIB_BUNDLE_FLAG_NO_SYNC = 1u << 1
} repolib_bundle_flag_t;

int repolib_bundle_create(repolib_bundle_t **out);
void repolib_bundle_destroy(repolib_bundle_t *bundle);

int repolib_bundle_add_file(repolib_bundle_t *bundle, const char *path,
                            const void *data, size_t size, unsigned mode);
/* Like add_file but takes ownership of a malloc()ed buffer. */
int repolib_bundle_add_file_take(repolib_bundle_t *bundle, const char *path,
                                 void *data, size_t size, unsigned mode);
int repolib_bundle_add_link(repolib_bundle_t *bundle, const char *path,
                            const char *target);
int repolib_bundle_add_range(repolib_bundle_t *bundle, const char *path,
                             const char *source, unsigned long long offset,
                             unsigned long long length);
int repolib_bundle_add_prune(repolib_bundle_t *bundle, const char *dir);
int repolib_bundle_add_keep(repolib_bundle_t *bundle, const char *path);

size_t repolib_bundle_count(const repolib_bundle_t *bundle);
/* Borrowed pointer, valid until the bundle is changed or destroyed. */
const repolib_bundle_entry_t *repolib_bundle_entry(const repolib_bundle_t *bundle,
                                                   size_t index);
/* Index of the FILE/LINK/RANGE/KEEP entry for `path` or -1. */
long repolib_bundle_find(const repolib_bundle_t *bundle, const char *path);

int repolib_bundle_mflush(const repolib_bundle_t *bundle, size_t *size, char **data);
void repolib_bundle_mflush_free(char *data);
int repolib_bundle_mload(const char *data, size_t size, repolib_bundle_t **out);

/*
 * Apply the bundle below `root`. `written` (optional) receives the number of
 * entries that actually changed something on disk.
 */
int repolib_bundle_fflush(const repolib_bundle_t *bundle, const char *root,
                          unsigned flags, size_t *written);

/* 1 if `path` is an acceptable relative bundle path, 0 otherwise. */
int repolib_bundle_path_valid(const char *path);

#endif /* REPOLIB_BUNDLE_H */
