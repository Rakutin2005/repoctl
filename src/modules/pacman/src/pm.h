#ifndef PACMAN_PM_H
#define PACMAN_PM_H

/* Internal (non-exported) interfaces of the pacman module. */

#include "packlib/types.h"
#include "repolib/types.h"
#include "repolib/bundle.h"

#include <stddef.h>

struct archive;

/* Upper bound for .PKGINFO / desc / files members read into memory. */
#define PM_META_MAX ((size_t)64 << 20)

/* package parsing (pkginfo.c) */
int pm_parse_file(const package_parser_t *parser, const char *path, package_t *out);
int pm_parse_memory(const package_parser_t *parser, const void *data, size_t size,
                    package_t *out);
/* "name>=1.0" -> relation of `kind`; returns PACKLIB_OK or error. */
int pm_relation_add(package_t *pkg, int kind, const char *text);
/* "name>=1.0" text of a relation; caller frees. */
char *pm_relation_text(const package_dependency_t *dep);
/* pacman architecture string ("x86_64", "any", ...). Borrowed or literal. */
const char *pm_arch(const package_t *pkg);
/* Set a char* field (free + strdup). */
int pm_set_text(char **slot, const char *value);
/* Read whole current archive member, bounded by PM_META_MAX; caller frees. */
int pm_read_member(struct archive *a, char **data, size_t *size);
/* Apply one "key = value" pair of .PKGINFO (also used for desc import). */
int pm_pkginfo_apply(package_t *pkg, const char *key, const char *value);
/* Parse the whole .PKGINFO text. */
int pm_pkginfo_parse(package_t *pkg, const char *text, size_t size);

/* package writing (build.c) */
char *pm_pkginfo_render(const package_t *pkg);
int pm_build(const package_t *pkg, char **data, size_t *size);

/* repository (db.c) */
#define PM_TAR_BLOCK 512
/* Deterministic ustar header (uid/gid 0, root/root, fixed modes). */
int pm_tar_header(unsigned char *header, const char *path, int dir, size_t size,
                  long long mtime);
/* build.time attribute as tar mtime (0 when absent). */
long long pm_build_time(const package_t *pkg);
/* "<name>-<evr>" database entry directory; caller frees. */
char *pm_entry_dir(const package_t *pkg);
/* Apply a desc/files database member to `pkg`. */
int pm_desc_parse(package_t *pkg, const char *text, size_t size);
/* Rebuild the register from rendered databases (index.c). */
int pm_index(const package_parser_t *parser, const char *dir, repolib_repository_t **out);
int pm_fill_bundle(const package_parser_t *parser, const repolib_repository_t *repo,
                   repolib_bundle_t *bundle);
int pm_db_load(const package_parser_t *parser, const char *data, size_t size,
               repolib_repository_t **out);

#endif /* PACMAN_PM_H */
