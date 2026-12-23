#define _GNU_SOURCE
#include "docker_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "repolib/bundle.h"
#include "repolib/repository.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Static Docker Registry HTTP API v2 tree (pull only):
 *
 *   v2/_catalog                          {"repositories":[...]}
 *   v2/<name>/tags/list                  {"name":"<name>","tags":[...]}
 *   v2/<name>/manifests/<tag>            OCI image manifest
 *   v2/<name>/manifests/sha256:<hex>     same bytes
 *   v2/<name>/blobs/sha256:<hex>         relative symlink to blobs/sha256/<hex>
 *                                        (legacy image.tar: byte range copy)
 *
 * With repository attribute "render.base" the shared blob store is garbage
 * collected: blobs referenced by no manifest in pool/ (enabled or disabled)
 * are pruned.
 */

typedef struct dk_tagref {
    char *name;
    char *tag;
} dk_tagref_t;

typedef struct dk_render {
    repolib_bundle_t *bundle;
    dk_tagref_t *tags;
    size_t ntags;
    size_t cap;
    int rc;
} dk_render_t;

static int dk_tag_add(dk_render_t *r, const char *name, const char *tag)
{
    size_t i;

    for (i = 0; i < r->ntags; i++) {
        if (!strcmp(r->tags[i].name, name) && !strcmp(r->tags[i].tag, tag)) {
            return 1; /* already published */
        }
    }
    if (r->ntags == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 16;
        dk_tagref_t *grown = (dk_tagref_t *)realloc(r->tags, cap * sizeof(*grown));
        if (!grown) {
            return -1;
        }
        r->tags = grown;
        r->cap = cap;
    }
    r->tags[r->ntags].name = strdup(name);
    r->tags[r->ntags].tag = strdup(tag);
    if (!r->tags[r->ntags].name || !r->tags[r->ntags].tag) {
        free(r->tags[r->ntags].name);
        free(r->tags[r->ntags].tag);
        return -1;
    }
    r->ntags++;
    return 0;
}

static int dk_path(char **out, const char *kind, const char *a, const char *b)
{
    return asprintf(out, "v2/%s/%s/%s", a, kind, b) < 0 ? -1 : 0;
}

/* Relative symlink target from v2/<name>/blobs/ to <repo>/blobs/sha256/<hex>. */
static char *dk_blob_link(const char *name, const char *digest)
{
    mc_buf_t b;
    const char *p;

    mc_buf_init(&b);
    mc_buf_puts(&b, "../../../"); /* blobs/ -> <name last> -> v2/ -> root */
    for (p = name; *p; p++) {
        if (*p == '/') {
            mc_buf_puts(&b, "../");
        }
    }
    mc_buf_printf(&b, DK_BLOBS_DIR "/%s", digest + 7);
    return mc_buf_take(&b, NULL);
}

static int dk_add_manifest(dk_render_t *r, const char *name, const char *ref,
                           const char *manifest)
{
    char *p = NULL;
    int rc;

    if (!repolib_bundle_path_valid(ref) || strchr(ref, '/')) {
        return 0;
    }
    if (dk_path(&p, "manifests", name, ref)) {
        return REPOLIB_ERR_NOMEM;
    }
    rc = repolib_bundle_find(r->bundle, p) >= 0
             ? REPOLIB_OK
             : repolib_bundle_add_file(r->bundle, p, manifest, strlen(manifest), 0644);
    free(p);
    return rc;
}

static int dk_publish_tag(dk_render_t *r, const package_t *pkg, const char *tag)
{
    const char *manifest = packlib_package_attr_get(pkg, "docker.manifest");
    int added;

    if (!manifest || !tag || !*tag) {
        return REPOLIB_OK;
    }
    added = dk_tag_add(r, pkg->name, tag);
    if (added < 0) {
        return REPOLIB_ERR_NOMEM;
    }
    if (added > 0) {
        return REPOLIB_OK;
    }
    return dk_add_manifest(r, pkg->name, tag, manifest);
}

static int dk_render_pkg(void *ctx, const package_t *pkg)
{
    dk_render_t *r = (dk_render_t *)ctx;
    const char *location = packlib_package_attr_get(pkg, "location");
    const char *manifest = packlib_package_attr_get(pkg, "docker.manifest");
    const char *mdigest = packlib_package_attr_get(pkg, "docker.manifest.digest");
    const char *storage = packlib_package_attr_get(pkg, "docker.storage");
    int layered = storage && !strcmp(storage, "layers");
    const char *blob;
    size_t i;
    int rc = REPOLIB_OK;

    if (!pkg->name || !manifest || !mdigest || (!location && !layered)) {
        return 0; /* nothing servable (e.g. loaded from an index only) */
    }
    for (i = 0; rc == REPOLIB_OK &&
                (blob = packlib_package_attr_nth(pkg, "docker.blob", i)) != NULL; i++) {
        const char *sp = strchr(blob, ' ');
        char *digest = sp ? strndup(blob, (size_t)(sp - blob)) : NULL;
        unsigned long long off;
        unsigned long long len;
        char *p = NULL;

        if (!digest || !dk_digest_valid(digest) ||
            sscanf(sp + 1, "%llu %llu", &off, &len) != 2) {
            free(digest);
            continue;
        }
        if (dk_path(&p, "blobs", pkg->name, digest)) {
            free(digest);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        if (repolib_bundle_find(r->bundle, p) < 0) {
            if (layered) {
                /* v2/<name>/blobs/<d> -> ../../[..]/blobs/sha256/<hex> */
                char *target = dk_blob_link(pkg->name, digest);
                rc = target ? repolib_bundle_add_link(r->bundle, p, target)
                            : REPOLIB_ERR_NOMEM;
                free(target);
            } else {
                rc = repolib_bundle_add_range(r->bundle, p, location, off, len);
            }
        }
        free(p);
        free(digest);
    }
    if (rc == REPOLIB_OK) {
        rc = dk_add_manifest(r, pkg->name, mdigest, manifest);
    }
    if (rc == REPOLIB_OK) {
        rc = dk_publish_tag(r, pkg, pkg->version.version);
    }
    /* extra tags recorded in the archive and repoctld aliases */
    for (i = 0; rc == REPOLIB_OK &&
                (blob = packlib_package_attr_nth(pkg, "docker.alias", i)) != NULL; i++) {
        rc = dk_publish_tag(r, pkg, blob);
    }
    for (i = 0; rc == REPOLIB_OK &&
                (blob = packlib_package_attr_nth(pkg, "alias", i)) != NULL; i++) {
        rc = dk_publish_tag(r, pkg, blob);
    }
    r->rc = rc;
    return rc == REPOLIB_OK ? 0 : 1;
}

static int dk_tag_cmp(const void *a, const void *b)
{
    const dk_tagref_t *x = (const dk_tagref_t *)a;
    const dk_tagref_t *y = (const dk_tagref_t *)b;
    int c = strcmp(x->name, y->name);
    return c ? c : strcmp(x->tag, y->tag);
}

int dk_render_bundle(const package_parser_t *parser, const repolib_repository_t *repository,
                     repolib_bundle_t *bundle)
{
    dk_render_t r;
    mc_buf_t catalog;
    size_t i;
    int rc;

    (void)parser;
    memset(&r, 0, sizeof(r));
    r.bundle = bundle;
    r.rc = REPOLIB_OK;
    rc = mc_repo_each(repository, dk_render_pkg, &r);
    if (r.rc != REPOLIB_OK) {
        rc = r.rc;
    }
    if (rc == REPOLIB_OK && r.ntags) {
        qsort(r.tags, r.ntags, sizeof(*r.tags), dk_tag_cmp);
    }
    mc_buf_init(&catalog);
    mc_buf_puts(&catalog, "{\"repositories\":[");
    for (i = 0; rc == REPOLIB_OK && i < r.ntags;) {
        size_t j = i;
        mc_buf_t list;
        char *path = NULL;
        char *data;
        size_t len = 0;

        mc_buf_init(&list);
        mc_buf_puts(&list, "{\"name\":");
        mc_buf_json(&list, r.tags[i].name);
        mc_buf_puts(&list, ",\"tags\":[");
        while (j < r.ntags && !strcmp(r.tags[j].name, r.tags[i].name)) {
            if (j > i) {
                mc_buf_puts(&list, ",");
            }
            mc_buf_json(&list, r.tags[j].tag);
            j++;
        }
        mc_buf_puts(&list, "]}\n");
        if (i) {
            mc_buf_puts(&catalog, ",");
        }
        mc_buf_json(&catalog, r.tags[i].name);
        data = mc_buf_take(&list, &len);
        if (!data || dk_path(&path, "tags", r.tags[i].name, "list")) {
            free(data);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        rc = repolib_bundle_add_file_take(bundle, path, data, len, 0644);
        if (rc != REPOLIB_OK) {
            free(data);
        }
        free(path);
        i = j;
    }
    mc_buf_puts(&catalog, "]}\n");
    if (rc == REPOLIB_OK) {
        size_t len = 0;
        char *data = mc_buf_take(&catalog, &len);
        rc = data ? repolib_bundle_add_file_take(bundle, "v2/_catalog", data, len, 0644)
                  : REPOLIB_ERR_NOMEM;
        if (rc != REPOLIB_OK) {
            free(data);
        }
    } else {
        mc_buf_free(&catalog);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, "v2");
    }
    if (rc == REPOLIB_OK) {
        /* layer GC only when the module knows the repository directory */
        const char *base = repolib_repository_attr_get(repository, "render.base");
        if (base && *base) {
            rc = dk_render_gc(base, bundle);
        }
    }
    for (i = 0; i < r.ntags; i++) {
        free(r.tags[i].name);
        free(r.tags[i].tag);
    }
    free(r.tags);
    return rc;
}
