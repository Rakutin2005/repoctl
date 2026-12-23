#ifndef REPOLIB_INDEX_H
#define REPOLIB_INDEX_H

#include "repolib/types.h"

/*
 * Incremental repository maintenance contract.
 *
 * The rendered metadata of a repository (repodata/, dists/, os/, v2/ ...) is
 * the only persistent description of what the repository contains. A caller
 * (repoctld) rebuilds its in-memory register from those final artifacts --
 * never from a private state file and never by re-reading every package.
 *
 * Optional module symbols (missing symbol -> REPOLIB_ERR_NOT_IMPLEMENTED):
 *
 *   repolib_repository_index(parser, dir, &repository)
 *       Reconstruct the register from the metadata rendered below `dir`.
 *       Package files are NOT opened. Every package carries:
 *         name, version, arch, summary, relations (as complete as the
 *         metadata allows; at least requires/provides),
 *         attr "location"   path relative to `dir` (pool/<name>/<ver>/<file>)
 *         attr "file.size"  size of that file in bytes
 *         attr "segment"    "<part> <offset> <length>", repeatable: the
 *                           "beacons" -- byte range of this package's
 *                           fragment in the decompressed content of index
 *                           file <part> (a path relative to `dir`)
 *         attr "alias"      repeatable, when the metadata records aliases
 *       REPOLIB_ERR_NOT_FOUND: nothing has been rendered yet.
 *
 *   repolib_repository_render(parser, repository, NULL, ...)
 *       With repository attribute "render.base" = <dir> the module reuses
 *       fragments: a package with a "segment" for a part is copied from the
 *       current <dir>/<part> after its beacon was verified (repolib_composer);
 *       every other package is rendered from its data. When a beacon does
 *       not match, the module reads the package file <dir>/<location> itself.
 *       Output must be byte-identical to a render without "render.base"
 *       as long as the repository attributes are unchanged; after an
 *       attribute change render once without "render.base" (full render).
 *
 *   repolib_repository_import(parser, dir, file, package, version, flags, &location)
 *       Store the uploaded `file` (already parsed into `package`) in the
 *       repository below `dir` and return the location of the stored package
 *       file (relative to `dir`). Modules that keep a package as more than
 *       one file (docker: content-addressed layers) implement it; otherwise
 *       the caller moves `file` to pool/<name>/<version>/<file name>.
 *       `file` lives on the same filesystem as `dir`; the module may rename
 *       or consume it. REPOLIB_ERR_CONFLICT: version exists and FORCE unset.
 */

#define REPOLIB_ATTR_LOCATION "location"
#define REPOLIB_ATTR_FILE_SIZE "file.size"
#define REPOLIB_ATTR_SEGMENT "segment"
#define REPOLIB_ATTR_ALIAS "alias"
#define REPOLIB_ATTR_RENDER_BASE "render.base"

typedef enum repolib_import_flag {
    REPOLIB_IMPORT_NONE = 0,
    REPOLIB_IMPORT_FORCE = 1u << 0
} repolib_import_flag_t;

typedef int (*repolib_index_fn)(const package_parser_t *, const char *,
                                repolib_repository_t **);
typedef int (*repolib_import_fn)(const package_parser_t *, const char *, const char *,
                                 const package_t *, const char *, unsigned, char **);

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out);
int repolib_repository_import(const package_parser_t *parser, const char *dir,
                              const char *file, const package_t *package,
                              const char *version, unsigned flags, char **location);

/*
 * Build the register of repository directory `dir` the incremental way:
 *   1. repolib_repository_index() -> what the rendered metadata describes;
 *   2. repolib_storage_scan()      -> what the pool really contains (stat only);
 *   3. a pool file whose location and size match an indexed package is taken
 *      from the index (with its segments); every other file is parsed with
 *      packlib_package_fload(). Disabled versions are skipped.
 * The result carries "render.base" = `dir`, so rendering it reuses segments.
 * `stats` (optional) tells what happened; stats->changed is non-zero when the
 * rendered metadata does not describe the pool any more.
 */
typedef enum repolib_sync_flag {
    REPOLIB_SYNC_NONE = 0,
    /* Ignore rendered metadata, parse every package file. */
    REPOLIB_SYNC_FULL = 1u << 0
} repolib_sync_flag_t;

typedef struct repolib_sync_stats {
    size_t files;     /* enabled files in the pool (incl. invalid ones) */
    size_t indexed;   /* taken from the rendered metadata */
    size_t parsed;    /* parsed from package files */
    size_t invalid;   /* files the module could not parse */
    size_t stale;     /* indexed packages whose file is gone or changed */
    int has_index;    /* rendered metadata was found */
    int changed;      /* metadata must be rendered again */
} repolib_sync_stats_t;

int repolib_repository_sync(const package_parser_t *parser, const char *dir,
                            unsigned flags, repolib_repository_t **out,
                            repolib_sync_stats_t *stats);

/* 1 when the module behind `parser` exports the symbol. */
int repolib_module_has_index(const package_parser_t *parser);
int repolib_module_has_import(const package_parser_t *parser);

#endif /* REPOLIB_INDEX_H */
