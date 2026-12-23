#ifndef DOCKER_INT_H
#define DOCKER_INT_H

/* Internal interfaces of the docker module. Nothing here is exported. */

#include <stddef.h>

#include "packlib/types.h"
#include "repolib/types.h"
#include "repolib/bundle.h"

/* ------------------------------------------------------------------ */
/* strict JSON DOM (untrusted input)                                   */
/* ------------------------------------------------------------------ */

typedef enum dk_jtype {
    DK_JNULL = 0,
    DK_JBOOL,
    DK_JNUM,
    DK_JSTR,
    DK_JARR,
    DK_JOBJ
} dk_jtype_t;

typedef struct dk_json {
    dk_jtype_t type;
    int boolean;
    char *text;            /* JSTR value (UTF-8) or JNUM literal */
    char **keys;           /* JOBJ keys */
    struct dk_json **items; /* JARR items / JOBJ values */
    size_t count;
    size_t cap;
} dk_json_t;

#define DK_JSON_MAX_DEPTH 64
#define DK_JSON_MAX_SIZE (16u * 1024u * 1024u)

int dk_json_parse(const char *text, size_t len, dk_json_t **out);
void dk_json_free(dk_json_t *v);
const dk_json_t *dk_json_get(const dk_json_t *obj, const char *key);
const char *dk_json_str(const dk_json_t *obj, const char *key);
const dk_json_t *dk_json_at(const dk_json_t *arr, size_t index);

/* ------------------------------------------------------------------ */
/* uncompressed tar index                                              */
/* ------------------------------------------------------------------ */

typedef struct dk_member {
    char *name;                 /* normalised: no leading "./" */
    unsigned long long offset;  /* data offset in the tar file */
    unsigned long long size;
    char type;                  /* '0' file, '5' dir, '2' symlink ... */
} dk_member_t;

typedef struct dk_tar {
    char *path;
    unsigned long long file_size;
    dk_member_t *members;
    size_t count;
    size_t cap;
} dk_tar_t;

int dk_tar_open(const char *path, dk_tar_t *tar);
void dk_tar_close(dk_tar_t *tar);
const dk_member_t *dk_tar_find(const dk_tar_t *tar, const char *name);
/* Read a whole member (regular file) into memory, at most `limit` bytes. */
int dk_tar_read(const dk_tar_t *tar, const dk_member_t *m, size_t limit,
                char **data, size_t *size);
/* First `n` bytes of a member (for magic detection). */
int dk_tar_peek(const dk_tar_t *tar, const dk_member_t *m, unsigned char *buf, size_t n);

/* ------------------------------------------------------------------ */
/* package / repository                                                */
/* ------------------------------------------------------------------ */

int dk_parse_file(const package_parser_t *parser, const char *path, package_t *out);
int dk_build_image(const package_t *package, const char *path);
int dk_render_bundle(const package_parser_t *parser, const repolib_repository_t *repository,
                     repolib_bundle_t *bundle);

int dk_split_ref(const char *ref, char **name, char **tag);

/* ------------------------------------------------------------------ */
/* layer storage: <repo>/blobs/sha256/<hex> + pool/<name>/<tag>/manifest.json */
/* ------------------------------------------------------------------ */

#define DK_BLOBS_DIR "blobs/sha256"
#define DK_BLOBS_TOP "blobs"
#define DK_MANIFEST_NAME "manifest.json"

/* "sha256:<64 lowercase hex>" */
int dk_digest_valid(const char *digest);
char *dk_join(const char *a, const char *b);
/* "<root>/blobs/sha256/<hex>" or NULL for an invalid digest. */
char *dk_blob_file(const char *root, const char *digest);
/* Package of a stored image from its manifest bytes (no file attrs). */
int dk_stored_package(const char *manifest, size_t len, const char *root, const char *name,
                      const char *tag, package_t *out);
/* KEEP every blob referenced from pool/ (incl. disabled) and PRUNE blobs/. */
int dk_render_gc(const char *root, repolib_bundle_t *bundle);
/* Image archive (OCI layout + manifest.json) of a stored image. */
int dk_export_stored(const package_t *package, const char *path);
const char *dk_arch_to_docker(package_architecture_t arch);
package_architecture_t dk_arch_from_docker(const char *arch);

/* media types */
#define DK_MT_OCI_MANIFEST "application/vnd.oci.image.manifest.v1+json"
#define DK_MT_OCI_INDEX "application/vnd.oci.image.index.v1+json"
#define DK_MT_OCI_CONFIG "application/vnd.oci.image.config.v1+json"
#define DK_MT_OCI_LAYER "application/vnd.oci.image.layer.v1.tar"
#define DK_MT_OCI_LAYER_GZ "application/vnd.oci.image.layer.v1.tar+gzip"
#define DK_MT_OCI_LAYER_ZST "application/vnd.oci.image.layer.v1.tar+zstd"
#define DK_MT_D2_MANIFEST "application/vnd.docker.distribution.manifest.v2+json"
#define DK_MT_D2_LIST "application/vnd.docker.distribution.manifest.list.v2+json"

#endif /* DOCKER_INT_H */
