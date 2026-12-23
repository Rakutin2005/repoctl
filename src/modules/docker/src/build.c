#define _GNU_SOURCE
#include "docker_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"

#include <archive.h>
#include <archive_entry.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Build a docker/OCI image archive from the package model: the content tree
 * is the root filesystem of a single uncompressed layer. The archive holds
 * both the OCI layout (oci-layout, index.json, blobs/sha256/...) and the
 * legacy manifest.json, so `docker load` of any version accepts it.
 */

static la_ssize_t dk_aw_write(struct archive *a, void *ctx, const void *buf, size_t n)
{
    (void)a;
    return mc_buf_put((mc_buf_t *)ctx, buf, n) ? -1 : (la_ssize_t)n;
}

static int dk_aw_open(struct archive **out, mc_buf_t *buf)
{
    struct archive *a = archive_write_new();

    if (!a) {
        return -1;
    }
    if (archive_write_set_format_pax_restricted(a) != ARCHIVE_OK ||
        archive_write_set_bytes_in_last_block(a, 1) != ARCHIVE_OK ||
        archive_write_open(a, buf, NULL, dk_aw_write, NULL) != ARCHIVE_OK) {
        archive_write_free(a);
        return -1;
    }
    *out = a;
    return 0;
}

static int dk_aw_file(struct archive *a, const char *path, const void *data, size_t size,
                      unsigned mode, long long mtime)
{
    struct archive_entry *e = archive_entry_new();
    int ok;

    if (!e) {
        return -1;
    }
    archive_entry_set_pathname(e, path);
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, (mode_t)(mode & 07777));
    archive_entry_set_size(e, (la_int64_t)size);
    archive_entry_set_mtime(e, (time_t)mtime, 0);
    ok = archive_write_header(a, e) == ARCHIVE_OK &&
         (!size || archive_write_data(a, data, size) == (la_ssize_t)size);
    archive_entry_free(e);
    return ok ? 0 : -1;
}

static int dk_layer_walk(struct archive *a, const pk_node_t *node, const char *prefix)
{
    size_t i;

    for (i = 0; i < node->nchildren; i++) {
        const pk_node_t *c = node->children[i];
        char *path = NULL;
        struct archive_entry *e;
        int ok;

        if (asprintf(&path, "%s%s", prefix, c->name) < 0) {
            return -1;
        }
        e = archive_entry_new();
        if (!e) {
            free(path);
            return -1;
        }
        archive_entry_set_pathname(e, path);
        archive_entry_set_uid(e, (la_int64_t)c->uid);
        archive_entry_set_gid(e, (la_int64_t)c->gid);
        archive_entry_set_mtime(e, (time_t)c->mtime, 0);
        switch (c->type) {
        case PACKLIB_CONTENT_TYPE_DIR:
            archive_entry_set_filetype(e, AE_IFDIR);
            archive_entry_set_perm(e, (mode_t)(c->mode ? c->mode & 07777 : 0755));
            break;
        case PACKLIB_CONTENT_TYPE_SYMLINK:
            archive_entry_set_filetype(e, AE_IFLNK);
            archive_entry_set_perm(e, 0777);
            archive_entry_set_symlink(e, c->target ? c->target : "");
            break;
        case PACKLIB_CONTENT_TYPE_FILE:
            archive_entry_set_filetype(e, AE_IFREG);
            archive_entry_set_perm(e, (mode_t)(c->mode ? c->mode & 07777 : 0644));
            archive_entry_set_size(e, (la_int64_t)c->size);
            break;
        default:
            archive_entry_free(e);
            free(path);
            continue; /* fifos/devices are not representable portably */
        }
        ok = archive_write_header(a, e) == ARCHIVE_OK;
        if (ok && c->type == PACKLIB_CONTENT_TYPE_FILE && c->size) {
            ok = archive_write_data(a, c->data, c->size) == (la_ssize_t)c->size;
        }
        archive_entry_free(e);
        if (ok && c->type == PACKLIB_CONTENT_TYPE_DIR) {
            char *sub = NULL;
            ok = asprintf(&sub, "%s/", path) >= 0 && dk_layer_walk(a, c, sub) == 0;
            free(sub);
        }
        free(path);
        if (!ok) {
            return -1;
        }
    }
    return 0;
}

static char *dk_sha(const void *data, size_t size)
{
    char *hex = mc_digest_hex("sha256", data, size);
    char *out = NULL;

    if (hex && asprintf(&out, "sha256:%s", hex) < 0) {
        out = NULL;
    }
    free(hex);
    return out;
}

static int dk_blob_path(char **out, const char *digest)
{
    return asprintf(out, "blobs/sha256/%s", digest + 7) < 0 ? -1 : 0;
}

int dk_build_image(const package_t *package, const char *path)
{
    mc_buf_t layer;
    mc_buf_t cfg;
    mc_buf_t man;
    mc_buf_t idx;
    mc_buf_t legacy;
    mc_buf_t outer;
    struct archive *a = NULL;
    char *layer_digest = NULL;
    char *cfg_digest = NULL;
    char *man_digest = NULL;
    char *ref = NULL;
    char *full = NULL;
    char *p = NULL;
    char *tag_owned = NULL;
    const char *tag;
    const char *os;
    int rc = PACKLIB_ERR_IO;

    if (!package || !path || !package->name || !*package->name || !package->root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    /* tag = "<version>[-<release>]" so a "1.2.3-1" version survives a rebuild */
    if (package->version.version && *package->version.version) {
        mc_buf_t t;
        mc_buf_init(&t);
        mc_buf_puts(&t, package->version.version);
        if (package->version.release && *package->version.release) {
            mc_buf_printf(&t, "-%s", package->version.release);
        }
        tag_owned = mc_buf_take(&t, NULL);
    }
    tag = tag_owned ? tag_owned : "latest";
    os = packlib_package_attr_get(package, "docker.os");
    mc_buf_init(&layer);
    mc_buf_init(&cfg);
    mc_buf_init(&man);
    mc_buf_init(&idx);
    mc_buf_init(&legacy);
    mc_buf_init(&outer);

    /* layer */
    if (dk_aw_open(&a, &layer) || dk_layer_walk(a, package->root, "") ||
        archive_write_close(a) != ARCHIVE_OK || layer.failed) {
        goto out;
    }
    archive_write_free(a);
    a = NULL;
    layer_digest = dk_sha(layer.data, layer.len);

    /* config */
    mc_buf_printf(&cfg, "{\"architecture\":\"%s\",\"os\":",
                  dk_arch_to_docker(package->arch));
    mc_buf_json(&cfg, os ? os : "linux");
    mc_buf_puts(&cfg, ",\"config\":{\"Labels\":{\"org.opencontainers.image.title\":");
    mc_buf_json(&cfg, package->summary && *package->summary ? package->summary
                                                            : package->name);
    mc_buf_puts(&cfg, ",\"org.opencontainers.image.version\":");
    mc_buf_json(&cfg, tag);
    if (package->license && *package->license) {
        mc_buf_puts(&cfg, ",\"org.opencontainers.image.licenses\":");
        mc_buf_json(&cfg, package->license);
    }
    if (package->vendor && *package->vendor) {
        mc_buf_puts(&cfg, ",\"org.opencontainers.image.vendor\":");
        mc_buf_json(&cfg, package->vendor);
    }
    mc_buf_printf(&cfg, "}},\"rootfs\":{\"type\":\"layers\",\"diff_ids\":[\"%s\"]},"
                        "\"history\":[{\"created_by\":\"repoctl docker module\"}]}",
                  layer_digest ? layer_digest : "");
    if (!layer_digest || cfg.failed) {
        goto out;
    }
    cfg_digest = dk_sha(cfg.data, cfg.len);

    /* manifest */
    mc_buf_printf(&man, "{\"schemaVersion\":2,\"mediaType\":\"%s\",\"config\":"
                        "{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%zu},"
                        "\"layers\":[{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%zu}]}",
                  DK_MT_OCI_MANIFEST, DK_MT_OCI_CONFIG, cfg_digest ? cfg_digest : "",
                  cfg.len, DK_MT_OCI_LAYER, layer_digest, layer.len);
    if (!cfg_digest || man.failed) {
        goto out;
    }
    man_digest = dk_sha(man.data, man.len);
    if (!man_digest || asprintf(&ref, "%s:%s", package->name, tag) < 0) {
        ref = NULL;
        goto out;
    }
    /* containerd stores fully qualified names: docker.io/[library/]name:tag */
    if (asprintf(&full, "docker.io/%s%s", strchr(package->name, '/') ? "" : "library/",
                 ref) < 0) {
        full = NULL;
        goto out;
    }

    /* index.json + manifest.json */
    mc_buf_printf(&idx, "{\"schemaVersion\":2,\"mediaType\":\"%s\",\"manifests\":"
                        "[{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%zu,"
                        "\"annotations\":{\"io.containerd.image.name\":",
                  DK_MT_OCI_INDEX, DK_MT_OCI_MANIFEST, man_digest, man.len);
    mc_buf_json(&idx, full);
    mc_buf_puts(&idx, ",\"org.opencontainers.image.ref.name\":");
    mc_buf_json(&idx, tag);
    mc_buf_puts(&idx, "}}]}");
    mc_buf_printf(&legacy, "[{\"Config\":\"blobs/sha256/%s\",\"RepoTags\":[",
                  cfg_digest + 7);
    mc_buf_json(&legacy, ref);
    mc_buf_printf(&legacy, "],\"Layers\":[\"blobs/sha256/%s\"]}]", layer_digest + 7);
    if (idx.failed || legacy.failed) {
        goto out;
    }

    /* outer archive */
    if (dk_aw_open(&a, &outer)) {
        goto out;
    }
    if (dk_aw_file(a, "oci-layout", "{\"imageLayoutVersion\":\"1.0.0\"}", 30, 0444, 0)) {
        goto out;
    }
    if (dk_blob_path(&p, layer_digest) || dk_aw_file(a, p, layer.data, layer.len, 0444, 0)) {
        goto out;
    }
    free(p);
    p = NULL;
    if (dk_blob_path(&p, cfg_digest) || dk_aw_file(a, p, cfg.data, cfg.len, 0444, 0)) {
        goto out;
    }
    free(p);
    p = NULL;
    if (dk_blob_path(&p, man_digest) || dk_aw_file(a, p, man.data, man.len, 0444, 0)) {
        goto out;
    }
    if (dk_aw_file(a, "index.json", idx.data, idx.len, 0644, 0) ||
        dk_aw_file(a, "manifest.json", legacy.data, legacy.len, 0644, 0) ||
        archive_write_close(a) != ARCHIVE_OK || outer.failed) {
        goto out;
    }
    rc = mc_write_file(path, outer.data, outer.len);
out:
    free(tag_owned);
    if (a) {
        archive_write_free(a);
    }
    free(p);
    free(ref);
    free(full);
    free(layer_digest);
    free(cfg_digest);
    free(man_digest);
    mc_buf_free(&layer);
    mc_buf_free(&cfg);
    mc_buf_free(&man);
    mc_buf_free(&idx);
    mc_buf_free(&legacy);
    mc_buf_free(&outer);
    return rc;
}
