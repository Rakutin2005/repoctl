#define _GNU_SOURCE
#include "docker_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/package.h"
#include "repolib/index.h"
#include "repolib/registry.h"
#include "repolib/repository.h"
#include "repolib/storage.h"

#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Layer storage of the docker module.
 *
 *   <repo>/blobs/sha256/<hex>                 config + layer blobs, once per repository
 *   <repo>/pool/<name>/<tag>/manifest.json    image manifest (exact registry bytes)
 *
 * An upload (docker save / OCI archive) is split into its blobs at import
 * time; blobs already present are reused. Nothing else is stored.
 */

#define DK_COPY_CHUNK (1u << 20)

static int dk_mkdirs(const char *path)
{
    char *tmp = strdup(path);
    char *p;
    int rc = 0;

    if (!tmp) {
        return -1;
    }
    for (p = tmp + 1; *p && rc == 0; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                rc = -1;
            }
            *p = '/';
        }
    }
    if (rc == 0 && mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        rc = -1;
    }
    free(tmp);
    return rc;
}

static void dk_sync_dir(const char *file)
{
    char *dir = strdup(file);
    char *slash = dir ? strrchr(dir, '/') : NULL;
    int fd;

    if (slash) {
        *slash = '\0';
        fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0) {
            (void)fsync(fd);
            close(fd);
        }
    }
    free(dir);
}

/*
 * Copy `length` bytes at `offset` of `src` into blob file `dest` through
 * "<dest>.rndr-progress", verify the sha256 and rename. An existing blob of
 * the right size is reused as is (content addressed).
 */
static int dk_store_blob(const char *src, unsigned long long offset,
                         unsigned long long length, const char *digest, const char *dest)
{
    struct stat st;
    char *tmp = NULL;
    char *chunk = NULL;
    char *hex = NULL;
    int in = -1;
    int out = -1;
    unsigned long long left = length;
    int rc = REPOLIB_ERR_IO;

    if (stat(dest, &st) == 0 && S_ISREG(st.st_mode) &&
        (unsigned long long)st.st_size == length) {
        return REPOLIB_OK; /* deduplicated */
    }
    if (asprintf(&tmp, "%s%s", dest, REPOLIB_BUNDLE_PROGRESS_SUFFIX) < 0) {
        return REPOLIB_ERR_NOMEM;
    }
    chunk = (char *)malloc(DK_COPY_CHUNK);
    in = open(src, O_RDONLY | O_CLOEXEC);
    out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (!chunk || in < 0 || out < 0 || lseek(in, (off_t)offset, SEEK_SET) < 0) {
        goto out;
    }
    while (left) {
        size_t want = left < DK_COPY_CHUNK ? (size_t)left : DK_COPY_CHUNK;
        ssize_t n = read(in, chunk, want);
        size_t done = 0;

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            goto out;
        }
        while (done < (size_t)n) {
            ssize_t w = write(out, chunk + done, (size_t)n - done);
            if (w < 0 && errno == EINTR) {
                continue;
            }
            if (w <= 0) {
                goto out;
            }
            done += (size_t)w;
        }
        left -= (unsigned long long)n;
    }
    if (fsync(out) != 0) {
        goto out;
    }
    close(out);
    out = -1;
    hex = mc_file_digest_hex("sha256", tmp, NULL);
    if (!hex || strcmp(hex, digest + 7)) {
        rc = REPOLIB_ERR_PARSE; /* the archive lied about the blob */
        goto out;
    }
    if (rename(tmp, dest) != 0) {
        goto out;
    }
    dk_sync_dir(dest);
    rc = REPOLIB_OK;
out:
    if (out >= 0) {
        close(out);
    }
    if (in >= 0) {
        close(in);
    }
    if (rc != REPOLIB_OK) {
        unlink(tmp);
    }
    free(hex);
    free(chunk);
    free(tmp);
    return rc;
}

/* Remove every entry of a version directory except manifest.json. */
static int dk_clear_version_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = 0;

    if (!d) {
        return errno == ENOENT ? 0 : -1;
    }
    while ((e = readdir(d)) != NULL) {
        char *p;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") ||
            !strcmp(e->d_name, DK_MANIFEST_NAME)) {
            continue;
        }
        p = dk_join(dir, e->d_name);
        if (!p || unlink(p) != 0) {
            rc = -1;
        }
        free(p);
    }
    closedir(d);
    return rc;
}

int repolib_repository_import(const package_parser_t *parser, const char *dir,
                              const char *file, const package_t *package,
                              const char *version, unsigned flags, char **location)
{
    package_t parsed;
    const package_t *pkg = package;
    const char *source;
    const char *manifest;
    char *abs_file = NULL;
    char *rel = NULL;
    char *vdir = NULL;
    char *vdir_off = NULL;
    char *mpath = NULL;
    char *blobs = NULL;
    struct stat st;
    size_t i;
    int have_parsed = 0;
    int rc = REPOLIB_OK;

    memset(&parsed, 0, sizeof(parsed));
    if (!dir || !file || !package || !version || !location) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *location = NULL;
    /* blob offsets refer to the file the package was parsed from */
    source = packlib_package_attr_get(package, "file.source");
    abs_file = realpath(file, NULL);
    if (!source || !abs_file || strcmp(source, abs_file) ||
        packlib_package_attr_get(package, "docker.storage")) {
        parsed = packlib_package_create(parser);
        have_parsed = 1;
        if (dk_parse_file(parser, file, &parsed) != PACKLIB_OK) {
            rc = REPOLIB_ERR_PARSE;
            goto out;
        }
        if (packlib_package_attr_get(&parsed, "docker.storage")) {
            rc = REPOLIB_ERR_UNSUPPORTED; /* a bare manifest has no blobs to import */
            goto out;
        }
        pkg = &parsed;
    }
    manifest = packlib_package_attr_get(pkg, "docker.manifest");
    if (!pkg->name || !manifest || !repolib_storage_name_valid(pkg->name) ||
        !repolib_storage_version_valid(version)) {
        rc = REPOLIB_ERR_INVALID_ARG;
        goto out;
    }
    if (asprintf(&rel, REPOLIB_STORAGE_POOL "/%s/%s/" DK_MANIFEST_NAME, pkg->name,
                 version) < 0 ||
        asprintf(&vdir, "%s/" REPOLIB_STORAGE_POOL "/%s/%s", dir, pkg->name, version) < 0 ||
        asprintf(&vdir_off, "%s" REPOLIB_STORAGE_DISABLED_SUFFIX, vdir) < 0 ||
        !(mpath = dk_join(dir, rel)) || !(blobs = dk_join(dir, DK_BLOBS_DIR))) {
        rc = REPOLIB_ERR_NOMEM;
        goto out;
    }
    if (lstat(vdir_off, &st) == 0 ||
        (lstat(vdir, &st) == 0 && !(flags & REPOLIB_IMPORT_FORCE))) {
        rc = REPOLIB_ERR_CONFLICT;
        goto out;
    }
    if (lstat(vdir, &st) == 0 && !S_ISDIR(st.st_mode)) {
        rc = REPOLIB_ERR_CONFLICT; /* an alias symlink: not a version */
        goto out;
    }
    if (dk_mkdirs(blobs) != 0) {
        rc = REPOLIB_ERR_IO;
        goto out;
    }
    /* every blob of the archive, verified, deduplicated */
    for (i = 0; rc == REPOLIB_OK; i++) {
        const char *b = packlib_package_attr_nth(pkg, "docker.blob", i);
        char *digest;
        char *dest;
        unsigned long long off = 0;
        unsigned long long len = 0;
        const char *sp;

        if (!b) {
            break;
        }
        sp = strchr(b, ' ');
        digest = sp ? strndup(b, (size_t)(sp - b)) : NULL;
        if (!digest || !dk_digest_valid(digest) ||
            sscanf(sp + 1, "%llu %llu", &off, &len) != 2) {
            free(digest);
            rc = REPOLIB_ERR_PARSE;
            break;
        }
        dest = dk_blob_file(dir, digest);
        rc = dest ? dk_store_blob(file, off, len, digest, dest) : REPOLIB_ERR_NOMEM;
        free(dest);
        free(digest);
    }
    if (rc != REPOLIB_OK) {
        goto out;
    }
    /* the manifest must only reference blobs that are now stored */
    {
        package_t check = packlib_package_create(parser);
        int ok = dk_stored_package(manifest, strlen(manifest), dir, pkg->name, version,
                                   &check) == PACKLIB_OK;
        size_t k;
        for (k = 0; ok; k++) {
            const char *l = packlib_package_attr_nth(&check, "docker.layer", k);
            char *lf;
            if (!l) {
                break;
            }
            lf = dk_blob_file(dir, l);
            ok = lf && stat(lf, &st) == 0;
            free(lf);
        }
        packlib_package_destroy(&check);
        if (!ok) {
            rc = REPOLIB_ERR_PARSE;
            goto out;
        }
    }
    if (dk_mkdirs(vdir) != 0 || dk_clear_version_dir(vdir) != 0 ||
        mc_write_file(mpath, manifest, strlen(manifest)) != PACKLIB_OK) {
        rc = REPOLIB_ERR_IO;
        goto out;
    }
    dk_sync_dir(mpath);
    unlink(file); /* the archive is not kept */
    *location = rel;
    rel = NULL;
out:
    if (have_parsed) {
        packlib_package_destroy(&parsed);
    }
    free(abs_file);
    free(rel);
    free(vdir);
    free(vdir_off);
    free(mpath);
    free(blobs);
    return rc;
}

/* ------------------------------------------------------------------ */
/* index: the register rebuilt from the rendered v2/ tree              */
/* ------------------------------------------------------------------ */

static int dk_read_json(const char *root, const char *rel, dk_json_t **doc)
{
    char *path = dk_join(root, rel);
    char *data = NULL;
    size_t size = 0;
    int rc;

    *doc = NULL;
    if (!path) {
        return REPOLIB_ERR_NOMEM;
    }
    rc = mc_read_file(path, &data, &size);
    free(path);
    if (rc != PACKLIB_OK) {
        return rc == PACKLIB_ERR_NOT_FOUND ? REPOLIB_ERR_NOT_FOUND : REPOLIB_ERR_IO;
    }
    rc = dk_json_parse(data, size, doc) || (*doc)->type != DK_JOBJ ? REPOLIB_ERR_PARSE
                                                                    : REPOLIB_OK;
    free(data);
    if (rc != REPOLIB_OK) {
        dk_json_free(*doc);
        *doc = NULL;
    }
    return rc;
}

/* Classification of a published tag by the pool entry with its name. */
typedef enum dk_tagkind {
    DK_TAG_VERSION = 0, /* pool/<name>/<tag>/ directory (or missing: stale) */
    DK_TAG_ALIAS,       /* pool/<name>/<tag> -> <version> symlink */
    DK_TAG_LEGACY       /* pool/<name>/<tag>/image.tar: parsed by the caller */
} dk_tagkind_t;

static dk_tagkind_t dk_tag_kind(const char *root, const char *name, const char *tag,
                                char **target)
{
    char *p = NULL;
    char *legacy = NULL;
    struct stat st;
    dk_tagkind_t kind = DK_TAG_VERSION;

    *target = NULL;
    if (asprintf(&p, "%s/" REPOLIB_STORAGE_POOL "/%s/%s", root, name, tag) < 0) {
        return DK_TAG_VERSION;
    }
    if (lstat(p, &st) == 0 && S_ISLNK(st.st_mode)) {
        size_t cap = (size_t)st.st_size + 2;
        char *t = (char *)malloc(cap);
        ssize_t n = t ? readlink(p, t, cap - 1) : -1;
        if (n > 0 && (size_t)n < cap - 1) {
            t[n] = '\0';
            *target = t;
            kind = DK_TAG_ALIAS;
        } else {
            free(t);
        }
    } else if ((legacy = dk_join(p, "image.tar")) != NULL && stat(legacy, &st) == 0) {
        kind = DK_TAG_LEGACY;
    }
    free(legacy);
    free(p);
    return kind;
}

static int dk_index_name(const package_parser_t *parser, const char *root, const char *name,
                         repolib_repository_t *repo)
{
    dk_json_t *list = NULL;
    const dk_json_t *tags;
    char *rel = NULL;
    char **targets = NULL;
    dk_tagkind_t *kinds = NULL;
    size_t n;
    size_t i;
    int rc;

    if (!repolib_storage_name_valid(name) ||
        asprintf(&rel, "v2/%s/tags/list", name) < 0) {
        return REPOLIB_ERR_PARSE;
    }
    rc = dk_read_json(root, rel, &list);
    free(rel);
    rel = NULL;
    if (rc != REPOLIB_OK) {
        return rc == REPOLIB_ERR_NOT_FOUND ? REPOLIB_OK : rc;
    }
    tags = dk_json_get(list, "tags");
    n = tags && tags->type == DK_JARR ? tags->count : 0;
    targets = (char **)calloc(n ? n : 1, sizeof(*targets));
    kinds = (dk_tagkind_t *)calloc(n ? n : 1, sizeof(*kinds));
    if (!targets || !kinds) {
        rc = REPOLIB_ERR_NOMEM;
        goto out;
    }
    for (i = 0; i < n; i++) {
        kinds[i] = tags->items[i]->type == DK_JSTR &&
                           repolib_storage_version_valid(tags->items[i]->text)
                       ? dk_tag_kind(root, name, tags->items[i]->text, &targets[i])
                       : DK_TAG_LEGACY; /* unusable: skip */
    }
    for (i = 0; i < n && rc == REPOLIB_OK; i++) {
        const char *tag = tags->items[i]->text;
        char *mdata = NULL;
        size_t mlen = 0;
        char *mfile = NULL;
        package_t pkg;
        size_t k;

        if (kinds[i] != DK_TAG_VERSION) {
            continue;
        }
        if (asprintf(&rel, "v2/%s/manifests/%s", name, tag) < 0 ||
            !(mfile = dk_join(root, rel))) {
            free(rel);
            rel = NULL;
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        free(rel);
        rel = NULL;
        if (mc_read_file(mfile, &mdata, &mlen) != PACKLIB_OK) {
            free(mfile);
            continue; /* not rendered completely: the caller parses the pool file */
        }
        free(mfile);
        pkg = packlib_package_create(parser);
        if (dk_stored_package(mdata, mlen, root, name, tag, &pkg) == PACKLIB_OK) {
            char size[32];
            if (asprintf(&rel, REPOLIB_STORAGE_POOL "/%s/%s/" DK_MANIFEST_NAME, name, tag) <
                0) {
                rel = NULL;
            }
            snprintf(size, sizeof(size), "%zu", mlen);
            packlib_package_attr_set(&pkg, REPOLIB_ATTR_LOCATION, rel ? rel : "");
            packlib_package_attr_set(&pkg, REPOLIB_ATTR_FILE_SIZE, size);
            for (k = 0; k < n; k++) {
                if (kinds[k] == DK_TAG_ALIAS && targets[k] && !strcmp(targets[k], tag)) {
                    packlib_package_attr_add(&pkg, REPOLIB_ATTR_ALIAS, tags->items[k]->text);
                }
            }
            free(rel);
            rel = NULL;
            rc = mc_repo_add_package(repo, &pkg);
        }
        packlib_package_destroy(&pkg);
        free(mdata);
    }
out:
    for (i = 0; targets && i < n; i++) {
        free(targets[i]);
    }
    free(targets);
    free(kinds);
    dk_json_free(list);
    return rc;
}

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out)
{
    dk_json_t *catalog = NULL;
    const dk_json_t *names;
    repolib_repository_t *repo = NULL;
    const char *base;
    size_t i;
    int rc;

    if (!dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rc = dk_read_json(dir, "v2/_catalog", &catalog);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    names = dk_json_get(catalog, "repositories");
    if (!names || names->type != DK_JARR) {
        dk_json_free(catalog);
        return REPOLIB_ERR_PARSE;
    }
    base = strrchr(dir, '/');
    rc = repolib_repository_create(base && base[1] ? base + 1 : dir, &repo);
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
    }
    for (i = 0; rc == REPOLIB_OK && i < names->count; i++) {
        if (names->items[i]->type == DK_JSTR) {
            rc = dk_index_name(parser, dir, names->items[i]->text, repo);
        }
    }
    dk_json_free(catalog);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}

/* ------------------------------------------------------------------ */
/* garbage collection support for the renderer                         */
/* ------------------------------------------------------------------ */

typedef struct dk_refs {
    char **hex;
    size_t n;
    size_t cap;
    int failed;
} dk_refs_t;

static void dk_refs_add(dk_refs_t *r, const char *digest)
{
    if (r->failed || !dk_digest_valid(digest)) {
        return;
    }
    if (r->n == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 64;
        char **grown = (char **)realloc(r->hex, cap * sizeof(*grown));
        if (!grown) {
            r->failed = 1;
            return;
        }
        r->hex = grown;
        r->cap = cap;
    }
    r->hex[r->n] = strdup(digest + 7);
    if (!r->hex[r->n]) {
        r->failed = 1;
        return;
    }
    r->n++;
}

static int dk_gc_visit(void *ctx, const repolib_storage_item_t *item)
{
    dk_refs_t *r = (dk_refs_t *)ctx;
    char *data = NULL;
    size_t size = 0;
    dk_json_t *doc = NULL;
    const dk_json_t *layers;
    size_t i;

    if (strcmp(item->file, DK_MANIFEST_NAME)) {
        return 0; /* legacy image.tar: its blobs are byte ranges of the tar */
    }
    if (mc_read_file(item->abspath, &data, &size) != PACKLIB_OK ||
        dk_json_parse(data, size, &doc) || doc->type != DK_JOBJ) {
        /* an unreadable manifest might reference anything: keep every blob */
        free(data);
        dk_json_free(doc);
        r->failed = 1;
        return 1;
    }
    dk_refs_add(r, dk_json_str(dk_json_get(doc, "config"), "digest"));
    layers = dk_json_get(doc, "layers");
    for (i = 0; layers && layers->type == DK_JARR && i < layers->count; i++) {
        dk_refs_add(r, dk_json_str(layers->items[i], "digest"));
    }
    dk_json_free(doc);
    free(data);
    return r->failed;
}

static int dk_str_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/*
 * KEEP every blob referenced by a manifest in the pool (enabled AND
 * disabled versions) and PRUNE the rest of blobs/. Any doubt -> no pruning.
 */
int dk_render_gc(const char *root, repolib_bundle_t *bundle)
{
    dk_refs_t r;
    size_t i;
    int rc = REPOLIB_OK;

    memset(&r, 0, sizeof(r));
    if (repolib_storage_scan(root, dk_gc_visit, &r) != 0 || r.failed) {
        rc = REPOLIB_OK; /* skip GC, never lose a blob */
        goto out;
    }
    if (r.n) {
        qsort(r.hex, r.n, sizeof(*r.hex), dk_str_cmp);
    }
    for (i = 0; i < r.n && rc == REPOLIB_OK; i++) {
        char *p = NULL;
        if (i && !strcmp(r.hex[i], r.hex[i - 1])) {
            continue;
        }
        if (asprintf(&p, DK_BLOBS_DIR "/%s", r.hex[i]) < 0) {
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        rc = repolib_bundle_add_keep(bundle, p);
        free(p);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, DK_BLOBS_TOP);
    }
out:
    for (i = 0; i < r.n; i++) {
        free(r.hex[i]);
    }
    free(r.hex);
    return rc;
}

/* ------------------------------------------------------------------ */
/* export: a stored image as a loadable archive                        */
/* ------------------------------------------------------------------ */

static int dk_ar_header(struct archive *a, const char *path, unsigned long long size)
{
    struct archive_entry *e = archive_entry_new();
    int ok;

    if (!e) {
        return -1;
    }
    archive_entry_set_pathname(e, path);
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, 0444);
    archive_entry_set_size(e, (la_int64_t)size);
    archive_entry_set_mtime(e, 0, 0);
    ok = archive_write_header(a, e) == ARCHIVE_OK;
    archive_entry_free(e);
    return ok ? 0 : -1;
}

static int dk_ar_bytes(struct archive *a, const char *path, const char *data, size_t size)
{
    if (dk_ar_header(a, path, size)) {
        return -1;
    }
    return !size || archive_write_data(a, data, size) == (la_ssize_t)size ? 0 : -1;
}

static int dk_ar_blob(struct archive *a, const char *root, const char *digest)
{
    char *file = dk_blob_file(root, digest);
    char *name = NULL;
    char *chunk = NULL;
    struct stat st;
    int fd = -1;
    int rc = -1;

    if (!file || stat(file, &st) != 0 || asprintf(&name, DK_BLOBS_DIR "/%s", digest + 7) < 0 ||
        !(chunk = (char *)malloc(DK_COPY_CHUNK)) ||
        (fd = open(file, O_RDONLY | O_CLOEXEC)) < 0 ||
        dk_ar_header(a, name, (unsigned long long)st.st_size)) {
        goto out;
    }
    for (;;) {
        ssize_t n = read(fd, chunk, DK_COPY_CHUNK);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            goto out;
        }
        if (n == 0) {
            break;
        }
        if (archive_write_data(a, chunk, (size_t)n) != n) {
            goto out;
        }
    }
    rc = 0;
out:
    if (fd >= 0) {
        close(fd);
    }
    free(chunk);
    free(name);
    free(file);
    return rc;
}

/* Root of the repository holding a stored image (from its file.source). */
static char *dk_package_root(const package_t *package)
{
    const char *src = packlib_package_attr_get(package, "file.source");
    const char *cfg = packlib_package_attr_get(package, "docker.config.digest");
    char *dir = src ? strdup(src) : NULL;
    char *slash;

    while (dir && (slash = strrchr(dir, '/')) != NULL) {
        char *b;
        struct stat st;

        *slash = '\0';
        if (!*dir) {
            break;
        }
        b = dk_blob_file(dir, cfg);
        if (b && stat(b, &st) == 0) {
            free(b);
            return dir;
        }
        free(b);
    }
    free(dir);
    return NULL;
}

int dk_export_stored(const package_t *package, const char *path)
{
    const char *manifest = packlib_package_attr_get(package, "docker.manifest");
    const char *mdigest = packlib_package_attr_get(package, "docker.manifest.digest");
    const char *cfg = packlib_package_attr_get(package, "docker.config.digest");
    const char *tag = packlib_package_attr_get(package, "docker.tag");
    char *root = dk_package_root(package);
    char *tmp = NULL;
    char *mname = NULL;
    mc_buf_t idx;
    mc_buf_t legacy;
    struct archive *a = NULL;
    size_t i;
    int rc = PACKLIB_ERR_IO;

    mc_buf_init(&idx);
    mc_buf_init(&legacy);
    if (!manifest || !dk_digest_valid(mdigest) || !dk_digest_valid(cfg) || !tag || !root ||
        asprintf(&tmp, "%s%s", path, REPOLIB_BUNDLE_PROGRESS_SUFFIX) < 0 ||
        asprintf(&mname, DK_BLOBS_DIR "/%s", mdigest + 7) < 0) {
        goto out;
    }
    mc_buf_printf(&idx, "{\"schemaVersion\":2,\"mediaType\":\"%s\",\"manifests\":"
                        "[{\"mediaType\":\"%s\",\"digest\":\"%s\",\"size\":%zu,"
                        "\"annotations\":{\"io.containerd.image.name\":",
                  DK_MT_OCI_INDEX, DK_MT_OCI_MANIFEST, mdigest, strlen(manifest));
    {
        char *ref = NULL;
        if (asprintf(&ref, "%s:%s", package->name, tag) < 0) {
            goto out;
        }
        char *full = NULL;
        /* containerd keeps fully qualified names: docker.io/[library/]name:tag */
        if (asprintf(&full, "docker.io/%s%s", strchr(package->name, '/') ? "" : "library/",
                     ref) < 0) {
            free(ref);
            goto out;
        }
        mc_buf_json(&idx, full);
        free(full);
        mc_buf_puts(&idx, ",\"org.opencontainers.image.ref.name\":");
        mc_buf_json(&idx, tag);
        mc_buf_puts(&idx, "}}]}");
        mc_buf_printf(&legacy, "[{\"Config\":\"" DK_BLOBS_DIR "/%s\",\"RepoTags\":[", cfg + 7);
        mc_buf_json(&legacy, ref);
        mc_buf_puts(&legacy, "],\"Layers\":[");
        free(ref);
    }
    for (i = 0;; i++) {
        const char *l = packlib_package_attr_nth(package, "docker.layer", i);
        if (!l) {
            break;
        }
        mc_buf_printf(&legacy, "%s\"" DK_BLOBS_DIR "/%s\"", i ? "," : "", l + 7);
    }
    mc_buf_puts(&legacy, "]}]");
    if (idx.failed || legacy.failed) {
        goto out;
    }
    a = archive_write_new();
    if (!a || archive_write_set_format_pax_restricted(a) != ARCHIVE_OK ||
        archive_write_open_filename(a, tmp) != ARCHIVE_OK) {
        goto out;
    }
    if (dk_ar_bytes(a, "oci-layout", "{\"imageLayoutVersion\":\"1.0.0\"}", 30) ||
        dk_ar_blob(a, root, cfg)) {
        goto out;
    }
    for (i = 0;; i++) {
        const char *l = packlib_package_attr_nth(package, "docker.layer", i);
        if (!l) {
            break;
        }
        if (dk_ar_blob(a, root, l)) {
            goto out;
        }
    }
    if (dk_ar_bytes(a, mname, manifest, strlen(manifest)) ||
        dk_ar_bytes(a, "index.json", idx.data, idx.len) ||
        dk_ar_bytes(a, DK_MANIFEST_NAME, legacy.data, legacy.len) ||
        archive_write_close(a) != ARCHIVE_OK) {
        goto out;
    }
    archive_write_free(a);
    a = NULL;
    rc = rename(tmp, path) == 0 ? PACKLIB_OK : PACKLIB_ERR_IO;
out:
    if (a) {
        archive_write_free(a);
    }
    if (rc != PACKLIB_OK && tmp) {
        unlink(tmp);
    }
    mc_buf_free(&idx);
    mc_buf_free(&legacy);
    free(mname);
    free(tmp);
    free(root);
    return rc;
}
