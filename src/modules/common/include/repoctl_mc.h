#ifndef REPOCTL_MC_H
#define REPOCTL_MC_H

/*
 * repoctl module common helpers ("mc").
 *
 * A small static library linked into every bundled format module. It holds
 * no state: every function works only on its arguments. Nothing here is
 * exported from a module (modules use a version script that exports only
 * packlib_*, repolib_* and <fmt>_* symbols).
 */

#include <stddef.h>

#include "packlib/types.h"
#include "repolib/types.h"
#include "repolib/bundle.h"

/* ------------------------------------------------------------------ */
/* growable byte buffer                                                */
/* ------------------------------------------------------------------ */

typedef struct mc_buf {
    char *data;
    size_t len;
    size_t cap;
    int failed;  /* sticky out-of-memory flag */
} mc_buf_t;

void mc_buf_init(mc_buf_t *b);
void mc_buf_free(mc_buf_t *b);
int mc_buf_put(mc_buf_t *b, const void *data, size_t size);
int mc_buf_puts(mc_buf_t *b, const char *text);
int mc_buf_printf(mc_buf_t *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
/* Append XML-escaped text (& < > " ' and control characters). */
int mc_buf_xml(mc_buf_t *b, const char *text);
/* Append JSON string literal including quotes. */
int mc_buf_json(mc_buf_t *b, const char *text);
/* Detach the NUL-terminated data (caller frees); NULL if failed. */
char *mc_buf_take(mc_buf_t *b, size_t *len);

/* ------------------------------------------------------------------ */
/* files                                                               */
/* ------------------------------------------------------------------ */

int mc_read_file(const char *path, char **data, size_t *size);
/* Atomic write: "<path>.rndr-progress" + fsync + rename. */
int mc_write_file(const char *path, const void *data, size_t size);
int mc_copy_file(const char *src, const char *dst);
const char *mc_basename(const char *path);

/*
 * Streaming atomic writer: "<path>.rndr-progress", written piecewise,
 * fsync + rename on commit; abort removes the temporary file.
 */
typedef struct mc_out {
    int fd;
    char *path;
    char *tmp;
    unsigned long long written;
    int failed;
} mc_out_t;

int mc_out_open(mc_out_t *o, const char *path);
int mc_out_write(mc_out_t *o, const void *data, size_t size);
/* Copy `length` bytes of `fd` starting at `offset` (pread, heap chunk). */
int mc_out_copy_range(mc_out_t *o, int fd, unsigned long long offset,
                      unsigned long long length);
int mc_out_commit(mc_out_t *o);
void mc_out_abort(mc_out_t *o);

/* ------------------------------------------------------------------ */
/* digests (OpenSSL EVP). algo: "sha256", "sha1", "md5", "sha512"      */
/* ------------------------------------------------------------------ */

char *mc_digest_hex(const char *algo, const void *data, size_t size);
char *mc_file_digest_hex(const char *algo, const char *path, unsigned long long *size);
/* Digest of a byte range of a file. */
char *mc_file_range_digest_hex(const char *algo, const char *path,
                               unsigned long long offset, unsigned long long length);

/* ------------------------------------------------------------------ */
/* compression                                                         */
/* ------------------------------------------------------------------ */

/* gzip with mtime 0 (deterministic output). */
int mc_gzip(const void *in, size_t inlen, char **out, size_t *outlen);
/*
 * Decompress gzip/xz/zstd/bzip2 (auto-detected); plain data is copied.
 * Uses libarchive's raw reader.
 */
int mc_decompress(const void *in, size_t inlen, char **out, size_t *outlen);

/*
 * Read <dir>/<part> and decompress it (gzip/xz/zstd/bzip2 or plain) for
 * segment reuse. PACKLIB_ERR_NOT_FOUND when the file does not exist.
 */
int mc_part_load(const char *dir, const char *part, char **data, size_t *size);

/* ------------------------------------------------------------------ */
/* package helpers                                                     */
/* ------------------------------------------------------------------ */

/* "[E:]V[-R]" -- epoch omitted when 0, release omitted when empty. */
char *mc_evr(const package_meta_ver_t *version);
/*
 * Set file.name, file.size, file.mtime, file.sha256 and file.source
 * (absolute path) attributes from `path`.
 */
int mc_pkg_set_file_attrs(package_t *package, const char *path);
/* 1 when every regular file node in the content tree carries data. */
int mc_pkg_has_content_data(const package_t *package);
/* "name", "name >= 1.0" ... for display. */
char *mc_dep_format(const package_dependency_t *dependency);
/* "1.0" "1.0-1" "2:1.0-1" split into epoch/version/release (packlib rules). */
int mc_ver_parse(const char *text, package_meta_ver_t *version);
/* RFC 2822 date in UTC, e.g. "Thu, 04 Dec 2026 10:00:00 UTC". */
char *mc_rfc2822(long long when);
/* Current time (explicit call, nothing cached). */
long long mc_now(void);

/* ------------------------------------------------------------------ */
/* repository helpers                                                  */
/* ------------------------------------------------------------------ */

/* Parse one package file into *out (module internal parser). */
typedef int (*mc_parse_file_fn)(const package_parser_t *parser, const char *path,
                                package_t *out);
/*
 * Load a repository directory (repolib storage layout). Disabled packages
 * are skipped. Each package gets the "location" attribute (path relative
 * to `dir`). Records are named after the package name.
 */
int mc_repo_load_dir(const package_parser_t *parser, const char *dir,
                     mc_parse_file_fn parse, repolib_repository_t **out);

/* Add a package (cloned) to `repository`, keeping version lines sorted. */
int mc_repo_add_package(repolib_repository_t *repository, const package_t *package);

typedef int (*mc_pkg_visit_fn)(void *ctx, const package_t *package);
/* Visit packages ordered by record name, then version ascending. */
int mc_repo_each(const repolib_repository_t *repository, mc_pkg_visit_fn visit, void *ctx);
size_t mc_repo_count(const repolib_repository_t *repository);

/* Module function that fills a bundle with every metadata file. */
typedef int (*mc_render_bundle_fn)(const package_parser_t *parser,
                                   const repolib_repository_t *repository,
                                   repolib_bundle_t *bundle);
/*
 * Implements the repolib_repository_render convention:
 *   target NULL / ""        -> serialized bundle
 *   target "<bundle path>"  -> raw bytes of that FILE entry
 */
int mc_repo_render(const package_parser_t *parser, const repolib_repository_t *repository,
                   const char *target, mc_render_bundle_fn fill,
                   size_t *size, char **data);
/* Render and apply below `dir`. */
int mc_repo_fflush(const package_parser_t *parser, const repolib_repository_t *repository,
                   const char *dir, mc_render_bundle_fn fill);

/* Generic renderers used for repolib_{registry,graph,summary}_render. */
int mc_render_registry(const repolib_repository_t *repository, const char *target,
                       size_t *size, char **data);
/* target "dot" (default) or "text". */
int mc_render_graph(const repolib_dependency_graph_t *graph, const char *target,
                    size_t *size, char **data);
int mc_render_summary(const repolib_summary_t *summary, const char *target,
                      size_t *size, char **data);

/* ------------------------------------------------------------------ */
/* package groups (repository attributes "groups", "group.<id>.*")      */
/* ------------------------------------------------------------------ */

typedef struct mc_group {
    char *id;
    char *name;          /* default: id */
    char *description;   /* default: "" */
    char *version;       /* default: "1" */
    char **packages;     /* member names present in the repository, attr order */
    size_t npackages;
} mc_group_t;

typedef struct mc_groups {
    mc_group_t *items;   /* configuration order, invalid/duplicate ids dropped */
    size_t count;
} mc_groups_t;

/* Groups of `repository`; members that are not records of it are skipped. */
int mc_groups_load(const repolib_repository_t *repository, mc_groups_t *out);
void mc_groups_free(mc_groups_t *groups);
int mc_group_has(const mc_group_t *group, const char *name);

/* ------------------------------------------------------------------ */
/* memory convention: 8-byte little-endian length + payload            */
/* ------------------------------------------------------------------ */

char *mc_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *mc_memory_unwrap(const char *data, size_t *size);

#endif /* REPOCTL_MC_H */
