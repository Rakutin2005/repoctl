#define _GNU_SOURCE
#include "docker_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/metadata.h"
#include "packlib/metadata/arch.h"
#include "packlib/package.h"
#include "repolib/storage.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define DK_MANIFEST_LIMIT (4u * 1024u * 1024u)
#define DK_INDEX_DEPTH 4
#define DK_MAX_LAYERS 512
#define DK_STORED_MANIFEST "manifest.json"

/* ------------------------------------------------------------------ */
/* architectures                                                       */
/* ------------------------------------------------------------------ */

const char *dk_arch_to_docker(package_architecture_t arch)
{
    switch (arch) {
    case PACKAGE_ARCH_X86_64: return "amd64";
    case PACKAGE_ARCH_X86: return "386";
    case PACKAGE_ARCH_ARM: return "arm";
    case PACKAGE_ARCH_ARM64: return "arm64";
    case PACKAGE_ARCH_PPC64: return "ppc64";
    case PACKAGE_ARCH_PPC64LE: return "ppc64le";
    case PACKAGE_ARCH_RISCV64: return "riscv64";
    case PACKAGE_ARCH_S390X: return "s390x";
    case PACKAGE_ARCH_MIPS: return "mips";
    case PACKAGE_ARCH_MIPS64: return "mips64";
    default: return "amd64";
    }
}

package_architecture_t dk_arch_from_docker(const char *arch)
{
    if (!arch || !*arch) {
        return PACKAGE_ARCH_UNKNOWN;
    }
    if (!strcmp(arch, "386")) {
        return PACKAGE_ARCH_X86;
    }
    if (!strcmp(arch, "mips64le")) {
        return PACKAGE_ARCH_MIPS64;
    }
    if (!strcmp(arch, "mipsle")) {
        return PACKAGE_ARCH_MIPS;
    }
    return packlib_arch_parse(arch);
}

/* ------------------------------------------------------------------ */
/* image references                                                    */
/* ------------------------------------------------------------------ */

/*
 * "docker.io/library/app:1.0" -> name "app", tag "1.0";
 * "registry:5000/team/app:2"  -> "team/app", "2"; no tag -> "latest".
 */
int dk_split_ref(const char *ref, char **name, char **tag)
{
    char *copy;
    char *at;
    char *slash;
    char *colon;
    char *n;
    const char *t;

    *name = NULL;
    *tag = NULL;
    if (!ref || !*ref || strlen(ref) > 1024) {
        return -1;
    }
    copy = strdup(ref);
    if (!copy) {
        return -1;
    }
    at = strchr(copy, '@');
    if (at) {
        *at = '\0';
    }
    slash = strrchr(copy, '/');
    colon = strrchr(slash ? slash : copy, ':');
    if (colon) {
        *colon = '\0';
        t = colon + 1;
    } else {
        t = at ? "" : "latest";
    }
    n = copy;
    slash = strchr(n, '/');
    if (slash) {
        size_t hl = (size_t)(slash - n);
        int host = memchr(n, '.', hl) || memchr(n, ':', hl) ||
                   (hl == 9 && !memcmp(n, "localhost", 9));
        if (host) {
            int dockerhub = (hl == 9 && !memcmp(n, "docker.io", 9)) ||
                            (hl == 19 && !memcmp(n, "registry-1.docker.io", 19)) ||
                            (hl == 13 && !memcmp(n, "index.docker.io", 13));
            n = slash + 1;
            if (dockerhub && !strncmp(n, "library/", 8) && n[8]) {
                n += 8;
            }
        }
    }
    if (!*t || !repolib_storage_name_valid(n) || !repolib_storage_version_valid(t)) {
        free(copy);
        return -1;
    }
    *name = strdup(n);
    *tag = strdup(t);
    free(copy);
    if (!*name || !*tag) {
        free(*name);
        free(*tag);
        *name = NULL;
        *tag = NULL;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* image model while parsing                                           */
/* ------------------------------------------------------------------ */

typedef struct dk_blob {
    char *digest;           /* "sha256:<hex>" */
    char *media_type;
    unsigned long long offset;
    unsigned long long length;
} dk_blob_t;

typedef struct dk_image {
    dk_tar_t tar;
    dk_blob_t config;
    dk_blob_t *layers;
    size_t nlayers;
    size_t cap_layers;
    const char *fixed_name; /* stored image: name/tag come from the pool path */
    const char *fixed_tag;
    int stored;             /* blobs live in <repo>/blobs/sha256 */
    char *config_json;
    size_t config_len;
    dk_json_t *config_doc;
    char *manifest;         /* exact bytes served by the registry */
    size_t manifest_len;
    char **refs;            /* image references (RepoTags / annotations) */
    size_t nrefs;
} dk_image_t;

static void dk_blob_free(dk_blob_t *b)
{
    free(b->digest);
    free(b->media_type);
    memset(b, 0, sizeof(*b));
}

static void dk_image_free(dk_image_t *im)
{
    size_t i;

    dk_tar_close(&im->tar);
    dk_blob_free(&im->config);
    for (i = 0; i < im->nlayers; i++) {
        dk_blob_free(&im->layers[i]);
    }
    free(im->layers);
    for (i = 0; i < im->nrefs; i++) {
        free(im->refs[i]);
    }
    free(im->refs);
    free(im->config_json);
    dk_json_free(im->config_doc);
    free(im->manifest);
    memset(im, 0, sizeof(*im));
}

static int dk_add_ref(dk_image_t *im, const char *ref)
{
    char **grown;
    size_t i;

    if (!ref || !*ref) {
        return 0;
    }
    for (i = 0; i < im->nrefs; i++) {
        if (!strcmp(im->refs[i], ref)) {
            return 0;
        }
    }
    if (im->nrefs >= 64) {
        return 0;
    }
    grown = (char **)realloc(im->refs, (im->nrefs + 1) * sizeof(*grown));
    if (!grown) {
        return -1;
    }
    im->refs = grown;
    im->refs[im->nrefs] = strdup(ref);
    if (!im->refs[im->nrefs]) {
        return -1;
    }
    im->nrefs++;
    return 0;
}

/* Zeroed slot im->layers[im->nlayers] (not counted until the caller does). */
static dk_blob_t *dk_layer_slot(dk_image_t *im)
{
    if (im->nlayers >= DK_MAX_LAYERS) {
        return NULL;
    }
    if (im->nlayers == im->cap_layers) {
        size_t cap = im->cap_layers ? im->cap_layers * 2 : 8;
        dk_blob_t *grown = (dk_blob_t *)realloc(im->layers, cap * sizeof(*grown));
        if (!grown) {
            return NULL;
        }
        im->layers = grown;
        im->cap_layers = cap;
    }
    memset(&im->layers[im->nlayers], 0, sizeof(im->layers[0]));
    return &im->layers[im->nlayers];
}

static int dk_hex64(const char *s)
{
    size_t i;

    for (i = 0; i < 64; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    return s[64] == '\0';
}

/* Fill blob from tar member `m`, computing the digest of its exact bytes. */
static int dk_blob_from_member(const dk_tar_t *tar, const dk_member_t *m, dk_blob_t *b)
{
    char *hex;

    if (!m || m->type != '0') {
        return -1;
    }
    hex = mc_file_range_digest_hex("sha256", tar->path, m->offset, m->size);
    if (!hex) {
        return -1;
    }
    b->digest = (char *)malloc(strlen(hex) + 8);
    if (!b->digest) {
        free(hex);
        return -1;
    }
    sprintf(b->digest, "sha256:%s", hex);
    free(hex);
    b->offset = m->offset;
    b->length = m->size;
    return 0;
}

static const dk_member_t *dk_blob_member(const dk_tar_t *tar, const char *digest)
{
    char *name;
    const dk_member_t *m;

    if (!digest || strncmp(digest, "sha256:", 7) || !dk_hex64(digest + 7)) {
        return NULL;
    }
    name = (char *)malloc(strlen(digest) + 16);
    if (!name) {
        return NULL;
    }
    sprintf(name, "blobs/sha256/%s", digest + 7);
    m = dk_tar_find(tar, name);
    free(name);
    return m;
}

static const char *dk_layer_media_type(const dk_tar_t *tar, const dk_member_t *m)
{
    unsigned char magic[4];

    if (dk_tar_peek(tar, m, magic, sizeof(magic)) == 0) {
        if (magic[0] == 0x1f && magic[1] == 0x8b) {
            return DK_MT_OCI_LAYER_GZ;
        }
        if (magic[0] == 0x28 && magic[1] == 0xb5 && magic[2] == 0x2f && magic[3] == 0xfd) {
            return DK_MT_OCI_LAYER_ZST;
        }
    }
    return DK_MT_OCI_LAYER;
}

/* Map docker v2 / OCI layer media types to the OCI equivalent. */
static const char *dk_oci_layer_type(const char *mt, const dk_tar_t *tar, const dk_member_t *m)
{
    if (mt) {
        if (!strcmp(mt, DK_MT_OCI_LAYER) || !strcmp(mt, DK_MT_OCI_LAYER_GZ) ||
            !strcmp(mt, DK_MT_OCI_LAYER_ZST)) {
            return mt;
        }
        if (!strcmp(mt, "application/vnd.docker.image.rootfs.diff.tar.gzip")) {
            return DK_MT_OCI_LAYER_GZ;
        }
        if (!strcmp(mt, "application/vnd.docker.image.rootfs.diff.tar.zstd")) {
            return DK_MT_OCI_LAYER_ZST;
        }
    }
    return dk_layer_media_type(tar, m);
}

/* ------------------------------------------------------------------ */
/* manifest discovery                                                  */
/* ------------------------------------------------------------------ */

/*
 * Walk index.json (and nested indexes stored in the archive) looking for an
 * image manifest whose config digest equals `config_digest` (or, when
 * `config_digest` is NULL, the first manifest whose blobs are all present).
 * On success *found holds the parsed manifest and *bytes its exact bytes.
 */
static int dk_find_manifest(const dk_tar_t *tar, const dk_json_t *index, int depth,
                            const char *config_digest, dk_json_t **found,
                            char **bytes, size_t *len, dk_image_t *im)
{
    const dk_json_t *list = dk_json_get(index, "manifests");
    size_t i;

    if (depth > DK_INDEX_DEPTH || !list || list->type != DK_JARR) {
        return -1;
    }
    for (i = 0; i < list->count; i++) {
        const dk_json_t *desc = list->items[i];
        const dk_member_t *m = dk_blob_member(tar, dk_json_str(desc, "digest"));
        const dk_json_t *ann = dk_json_get(desc, "annotations");
        char *data = NULL;
        size_t size = 0;
        dk_json_t *doc = NULL;
        const char *mt;

        if (!m || dk_tar_read(tar, m, DK_MANIFEST_LIMIT, &data, &size) ||
            dk_json_parse(data, size, &doc) || doc->type != DK_JOBJ) {
            free(data);
            dk_json_free(doc);
            continue;
        }
        if (depth == 0 && ann) {
            dk_add_ref(im, dk_json_str(ann, "io.containerd.image.name"));
        }
        mt = dk_json_str(doc, "mediaType");
        if (dk_json_get(doc, "manifests") ||
            (mt && (!strcmp(mt, DK_MT_OCI_INDEX) || !strcmp(mt, DK_MT_D2_LIST)))) {
            int rc = dk_find_manifest(tar, doc, depth + 1, config_digest, found, bytes,
                                      len, im);
            dk_json_free(doc);
            free(data);
            if (rc == 0) {
                return 0;
            }
            continue;
        }
        {
            const dk_json_t *cfg = dk_json_get(doc, "config");
            const char *cd = dk_json_str(cfg, "digest");
            const dk_json_t *layers = dk_json_get(doc, "layers");
            int ok = cd && layers && layers->type == DK_JARR;

            if (ok && config_digest) {
                ok = !strcmp(cd, config_digest);
            } else if (ok) {
                size_t k;
                ok = dk_blob_member(tar, cd) != NULL;
                for (k = 0; ok && k < layers->count; k++) {
                    ok = dk_blob_member(tar, dk_json_str(layers->items[k], "digest")) != NULL;
                }
            }
            if (ok) {
                *found = doc;
                *bytes = data;
                *len = size;
                return 0;
            }
        }
        dk_json_free(doc);
        free(data);
    }
    return -1;
}

static int dk_set_config(dk_image_t *im, const dk_member_t *m)
{
    if (dk_blob_from_member(&im->tar, m, &im->config) ||
        dk_tar_read(&im->tar, m, DK_JSON_MAX_SIZE, &im->config_json, &im->config_len) ||
        dk_json_parse(im->config_json, im->config_len, &im->config_doc) ||
        im->config_doc->type != DK_JOBJ) {
        return -1;
    }
    im->config.media_type = strdup(DK_MT_OCI_CONFIG);
    return im->config.media_type ? 0 : -1;
}

static int dk_synthesize_manifest(dk_image_t *im)
{
    mc_buf_t b;
    size_t i;

    mc_buf_init(&b);
    mc_buf_printf(&b, "{\"schemaVersion\":2,\"mediaType\":\"%s\",\"config\":"
                      "{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%llu},\"layers\":[",
                  DK_MT_OCI_MANIFEST, DK_MT_OCI_CONFIG, im->config.digest,
                  im->config.length);
    for (i = 0; i < im->nlayers; i++) {
        mc_buf_printf(&b, "%s{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%llu}",
                      i ? "," : "", im->layers[i].media_type, im->layers[i].digest,
                      im->layers[i].length);
    }
    mc_buf_puts(&b, "]}");
    free(im->manifest);
    im->manifest = mc_buf_take(&b, &im->manifest_len);
    return im->manifest ? 0 : -1;
}

/* Load the image described by manifest.json (docker save, any version). */
static int dk_load_docker_manifest(dk_image_t *im, const dk_json_t *index)
{
    const dk_member_t *mm = dk_tar_find(&im->tar, "manifest.json");
    char *data = NULL;
    size_t size = 0;
    dk_json_t *doc = NULL;
    const dk_json_t *entry;
    const dk_json_t *tags;
    const dk_json_t *layers;
    dk_json_t *oci = NULL;
    char *oci_bytes = NULL;
    size_t oci_len = 0;
    size_t i;
    int rc = -1;

    if (!mm || dk_tar_read(&im->tar, mm, DK_MANIFEST_LIMIT, &data, &size) ||
        dk_json_parse(data, size, &doc) || doc->type != DK_JARR || !doc->count) {
        goto out;
    }
    entry = doc->items[0];
    tags = dk_json_get(entry, "RepoTags");
    layers = dk_json_get(entry, "Layers");
    if (!layers || layers->type != DK_JARR || layers->count > DK_MAX_LAYERS ||
        dk_set_config(im, dk_tar_find(&im->tar, dk_json_str(entry, "Config")))) {
        goto out;
    }
    for (i = 0; tags && tags->type == DK_JARR && i < tags->count; i++) {
        if (tags->items[i]->type == DK_JSTR && dk_add_ref(im, tags->items[i]->text)) {
            goto out;
        }
    }
    for (i = 0; i < layers->count; i++) {
        const dk_json_t *l = layers->items[i];
        const dk_member_t *m = l->type == DK_JSTR ? dk_tar_find(&im->tar, l->text) : NULL;
        dk_blob_t *slot = dk_layer_slot(im);

        if (!m || !slot || dk_blob_from_member(&im->tar, m, slot)) {
            goto out;
        }
        im->nlayers++;
    }
    /* Reuse the archive's own OCI manifest when it describes the same blobs. */
    if (index && dk_find_manifest(&im->tar, index, 0, im->config.digest, &oci, &oci_bytes,
                                  &oci_len, im) == 0) {
        const char *mt = dk_json_str(oci, "mediaType");
        const dk_json_t *ol = dk_json_get(oci, "layers");
        int same = ol && ol->type == DK_JARR && ol->count == im->nlayers;

        for (i = 0; same && i < im->nlayers; i++) {
            const char *d = dk_json_str(ol->items[i], "digest");
            same = d && !strcmp(d, im->layers[i].digest);
        }
        for (i = 0; same && i < im->nlayers; i++) {
            const dk_member_t *m = dk_blob_member(&im->tar, im->layers[i].digest);
            const char *lt = dk_oci_layer_type(dk_json_str(ol->items[i], "mediaType"),
                                               &im->tar, m ? m : dk_tar_find(&im->tar,
                                               layers->items[i]->text));
            im->layers[i].media_type = strdup(lt);
            same = im->layers[i].media_type != NULL;
        }
        if (same && mt && !strcmp(mt, DK_MT_OCI_MANIFEST)) {
            im->manifest = oci_bytes;
            im->manifest_len = oci_len;
            oci_bytes = NULL;
        }
    }
    for (i = 0; i < im->nlayers; i++) {
        if (!im->layers[i].media_type) {
            const dk_member_t *m = dk_tar_find(&im->tar, layers->items[i]->text);
            im->layers[i].media_type = strdup(dk_layer_media_type(&im->tar, m));
            if (!im->layers[i].media_type) {
                goto out;
            }
        }
    }
    rc = im->manifest ? 0 : dk_synthesize_manifest(im);
out:
    dk_json_free(oci);
    free(oci_bytes);
    dk_json_free(doc);
    free(data);
    return rc;
}

/* Load an OCI image layout archive without manifest.json. */
static int dk_load_oci(dk_image_t *im, const dk_json_t *index)
{
    dk_json_t *man = NULL;
    char *bytes = NULL;
    size_t len = 0;
    const dk_json_t *layers;
    const char *mt;
    size_t i;
    int rc = -1;

    if (dk_find_manifest(&im->tar, index, 0, NULL, &man, &bytes, &len, im)) {
        return -1;
    }
    {
        const dk_json_t *list = dk_json_get(index, "manifests");
        const dk_json_t *first = dk_json_at(list, 0);
        const dk_json_t *ann = dk_json_get(first, "annotations");
        const char *ref = dk_json_str(ann, "org.opencontainers.image.ref.name");

        /* a full reference ("name:tag") is usable, a bare tag is not */
        if (ref && strchr(ref, ':')) {
            dk_add_ref(im, ref);
        }
    }
    layers = dk_json_get(man, "layers");
    if (!layers || layers->count > DK_MAX_LAYERS ||
        dk_set_config(im, dk_blob_member(&im->tar,
                                         dk_json_str(dk_json_get(man, "config"), "digest")))) {
        goto out;
    }
    for (i = 0; i < layers->count; i++) {
        const char *d = dk_json_str(layers->items[i], "digest");
        const dk_member_t *m = dk_blob_member(&im->tar, d);
        dk_blob_t *slot = dk_layer_slot(im);

        if (!slot) {
            goto out;
        }
        if (!m || dk_blob_from_member(&im->tar, m, slot) ||
            strcmp(im->layers[i].digest, d)) {
            if (m) {
                im->nlayers = i + 1;
            }
            goto out; /* missing blob or digest mismatch */
        }
        im->nlayers = i + 1;
        im->layers[i].media_type = strdup(
            dk_oci_layer_type(dk_json_str(layers->items[i], "mediaType"), &im->tar, m));
        if (!im->layers[i].media_type) {
            goto out;
        }
    }
    mt = dk_json_str(man, "mediaType");
    if (mt && !strcmp(mt, DK_MT_OCI_MANIFEST)) {
        im->manifest = bytes;
        im->manifest_len = len;
        bytes = NULL;
        rc = 0;
    } else {
        rc = dk_synthesize_manifest(im);
    }
out:
    dk_json_free(man);
    free(bytes);
    return rc;
}

/* ------------------------------------------------------------------ */
/* package construction                                                */
/* ------------------------------------------------------------------ */

static int dk_attr_fmt(package_t *pkg, const char *key, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int dk_attr_fmt(package_t *pkg, const char *key, const char *fmt, ...)
{
    va_list ap;
    char *text = NULL;
    int n;
    int rc;

    va_start(ap, fmt);
    n = vasprintf(&text, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_add(pkg, key, text);
    free(text);
    return rc;
}

static long long dk_parse_time(const char *s)
{
    struct tm tm;
    int y, mo, d, h, mi, se;

    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) != 6) {
        return -1;
    }
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = se;
    return (long long)timegm(&tm);
}

static int dk_fill_package(dk_image_t *im, package_t *pkg, const char *path)
{
    package_metadata_t meta;
    const dk_json_t *cfg = im->config_doc;
    const dk_json_t *labels = dk_json_get(dk_json_get(cfg, "config"), "Labels");
    const char *title = dk_json_str(labels, "org.opencontainers.image.title");
    const char *desc = dk_json_str(labels, "org.opencontainers.image.description");
    const char *base = dk_json_str(labels, "org.opencontainers.image.base.name");
    char *name = NULL;
    char *tag = NULL;
    char *summary = NULL;
    unsigned long long total = 0;
    long long created;
    size_t i;
    int rc;

    if (im->fixed_name && im->fixed_tag) {
        name = strdup(im->fixed_name);
        tag = strdup(im->fixed_tag);
        if (!name || !tag) {
            free(name);
            free(tag);
            return PACKLIB_ERR_NOMEM;
        }
    }
    for (i = 0; i < im->nrefs && !name; i++) {
        if (dk_split_ref(im->refs[i], &name, &tag)) {
            name = NULL;
        }
    }
    if (!name) {
        return PACKLIB_ERR_PARSE; /* untagged image: no name to publish under */
    }
    if (asprintf(&summary, "%s", title ? title : desc ? desc : "") < 0) {
        summary = NULL;
    }
    memset(&meta, 0, sizeof(meta));
    meta.name = name;
    meta.version.version = tag;
    meta.version.release = (char *)"";
    meta.arch = dk_arch_from_docker(dk_json_str(cfg, "architecture"));
    meta.summary = summary ? summary : (char *)"";
    meta.license = (char *)(dk_json_str(labels, "org.opencontainers.image.licenses")
                                ? dk_json_str(labels, "org.opencontainers.image.licenses") : "");
    meta.vendor = (char *)(dk_json_str(labels, "org.opencontainers.image.vendor")
                               ? dk_json_str(labels, "org.opencontainers.image.vendor") : "");
    rc = packlib_package_meta_set(pkg, &meta);
    free(summary);
    if (rc != PACKLIB_OK) {
        free(name);
        free(tag);
        return rc;
    }

    packlib_package_attr_set(pkg, "docker.name", name);
    packlib_package_attr_set(pkg, "docker.tag", tag);
    /* further tags of the same image name are published as well */
    for (i = 0; i < im->nrefs; i++) {
        char *n2 = NULL;
        char *t2 = NULL;
        if (!dk_split_ref(im->refs[i], &n2, &t2) && !strcmp(n2, name) && strcmp(t2, tag)) {
            packlib_package_attr_add(pkg, "docker.alias", t2);
        }
        free(n2);
        free(t2);
    }
    if (desc) {
        packlib_package_attr_set(pkg, "description", desc);
    }
    if (dk_json_str(labels, "org.opencontainers.image.url")) {
        packlib_package_attr_set(pkg, "url", dk_json_str(labels, "org.opencontainers.image.url"));
    } else if (dk_json_str(labels, "org.opencontainers.image.source")) {
        packlib_package_attr_set(pkg, "url",
                                 dk_json_str(labels, "org.opencontainers.image.source"));
    }
    if (dk_json_str(labels, "org.opencontainers.image.authors")) {
        packlib_package_attr_set(pkg, "packager",
                                 dk_json_str(labels, "org.opencontainers.image.authors"));
    }
    packlib_package_attr_set(pkg, "docker.os",
                             dk_json_str(cfg, "os") ? dk_json_str(cfg, "os") : "linux");
    packlib_package_attr_set(pkg, "docker.architecture",
                             dk_json_str(cfg, "architecture") ? dk_json_str(cfg, "architecture")
                                                              : "unknown");
    if (dk_json_str(cfg, "variant")) {
        packlib_package_attr_set(pkg, "docker.variant", dk_json_str(cfg, "variant"));
    }
    if (dk_json_str(cfg, "created")) {
        packlib_package_attr_set(pkg, "docker.created", dk_json_str(cfg, "created"));
        created = dk_parse_time(dk_json_str(cfg, "created"));
        if (created >= 0) {
            dk_attr_fmt(pkg, "build.time", "%lld", created);
        }
    }
    {
        char *mdigest = mc_digest_hex("sha256", im->manifest, im->manifest_len);
        if (!mdigest) {
            free(name);
            free(tag);
            return PACKLIB_ERR_NOMEM;
        }
        dk_attr_fmt(pkg, "docker.manifest.digest", "sha256:%s", mdigest);
        free(mdigest);
    }
    packlib_package_attr_set(pkg, "docker.manifest.mediatype", DK_MT_OCI_MANIFEST);
    packlib_package_attr_set(pkg, "docker.manifest", im->manifest);
    packlib_package_attr_set(pkg, "docker.config.digest", im->config.digest);
    dk_attr_fmt(pkg, "docker.blob", "%s %llu %llu %s", im->config.digest, im->config.offset,
                im->config.length, im->config.media_type);
    for (i = 0; i < im->nlayers; i++) {
        dk_attr_fmt(pkg, "docker.blob", "%s %llu %llu %s", im->layers[i].digest,
                    im->layers[i].offset, im->layers[i].length, im->layers[i].media_type);
        dk_attr_fmt(pkg, "docker.layer", "%s", im->layers[i].digest);
        total += im->layers[i].length;
    }
    dk_attr_fmt(pkg, "installed.size", "%llu", total);
    packlib_package_attr_set(pkg, "canonical.filename",
                             im->stored ? DK_STORED_MANIFEST : "image.tar");
    if (im->stored) {
        packlib_package_attr_set(pkg, "docker.storage", "layers");
    }

    /* base image label -> requires relation (dependency graph) */
    if (base) {
        char *bn = NULL;
        char *bt = NULL;
        if (!dk_split_ref(base, &bn, &bt)) {
            char *range = NULL;
            if (asprintf(&range, "= %s", bt) >= 0) {
                packlib_package_relation_add(pkg, PACKLIB_DEP_REQUIRES, bn, range,
                                             PACKAGE_ARCH_UNKNOWN, 0);
                free(range);
            }
        }
        free(bn);
        free(bt);
    }
    {
        char *self = NULL;
        if (asprintf(&self, "= %s", tag) >= 0) {
            packlib_package_relation_add(pkg, PACKLIB_DEP_PROVIDES, name, self, meta.arch, 0);
            free(self);
        }
    }

    /* content tree: the blobs the image consists of (metadata only) */
    {
        packlib_stat_t st;
        memset(&st, 0, sizeof(st));
        st.type = PACKLIB_CONTENT_TYPE_FILE;
        st.mode = 0444;
        packlib_package_content_import(pkg, "/config.json", &st, NULL, 0);
        for (i = 0; i < im->nlayers; i++) {
            char *p = NULL;
            if (asprintf(&p, "/layers/%02zu-%s.tar", i, im->layers[i].digest + 7) >= 0) {
                packlib_package_content_import(pkg, p, &st, NULL, 0);
                free(p);
            }
        }
    }
    free(name);
    free(tag);
    return path ? mc_pkg_set_file_attrs(pkg, path) : PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* stored images: <root>/pool/<name>/<tag>/manifest.json + blobs       */
/* ------------------------------------------------------------------ */

int dk_digest_valid(const char *digest)
{
    return digest && !strncmp(digest, "sha256:", 7) && dk_hex64(digest + 7);
}

char *dk_join(const char *a, const char *b)
{
    char *out = NULL;

    if (asprintf(&out, "%s/%s", a, b) < 0) {
        return NULL;
    }
    return out;
}

char *dk_blob_file(const char *root, const char *digest)
{
    char *out = NULL;

    if (!dk_digest_valid(digest) ||
        asprintf(&out, "%s/" DK_BLOBS_DIR "/%s", root, digest + 7) < 0) {
        return NULL;
    }
    return out;
}

/* Media type of a stored layer: from the manifest, else from its magic. */
static char *dk_stored_layer_type(const char *mt, const char *file)
{
    unsigned char magic[4];
    FILE *f;
    size_t n = 0;

    if (mt && (!strcmp(mt, DK_MT_OCI_LAYER) || !strcmp(mt, DK_MT_OCI_LAYER_GZ) ||
               !strcmp(mt, DK_MT_OCI_LAYER_ZST))) {
        return strdup(mt);
    }
    if (mt && !strcmp(mt, "application/vnd.docker.image.rootfs.diff.tar.gzip")) {
        return strdup(DK_MT_OCI_LAYER_GZ);
    }
    f = fopen(file, "rb");
    if (f) {
        n = fread(magic, 1, sizeof(magic), f);
        fclose(f);
    }
    if (n >= 2 && magic[0] == 0x1f && magic[1] == 0x8b) {
        return strdup(DK_MT_OCI_LAYER_GZ);
    }
    if (n == 4 && magic[0] == 0x28 && magic[1] == 0xb5 && magic[2] == 0x2f && magic[3] == 0xfd) {
        return strdup(DK_MT_OCI_LAYER_ZST);
    }
    return strdup(DK_MT_OCI_LAYER);
}

/*
 * Build the image model of a stored image: manifest bytes + blobs below
 * `root`. Only the config blob is read; layers are described by the
 * manifest (their presence is checked with stat()).
 */
static int dk_load_stored(dk_image_t *im, const char *manifest, size_t len, const char *root)
{
    dk_json_t *doc = NULL;
    const dk_json_t *layers;
    const char *cd;
    char *cfile = NULL;
    size_t i;
    int rc = -1;

    if (len > DK_MANIFEST_LIMIT || dk_json_parse(manifest, len, &doc) ||
        doc->type != DK_JOBJ) {
        goto out;
    }
    cd = dk_json_str(dk_json_get(doc, "config"), "digest");
    layers = dk_json_get(doc, "layers");
    if (!dk_digest_valid(cd) || !layers || layers->type != DK_JARR ||
        layers->count > DK_MAX_LAYERS || !(cfile = dk_blob_file(root, cd))) {
        goto out;
    }
    if (mc_read_file(cfile, &im->config_json, &im->config_len) != PACKLIB_OK ||
        im->config_len > DK_JSON_MAX_SIZE ||
        dk_json_parse(im->config_json, im->config_len, &im->config_doc) ||
        im->config_doc->type != DK_JOBJ) {
        goto out;
    }
    im->config.digest = strdup(cd);
    im->config.media_type = strdup(DK_MT_OCI_CONFIG);
    im->config.length = im->config_len;
    if (!im->config.digest || !im->config.media_type) {
        goto out;
    }
    for (i = 0; i < layers->count; i++) {
        const char *d = dk_json_str(layers->items[i], "digest");
        const dk_json_t *sz = dk_json_get(layers->items[i], "size");
        dk_blob_t *slot = dk_layer_slot(im);
        char *lfile;

        if (!slot || !dk_digest_valid(d) || !sz || sz->type != DK_JNUM) {
            goto out;
        }
        lfile = dk_blob_file(root, d);
        slot->digest = strdup(d);
        slot->length = strtoull(sz->text, NULL, 10);
        slot->media_type = lfile ? dk_stored_layer_type(dk_json_str(layers->items[i],
                                                                    "mediaType"), lfile)
                                 : NULL;
        im->nlayers++;
        free(lfile);
        if (!slot->digest || !slot->media_type) {
            goto out;
        }
    }
    im->manifest = (char *)malloc(len + 1);
    if (!im->manifest) {
        goto out;
    }
    memcpy(im->manifest, manifest, len);
    im->manifest[len] = '\0';
    im->manifest_len = len;
    im->stored = 1;
    rc = 0;
out:
    free(cfile);
    dk_json_free(doc);
    return rc;
}

int dk_stored_package(const char *manifest, size_t len, const char *root, const char *name,
                      const char *tag, package_t *out)
{
    dk_image_t im;
    int rc;

    memset(&im, 0, sizeof(im));
    im.fixed_name = name;
    im.fixed_tag = tag;
    rc = dk_load_stored(&im, manifest, len, root) ? PACKLIB_ERR_PARSE
                                                   : dk_fill_package(&im, out, NULL);
    dk_image_free(&im);
    return rc;
}

/*
 * Repository root of a stored manifest: the nearest ancestor directory that
 * holds blobs/sha256/<config> and contains the manifest below "pool/".
 */
static char *dk_stored_root(const char *path, const char *config_digest, const char **rel)
{
    char *dir = strdup(path);
    char *slash;

    while (dir && (slash = strrchr(dir, '/')) != NULL) {
        char *blob;
        struct stat st;
        size_t dl;

        *slash = '\0';
        if (!*dir) {
            break;
        }
        blob = dk_blob_file(dir, config_digest);
        dl = strlen(dir);
        if (blob && stat(blob, &st) == 0 && S_ISREG(st.st_mode) &&
            !strncmp(path + dl, "/" REPOLIB_STORAGE_POOL "/", sizeof(REPOLIB_STORAGE_POOL) + 1)) {
            free(blob);
            *rel = path + dl + 1;
            return dir;
        }
        free(blob);
    }
    free(dir);
    return NULL;
}

/* pool/<name>/<tag>[.disabled]/manifest.json -> name, tag */
static int dk_stored_name(const char *rel, char **name, char **tag)
{
    const char *p = rel + sizeof(REPOLIB_STORAGE_POOL); /* after "pool/" */
    const char *file = strrchr(p, '/');
    const char *vdir;
    size_t sl = sizeof(REPOLIB_STORAGE_DISABLED_SUFFIX) - 1;
    size_t tl;

    *name = NULL;
    *tag = NULL;
    if (!file || strcmp(file + 1, DK_STORED_MANIFEST)) {
        return -1;
    }
    vdir = file;
    while (vdir > p && vdir[-1] != '/') {
        vdir--;
    }
    if (vdir <= p + 1) {
        return -1;
    }
    tl = (size_t)(file - vdir);
    if (tl > sl && !strncmp(file - sl, REPOLIB_STORAGE_DISABLED_SUFFIX, sl)) {
        tl -= sl;
    }
    *name = strndup(p, (size_t)(vdir - 1 - p));
    *tag = strndup(vdir, tl);
    if (!*name || !*tag || !repolib_storage_name_valid(*name) ||
        !repolib_storage_version_valid(*tag)) {
        free(*name);
        free(*tag);
        *name = NULL;
        *tag = NULL;
        return -1;
    }
    return 0;
}

static int dk_parse_stored(const char *path, const char *data, size_t len, package_t *out)
{
    dk_json_t *doc = NULL;
    const char *cd;
    const char *rel = NULL;
    char *root = NULL;
    char *name = NULL;
    char *tag = NULL;
    dk_image_t im;
    int rc = PACKLIB_ERR_PARSE;

    memset(&im, 0, sizeof(im));
    if (dk_json_parse(data, len, &doc) || doc->type != DK_JOBJ) {
        dk_json_free(doc);
        return PACKLIB_ERR_PARSE;
    }
    cd = dk_json_str(dk_json_get(doc, "config"), "digest");
    if (dk_digest_valid(cd)) {
        char *abs = realpath(path, NULL);
        root = dk_stored_root(abs ? abs : path, cd, &rel);
        if (root && !dk_stored_name(rel, &name, &tag)) {
            im.fixed_name = name;
            im.fixed_tag = tag;
            if (!dk_load_stored(&im, data, len, root)) {
                rc = dk_fill_package(&im, out, path);
            }
        }
        free(abs);
    }
    dk_image_free(&im);
    dk_json_free(doc);
    free(root);
    free(name);
    free(tag);
    return rc;
}

int dk_parse_file(const package_parser_t *parser, const char *path, package_t *out)
{
    dk_image_t im;
    const dk_member_t *idx;
    dk_json_t *index = NULL;
    int rc;

    (void)parser;
    if (!path || !out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(&im, 0, sizeof(im));
    {
        /* a stored image is its manifest.json (JSON), an upload is a tar */
        FILE *f = fopen(path, "rb");
        int c = EOF;
        if (f) {
            do {
                c = fgetc(f);
            } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
            fclose(f);
        }
        if (c == '{') {
            char *data = NULL;
            size_t size = 0;
            if (mc_read_file(path, &data, &size) != PACKLIB_OK || size > DK_MANIFEST_LIMIT) {
                free(data);
                return PACKLIB_ERR_PARSE;
            }
            rc = dk_parse_stored(path, data, size, out);
            free(data);
            return rc;
        }
    }
    if (dk_tar_open(path, &im.tar)) {
        return PACKLIB_ERR_PARSE;
    }
    idx = dk_tar_find(&im.tar, "index.json");
    if (idx) {
        char *data = NULL;
        size_t size = 0;
        if (!dk_tar_read(&im.tar, idx, DK_MANIFEST_LIMIT, &data, &size)) {
            if (dk_json_parse(data, size, &index)) {
                index = NULL;
            }
        }
        free(data);
    }
    if (dk_tar_find(&im.tar, "manifest.json")) {
        rc = dk_load_docker_manifest(&im, index);
    } else if (index) {
        rc = dk_load_oci(&im, index);
    } else {
        rc = -1;
    }
    dk_json_free(index);
    rc = rc ? PACKLIB_ERR_PARSE : dk_fill_package(&im, out, path);
    dk_image_free(&im);
    return rc;
}
