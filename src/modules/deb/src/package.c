#define _GNU_SOURCE
#include "deb.h"
#include "deb_internal.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/module.h"
#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"

#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEB_CONTROL_MEMBER_MAX (64u << 20)  /* control.tar.* size limit */
#define DEB_CONTROL_FILE_MAX   (4u << 20)   /* ./control size limit */
#define DEB_CHUNK              65536

/* ------------------------------------------------------------------ */
/* nested archive reading: the inner tar is streamed out of the ar     */
/* ------------------------------------------------------------------ */

typedef struct deb_stream {
    struct archive *outer;
    char *chunk;
} deb_stream_t;

static la_ssize_t deb_stream_read(struct archive *inner, void *ctx, const void **buf)
{
    deb_stream_t *s = (deb_stream_t *)ctx;
    la_ssize_t n;

    (void)inner;
    n = archive_read_data(s->outer, s->chunk, DEB_CHUNK);
    *buf = s->chunk;
    return n < 0 ? -1 : n;
}

static struct archive *deb_inner_new(void)
{
    struct archive *a = archive_read_new();

    if (a) {
        archive_read_support_filter_all(a);
        archive_read_support_format_tar(a);
        archive_read_support_format_gnutar(a);
    }
    return a;
}

static const char *deb_entry_rel(const char *path)
{
    while (path[0] == '.' && path[1] == '/') {
        path += 2;
    }
    while (path[0] == '/') {
        path++;
    }
    return path;
}

/* Read ./control from the control tarball (streamed from outer). */
static int deb_read_control(struct archive *outer, char **control, size_t *len)
{
    struct archive *in = deb_inner_new();
    struct archive_entry *e;
    deb_stream_t s;
    int rc = PACKLIB_ERR_PARSE;

    *control = NULL;
    *len = 0;
    s.outer = outer;
    s.chunk = (char *)malloc(DEB_CHUNK);
    if (!in || !s.chunk) {
        archive_read_free(in);
        free(s.chunk);
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open(in, &s, NULL, deb_stream_read, NULL) != ARCHIVE_OK) {
        archive_read_free(in);
        free(s.chunk);
        return PACKLIB_ERR_PARSE;
    }
    while (archive_read_next_header(in, &e) == ARCHIVE_OK) {
        const char *name = deb_entry_rel(archive_entry_pathname(e) ? archive_entry_pathname(e) : "");
        mc_buf_t b;
        char *chunk;

        if (strcmp(name, "control") || archive_entry_filetype(e) != AE_IFREG) {
            continue;
        }
        if (archive_entry_size(e) < 0 || archive_entry_size(e) > DEB_CONTROL_FILE_MAX) {
            break;
        }
        mc_buf_init(&b);
        chunk = (char *)malloc(DEB_CHUNK);
        rc = chunk ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
        while (rc == PACKLIB_OK) {
            la_ssize_t n = archive_read_data(in, chunk, DEB_CHUNK);
            if (n < 0) {
                rc = PACKLIB_ERR_PARSE;
            } else if (n == 0) {
                break;
            } else if (b.len + (size_t)n > DEB_CONTROL_FILE_MAX ||
                       mc_buf_put(&b, chunk, (size_t)n)) {
                rc = PACKLIB_ERR_PARSE;
            }
        }
        free(chunk);
        if (rc == PACKLIB_OK) {
            *control = mc_buf_take(&b, len);
            rc = *control ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
        } else {
            mc_buf_free(&b);
        }
        break;
    }
    archive_read_free(in);
    free(s.chunk);
    return rc;
}

static packlib_content_type_t deb_entry_type(mode_t t)
{
    switch (t) {
    case AE_IFDIR: return PACKLIB_CONTENT_TYPE_DIR;
    case AE_IFLNK: return PACKLIB_CONTENT_TYPE_SYMLINK;
    case AE_IFIFO: return PACKLIB_CONTENT_TYPE_FIFO;
    case AE_IFCHR:
    case AE_IFBLK: return PACKLIB_CONTENT_TYPE_DEVICE;
    default: return PACKLIB_CONTENT_TYPE_FILE;
    }
}

/* File list of the data tarball into the content tree (no data). */
static int deb_read_data_list(struct archive *outer, package_t *pkg)
{
    struct archive *in = deb_inner_new();
    struct archive_entry *e;
    deb_stream_t s;
    int r;

    s.outer = outer;
    s.chunk = (char *)malloc(DEB_CHUNK);
    if (!in || !s.chunk) {
        archive_read_free(in);
        free(s.chunk);
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open(in, &s, NULL, deb_stream_read, NULL) != ARCHIVE_OK) {
        archive_read_free(in);
        free(s.chunk);
        return PACKLIB_ERR_PARSE;
    }
    while ((r = archive_read_next_header(in, &e)) == ARCHIVE_OK) {
        const char *name = deb_entry_rel(archive_entry_pathname(e) ? archive_entry_pathname(e) : "");
        packlib_stat_t st;
        size_t len = strlen(name);
        char *path;

        if (!*name || !strcmp(name, ".")) {
            continue;
        }
        path = (char *)malloc(len + 2);
        if (!path) {
            archive_read_free(in);
            free(s.chunk);
            return PACKLIB_ERR_NOMEM;
        }
        path[0] = '/';
        memcpy(path + 1, name, len + 1);
        while (len && path[len] == '/') {
            path[len--] = '\0';
        }
        memset(&st, 0, sizeof(st));
        st.type = archive_entry_hardlink(e) ? PACKLIB_CONTENT_TYPE_FILE
                                            : deb_entry_type(archive_entry_filetype(e));
        st.mode = (unsigned)archive_entry_perm(e);
        st.uid = (unsigned long long)archive_entry_uid(e);
        st.gid = (unsigned long long)archive_entry_gid(e);
        st.mtime = (long long)archive_entry_mtime(e);
        st.symlink_target = (char *)(uintptr_t)archive_entry_symlink(e);
        /* entries with ".." or conflicting types are ignored, not fatal */
        (void)packlib_package_content_import(pkg, path, &st, NULL, 0);
        free(path);
    }
    archive_read_free(in);
    free(s.chunk);
    return r == ARCHIVE_EOF ? PACKLIB_OK : PACKLIB_ERR_PARSE;
}

static int deb_parse_archive(struct archive *outer, package_t *pkg)
{
    struct archive_entry *e;
    char *control = NULL;
    size_t control_len = 0;
    int have_binary = 0;
    int have_data = 0;
    int rc = PACKLIB_OK;
    int r;

    while (rc == PACKLIB_OK && (r = archive_read_next_header(outer, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e) ? archive_entry_pathname(e) : "";

        if (!strcmp(name, "debian-binary")) {
            char head[8];
            la_ssize_t n = archive_read_data(outer, head, sizeof(head));
            if (n < 4 || strncmp(head, "2.", 2)) {
                rc = PACKLIB_ERR_PARSE;
            }
            have_binary = 1;
        } else if (!strncmp(name, "control.tar", 11)) {
            if (!have_binary || control || archive_entry_size(e) > DEB_CONTROL_MEMBER_MAX) {
                rc = PACKLIB_ERR_PARSE;
            } else {
                rc = deb_read_control(outer, &control, &control_len);
            }
        } else if (!strncmp(name, "data.tar", 8)) {
            if (!control) {
                rc = PACKLIB_ERR_PARSE;
            } else {
                rc = deb_read_data_list(outer, pkg);
                have_data = 1;
            }
        }
    }
    if (rc == PACKLIB_OK && (!have_binary || !control || !have_data)) {
        rc = PACKLIB_ERR_PARSE;
    }
    if (rc == PACKLIB_OK) {
        const char *text = control;
        deb_paragraph_t para;

        if (deb_paragraph_parse(&text, control + control_len, &para) != 1) {
            rc = PACKLIB_ERR_PARSE;
        } else {
            rc = deb_package_from_control(pkg, &para, control, control_len);
            deb_paragraph_free(&para);
        }
    }
    free(control);
    return rc;
}

static struct archive *deb_outer_new(void)
{
    struct archive *a = archive_read_new();

    if (a) {
        archive_read_support_format_ar(a);
    }
    return a;
}

/* Reset a package to an empty state (failed parse => empty name). */
static void deb_reset(const package_parser_t *parser, package_t *pkg)
{
    packlib_package_destroy(pkg);
    *pkg = packlib_package_create(parser);
}

int deb_parse_file(const package_parser_t *parser, const char *path, package_t *out)
{
    struct archive *a;
    int rc;

    if (!path || !out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    a = deb_outer_new();
    if (!a) {
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open_filename(a, path, 1 << 16) != ARCHIVE_OK) {
        archive_read_free(a);
        return PACKLIB_ERR_IO;
    }
    rc = deb_parse_archive(a, out);
    archive_read_free(a);
    if (rc == PACKLIB_OK) {
        rc = mc_pkg_set_file_attrs(out, path);
    }
    if (rc != PACKLIB_OK) {
        deb_reset(parser, out);
    }
    return rc;
}

int deb_parse_memory(const package_parser_t *parser, const unsigned char *data,
                     size_t size, package_t *pkg)
{
    struct archive *a;
    int rc;
    char *sha;
    mc_buf_t b;
    char *num;

    if (!data || !pkg) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    a = deb_outer_new();
    if (!a) {
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open_memory(a, data, size) != ARCHIVE_OK) {
        archive_read_free(a);
        return PACKLIB_ERR_PARSE;
    }
    rc = deb_parse_archive(a, pkg);
    archive_read_free(a);
    if (rc == PACKLIB_OK) {
        sha = mc_digest_hex("sha256", data, size);
        mc_buf_init(&b);
        mc_buf_printf(&b, "%zu", size);
        num = mc_buf_take(&b, NULL);
        if (!sha || !num) {
            rc = PACKLIB_ERR_NOMEM;
        } else {
            packlib_package_attr_set(pkg, "file.sha256", sha);
            packlib_package_attr_set(pkg, "file.size", num);
        }
        free(sha);
        free(num);
    }
    if (rc != PACKLIB_OK) {
        deb_reset(parser, pkg);
    }
    return rc;
}

int deb_parse_fd(const package_parser_t *parser, int fd, package_t *pkg)
{
    struct archive *a = deb_outer_new();
    int rc;

    if (!a) {
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open_fd(a, fd, 1 << 16) != ARCHIVE_OK) {
        archive_read_free(a);
        return PACKLIB_ERR_IO;
    }
    rc = deb_parse_archive(a, pkg);
    archive_read_free(a);
    if (rc != PACKLIB_OK) {
        deb_reset(parser, pkg);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* building a .deb from the model                                      */
/* ------------------------------------------------------------------ */

static la_ssize_t deb_buf_write(struct archive *a, void *ctx, const void *data, size_t n)
{
    (void)a;
    return mc_buf_put((mc_buf_t *)ctx, data, n) ? -1 : (la_ssize_t)n;
}

static struct archive *deb_tar_writer(mc_buf_t *out)
{
    struct archive *w = archive_write_new();

    if (!w) {
        return NULL;
    }
    if (archive_write_set_format_gnutar(w) != ARCHIVE_OK ||
        archive_write_add_filter_gzip(w) != ARCHIVE_OK ||
        archive_write_set_filter_option(w, "gzip", "timestamp", NULL) != ARCHIVE_OK ||
        archive_write_set_bytes_in_last_block(w, 1) != ARCHIVE_OK ||
        archive_write_open(w, out, NULL, deb_buf_write, NULL) != ARCHIVE_OK) {
        archive_write_free(w);
        return NULL;
    }
    return w;
}

static int deb_tar_add(struct archive *w, const char *path, mode_t type, unsigned mode,
                       unsigned long long uid, unsigned long long gid, long long mtime,
                       const void *data, size_t size, const char *target)
{
    struct archive_entry *e = archive_entry_new();
    int rc = PACKLIB_OK;

    if (!e) {
        return PACKLIB_ERR_NOMEM;
    }
    archive_entry_set_pathname(e, path);
    archive_entry_set_filetype(e, type);
    archive_entry_set_perm(e, (mode_t)(mode & 07777));
    archive_entry_set_uid(e, (la_int64_t)uid);
    archive_entry_set_gid(e, (la_int64_t)gid);
    archive_entry_set_uname(e, uid ? "" : "root");
    archive_entry_set_gname(e, gid ? "" : "root");
    archive_entry_set_mtime(e, (time_t)mtime, 0);
    archive_entry_set_size(e, type == AE_IFREG ? (la_int64_t)size : 0);
    if (type == AE_IFLNK) {
        archive_entry_set_symlink(e, target ? target : "");
    }
    if (archive_write_header(w, e) != ARCHIVE_OK) {
        rc = PACKLIB_ERR_IO;
    } else if (type == AE_IFREG && size &&
               archive_write_data(w, data, size) != (la_ssize_t)size) {
        rc = PACKLIB_ERR_IO;
    }
    archive_entry_free(e);
    return rc;
}

typedef struct deb_builder {
    struct archive *data;
    mc_buf_t md5sums;
    unsigned long long installed;
    long long mtime;
    int rc;
} deb_builder_t;

static void deb_build_walk(deb_builder_t *bd, const pk_node_t *node, const char *prefix)
{
    size_t i;

    for (i = 0; i < node->nchildren && bd->rc == PACKLIB_OK; i++) {
        const pk_node_t *c = node->children[i];
        char *path = NULL;
        long long mtime = c->mtime ? c->mtime : bd->mtime;

        if (asprintf(&path, "%s/%s", prefix, c->name) < 0) {
            bd->rc = PACKLIB_ERR_NOMEM;
            return;
        }
        switch (c->type) {
        case PACKLIB_CONTENT_TYPE_DIR: {
            char *dirpath = NULL;
            if (asprintf(&dirpath, "%s/", path) < 0) {
                bd->rc = PACKLIB_ERR_NOMEM;
                break;
            }
            bd->rc = deb_tar_add(bd->data, dirpath, AE_IFDIR, c->mode ? c->mode : 0755,
                                 c->uid, c->gid, mtime, NULL, 0, NULL);
            free(dirpath);
            if (bd->rc == PACKLIB_OK) {
                deb_build_walk(bd, c, path);
            }
            break;
        }
        case PACKLIB_CONTENT_TYPE_SYMLINK:
            bd->rc = deb_tar_add(bd->data, path, AE_IFLNK, c->mode ? c->mode : 0777,
                                 c->uid, c->gid, mtime, NULL, 0, c->target);
            break;
        case PACKLIB_CONTENT_TYPE_FILE: {
            char *md5 = mc_digest_hex("md5", c->data, c->size);
            bd->rc = deb_tar_add(bd->data, path, AE_IFREG, c->mode ? c->mode : 0644,
                                 c->uid, c->gid, mtime, c->data, c->size, NULL);
            if (md5) {
                mc_buf_printf(&bd->md5sums, "%s  %s\n", md5, path + 2);
            } else {
                bd->rc = PACKLIB_ERR_NOMEM;
            }
            free(md5);
            bd->installed += c->size;
            break;
        }
        default:
            /* fifos/devices are not representable in a portable .deb build */
            break;
        }
        free(path);
    }
}

static int deb_ar_member(mc_buf_t *out, const char *name, const void *data, size_t size,
                         long long mtime)
{
    mc_buf_printf(out, "%-16s%-12lld%-6d%-6d%-8s%-10zu`\n", name, mtime, 0, 0, "100644", size);
    mc_buf_put(out, data, size);
    if (size & 1) {
        mc_buf_put(out, "\n", 1);
    }
    return out->failed ? PACKLIB_ERR_NOMEM : PACKLIB_OK;
}

int deb_build(const package_t *pkg, char **data, size_t *size)
{
    deb_builder_t bd;
    mc_buf_t data_tar;
    mc_buf_t control_tar;
    mc_buf_t ar;
    struct archive *ctl;
    package_t copy;
    char *control = NULL;
    char *kib = NULL;
    const char *epoch_env;

    if (!pkg || !pkg->name || !*pkg->name || !data || !size) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *data = NULL;
    *size = 0;
    memset(&bd, 0, sizeof(bd));
    epoch_env = packlib_package_attr_get(pkg, "build.time");
    bd.mtime = epoch_env ? strtoll(epoch_env, NULL, 10) : mc_now();
    mc_buf_init(&bd.md5sums);
    mc_buf_init(&data_tar);
    bd.data = deb_tar_writer(&data_tar);
    if (!bd.data) {
        return PACKLIB_ERR_NOMEM;
    }
    bd.rc = deb_tar_add(bd.data, "./", AE_IFDIR, 0755, 0, 0, bd.mtime, NULL, 0, NULL);
    if (bd.rc == PACKLIB_OK && pkg->root) {
        deb_build_walk(&bd, pkg->root, ".");
    }
    if (archive_write_close(bd.data) != ARCHIVE_OK && bd.rc == PACKLIB_OK) {
        bd.rc = PACKLIB_ERR_IO;
    }
    archive_write_free(bd.data);
    if (bd.rc != PACKLIB_OK) {
        mc_buf_free(&data_tar);
        mc_buf_free(&bd.md5sums);
        return bd.rc;
    }

    /* control: regenerate Installed-Size from the payload */
    copy = packlib_package_clone(pkg);
    packlib_package_attr_remove(&copy, "deb.installed_size");
    if (asprintf(&kib, "%llu", (bd.installed + 1023) / 1024) >= 0) {
        packlib_package_attr_set(&copy, "deb.installed_size", kib);
    }
    free(kib);
    control = deb_control_generate(&copy);
    packlib_package_destroy(&copy);
    if (!control) {
        mc_buf_free(&data_tar);
        mc_buf_free(&bd.md5sums);
        return PACKLIB_ERR_NOMEM;
    }

    mc_buf_init(&control_tar);
    ctl = deb_tar_writer(&control_tar);
    bd.rc = ctl ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
    if (bd.rc == PACKLIB_OK) {
        bd.rc = deb_tar_add(ctl, "./", AE_IFDIR, 0755, 0, 0, bd.mtime, NULL, 0, NULL);
    }
    if (bd.rc == PACKLIB_OK) {
        bd.rc = deb_tar_add(ctl, "./control", AE_IFREG, 0644, 0, 0, bd.mtime, control,
                            strlen(control), NULL);
    }
    if (bd.rc == PACKLIB_OK && bd.md5sums.len) {
        bd.rc = deb_tar_add(ctl, "./md5sums", AE_IFREG, 0644, 0, 0, bd.mtime,
                            bd.md5sums.data, bd.md5sums.len, NULL);
    }
    if (ctl) {
        if (archive_write_close(ctl) != ARCHIVE_OK && bd.rc == PACKLIB_OK) {
            bd.rc = PACKLIB_ERR_IO;
        }
        archive_write_free(ctl);
    }
    free(control);
    mc_buf_free(&bd.md5sums);

    mc_buf_init(&ar);
    if (bd.rc == PACKLIB_OK) {
        mc_buf_puts(&ar, "!<arch>\n");
        bd.rc = deb_ar_member(&ar, "debian-binary", "2.0\n", 4, bd.mtime);
    }
    if (bd.rc == PACKLIB_OK) {
        bd.rc = deb_ar_member(&ar, "control.tar.gz", control_tar.data, control_tar.len,
                              bd.mtime);
    }
    if (bd.rc == PACKLIB_OK) {
        bd.rc = deb_ar_member(&ar, "data.tar.gz", data_tar.data, data_tar.len, bd.mtime);
    }
    mc_buf_free(&control_tar);
    mc_buf_free(&data_tar);
    if (bd.rc != PACKLIB_OK) {
        mc_buf_free(&ar);
        return bd.rc;
    }
    *data = mc_buf_take(&ar, size);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

/* ------------------------------------------------------------------ */
/* exported packlib entry points                                        */
/* ------------------------------------------------------------------ */

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    package_t out = packlib_package_create(parser);

    (void)deb_parse_file(parser, path, &out);
    return out;
}

/* Bytes of the package as a .deb: built from the model or the source file. */
static int deb_package_bytes(const package_t *pkg, char **data, size_t *size)
{
    const char *src;

    if (mc_pkg_has_content_data(pkg)) {
        return deb_build(pkg, data, size);
    }
    src = packlib_package_attr_get(pkg, "file.source");
    if (src && *src) {
        return mc_read_file(src, data, size);
    }
    return PACKLIB_ERR_UNSUPPORTED;
}

int packlib_package_fflush(const package_parser_t *parser, package_t *package,
                           const char *path)
{
    const char *src;
    char *data = NULL;
    size_t size = 0;
    int rc;

    (void)parser;
    if (!package || !path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (!mc_pkg_has_content_data(package)) {
        src = packlib_package_attr_get(package, "file.source");
        if (!src || !*src) {
            return PACKLIB_ERR_UNSUPPORTED;
        }
        return mc_copy_file(src, path);
    }
    rc = deb_build(package, &data, &size);
    if (rc == PACKLIB_OK) {
        rc = mc_write_file(path, data, size);
    }
    free(data);
    return rc;
}

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    package_t out = packlib_package_create(parser);
    size_t size = 0;
    const char *payload = mc_memory_unwrap(data, &size);

    if (payload) {
        (void)deb_parse_memory(parser, (const unsigned char *)payload, size, &out);
    }
    return out;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package,
                           size_t *size, char **data)
{
    char *raw = NULL;
    size_t raw_size = 0;
    int rc;

    (void)parser;
    if (!size || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    rc = deb_package_bytes(package, &raw, &raw_size);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    *data = mc_memory_wrap(raw, raw_size, size);
    free(raw);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

const char *packlib_module_name(const package_parser_t *parser)
{
    (void)parser;
    return "deb";
}
