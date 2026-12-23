/*
 * packlib_package_rewrite for .deb: metadata editing of a stored package.
 *
 * The ar container is re-assembled member by member:
 *   debian-binary      copied
 *   control.tar[.*]    re-packed (same compression) with a new ./control;
 *                      md5sums, conffiles, maintainer scripts, ... copied
 *   data.tar[.*]       copied byte for byte (streamed, never in memory)
 *   _gpg*              dropped (signatures no longer match)
 *   anything else      copied
 *
 * The new control paragraph is generated from the edited model for the
 * fields the editor owns; every other field of the original paragraph
 * (Source, Essential, Built-Using, ...) is kept.
 */
#define _GNU_SOURCE
#include "deb_internal.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/error.h"
#include "packlib/package/rewrite.h"

#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEB_AR_MAGIC "!<arch>\n"
#define DEB_AR_HEADER 60u
#define DEB_RW_CONTROL_MAX (64ull << 20)

/* Fields written from the edited model (case-insensitive, RFC 822). */
static int deb_rw_owned(const char *name)
{
    const char *const owned[] = { "Package", "Version", "Architecture", "Maintainer",
                                  "Installed-Size", "Section", "Priority", "Multi-Arch",
                                  "Homepage", "Pre-Depends", "Depends", "Recommends",
                                  "Suggests", "Enhances", "Breaks", "Conflicts",
                                  "Replaces", "Provides", "Description", "Origin" };
    size_t i;

    for (i = 0; i < sizeof(owned) / sizeof(owned[0]); i++) {
        if (!strcasecmp(name, owned[i])) {
            return 1;
        }
    }
    return 0;
}

static void deb_rw_field(mc_buf_t *b, const deb_field_t *f)
{
    mc_buf_printf(b, "%s: %s\n", f->name, f->value ? f->value : "");
}

/* New control text: model fields + preserved foreign fields + Description. */
static char *deb_rw_control(const package_t *edited, const char *old, size_t oldlen)
{
    char *gen = deb_control_generate(edited);
    const char *p;
    deb_paragraph_t g;
    deb_paragraph_t o;
    mc_buf_t b;
    size_t i;
    int have_o;

    if (!gen) {
        return NULL;
    }
    p = gen;
    if (deb_paragraph_parse(&p, gen + strlen(gen), &g) != 1) {
        free(gen);
        return NULL;
    }
    p = old;
    have_o = deb_paragraph_parse(&p, old + oldlen, &o) == 1;
    mc_buf_init(&b);
    for (i = 0; i < g.count; i++) {
        if (strcasecmp(g.fields[i].name, "Description")) {
            deb_rw_field(&b, &g.fields[i]);
        }
        if (!strcasecmp(g.fields[i].name, "Maintainer") && edited->vendor &&
            *edited->vendor) {
            mc_buf_printf(&b, "Origin: %s\n", edited->vendor);
        }
    }
    for (i = 0; have_o && i < o.count; i++) {
        if (!deb_rw_owned(o.fields[i].name) && !deb_paragraph_get(&g, o.fields[i].name)) {
            deb_rw_field(&b, &o.fields[i]);
        }
    }
    for (i = 0; i < g.count; i++) {
        if (!strcasecmp(g.fields[i].name, "Description")) {
            deb_rw_field(&b, &g.fields[i]);
        }
    }
    deb_paragraph_free(&g);
    if (have_o) {
        deb_paragraph_free(&o);
    }
    free(gen);
    return mc_buf_take(&b, NULL);
}

static la_ssize_t deb_rw_buf_write(struct archive *a, void *ctx, const void *data, size_t n)
{
    (void)a;
    return mc_buf_put((mc_buf_t *)ctx, data, n) ? -1 : (la_ssize_t)n;
}

static int deb_rw_filter(struct archive *w, const char *member)
{
    const char *ext = member + strlen("control.tar");

    if (!*ext) {
        return ARCHIVE_OK;
    }
    if (!strcmp(ext, ".gz")) {
        if (archive_write_add_filter_gzip(w) != ARCHIVE_OK) {
            return ARCHIVE_FATAL;
        }
        return archive_write_set_filter_option(w, "gzip", "timestamp", NULL);
    }
    if (!strcmp(ext, ".xz")) {
        return archive_write_add_filter_xz(w);
    }
    if (!strcmp(ext, ".zst")) {
        return archive_write_add_filter_zstd(w);
    }
    return ARCHIVE_FATAL;
}

/* Re-pack control.tar.*: ./control replaced, every other member copied. */
static int deb_rw_control_tar(const package_t *edited, const char *member,
                              const char *in, size_t inlen, mc_buf_t *out)
{
    struct archive *r = archive_read_new();
    struct archive *w = archive_write_new();
    struct archive_entry *e;
    char *chunk = (char *)malloc(1u << 16);
    int replaced = 0;
    int rc = PACKLIB_OK;
    int x;

    if (!r || !w || !chunk) {
        rc = PACKLIB_ERR_NOMEM;
        goto out;
    }
    archive_read_support_filter_all(r);
    archive_read_support_format_tar(r);
    if (archive_read_open_memory(r, in, inlen) != ARCHIVE_OK ||
        archive_write_set_format_gnutar(w) != ARCHIVE_OK || deb_rw_filter(w, member) != ARCHIVE_OK ||
        archive_write_set_bytes_in_last_block(w, 1) != ARCHIVE_OK ||
        archive_write_open(w, out, NULL, deb_rw_buf_write, NULL) != ARCHIVE_OK) {
        rc = PACKLIB_ERR_PARSE;
        goto out;
    }
    while (rc == PACKLIB_OK && (x = archive_read_next_header(r, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e) ? archive_entry_pathname(e) : "";
        mc_buf_t data;

        mc_buf_init(&data);
        for (;;) {
            la_ssize_t n = archive_read_data(r, chunk, 1u << 16);
            if (n < 0) {
                rc = PACKLIB_ERR_PARSE;
                break;
            }
            if (n == 0) {
                break;
            }
            if (mc_buf_put(&data, chunk, (size_t)n)) {
                rc = PACKLIB_ERR_NOMEM;
                break;
            }
        }
        if (rc == PACKLIB_OK && archive_entry_filetype(e) == AE_IFREG &&
            (!strcmp(name, "./control") || !strcmp(name, "control"))) {
            char *text = deb_rw_control(edited, data.data ? data.data : "", data.len);

            if (!text) {
                rc = PACKLIB_ERR_NOMEM;
            } else {
                mc_buf_free(&data);
                data.data = text;
                data.len = strlen(text);
                archive_entry_set_size(e, (la_int64_t)data.len);
                replaced = 1;
            }
        }
        if (rc == PACKLIB_OK && archive_write_header(w, e) != ARCHIVE_OK) {
            rc = PACKLIB_ERR_IO;
        }
        if (rc == PACKLIB_OK && archive_entry_filetype(e) == AE_IFREG && data.len &&
            archive_write_data(w, data.data, data.len) != (la_ssize_t)data.len) {
            rc = PACKLIB_ERR_IO;
        }
        mc_buf_free(&data);
    }
    if (rc == PACKLIB_OK && !replaced) {
        rc = PACKLIB_ERR_PARSE;
    }
    if (archive_write_close(w) != ARCHIVE_OK && rc == PACKLIB_OK) {
        rc = PACKLIB_ERR_IO;
    }
out:
    archive_read_free(r);
    archive_write_free(w);
    free(chunk);
    return rc;
}

static int deb_rw_pread_all(int fd, char *buf, size_t size, unsigned long long off)
{
    while (size) {
        ssize_t n = pread(fd, buf, size, (off_t)off);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return PACKLIB_ERR_PARSE;
        }
        buf += n;
        size -= (size_t)n;
        off += (unsigned long long)n;
    }
    return PACKLIB_OK;
}

static int deb_rw_ar_header(mc_out_t *o, const char *name, const char *orig_hdr,
                            unsigned long long size)
{
    mc_buf_t h;
    int rc;

    /* keep mtime/uid/gid/mode of the original member, new name and size */
    mc_buf_init(&h);
    mc_buf_printf(&h, "%-16s%.32s%-10llu`\n", name, orig_hdr + 16, size);
    rc = h.failed || h.len != DEB_AR_HEADER ? PACKLIB_ERR_NOMEM
                                            : mc_out_write(o, h.data, h.len);
    mc_buf_free(&h);
    return rc;
}

int packlib_package_rewrite(const package_parser_t *parser, const package_t *edited,
                            const char *src, const char *dst)
{
    struct stat st;
    mc_out_t o;
    char *hdr = NULL;
    char *name = NULL;
    unsigned long long off;
    int fd;
    int have_control = 0;
    int have_data = 0;
    int rc;

    (void)parser;
    if (!edited || !edited->name || !*edited->name || !src || !dst || !strcmp(src, dst)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    fd = open(src, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return errno == ENOENT ? PACKLIB_ERR_NOT_FOUND : PACKLIB_ERR_IO;
    }
    hdr = (char *)malloc(DEB_AR_HEADER + 1);
    name = (char *)malloc(17);
    if (!hdr || !name) {
        free(hdr);
        free(name);
        close(fd);
        return PACKLIB_ERR_NOMEM;
    }
    if (fstat(fd, &st) != 0 || deb_rw_pread_all(fd, hdr, 8, 0) != PACKLIB_OK ||
        memcmp(hdr, DEB_AR_MAGIC, 8)) {
        free(hdr);
        free(name);
        close(fd);
        return PACKLIB_ERR_PARSE;
    }
    rc = mc_out_open(&o, dst);
    if (rc != PACKLIB_OK) {
        free(hdr);
        free(name);
        close(fd);
        return rc;
    }
    rc = mc_out_write(&o, DEB_AR_MAGIC, 8);
    off = 8;
    while (rc == PACKLIB_OK && off < (unsigned long long)st.st_size) {
        unsigned long long size;
        size_t nlen;
        char *endp = NULL;

        if (off + DEB_AR_HEADER > (unsigned long long)st.st_size ||
            deb_rw_pread_all(fd, hdr, DEB_AR_HEADER, off) != PACKLIB_OK ||
            hdr[58] != '`' || hdr[59] != '\n') {
            rc = PACKLIB_ERR_PARSE;
            break;
        }
        hdr[DEB_AR_HEADER] = '\0';
        memcpy(name, hdr, 16);
        name[16] = '\0';
        nlen = 16;
        while (nlen && (name[nlen - 1] == ' ' || name[nlen - 1] == '/')) {
            name[--nlen] = '\0';
        }
        {
            char *sz = strndup(hdr + 48, 10);
            size = sz ? strtoull(sz, &endp, 10) : 0;
            if (!sz || endp == sz) {
                free(sz);
                rc = PACKLIB_ERR_PARSE;
                break;
            }
            free(sz);
        }
        off += DEB_AR_HEADER;
        if (off + size > (unsigned long long)st.st_size) {
            rc = PACKLIB_ERR_PARSE;
            break;
        }
        if (!strncmp(name, "_gpg", 4)) {
            /* origin signatures cover the old control member */
        } else if (!strncmp(name, "control.tar", 11)) {
            char *in;
            mc_buf_t ctl;

            if (have_control || size > DEB_RW_CONTROL_MAX) {
                rc = PACKLIB_ERR_PARSE;
                break;
            }
            in = (char *)malloc(size ? (size_t)size : 1);
            if (!in) {
                rc = PACKLIB_ERR_NOMEM;
                break;
            }
            mc_buf_init(&ctl);
            rc = deb_rw_pread_all(fd, in, (size_t)size, off);
            if (rc == PACKLIB_OK) {
                rc = deb_rw_control_tar(edited, name, in, (size_t)size, &ctl);
            }
            if (rc == PACKLIB_OK) {
                rc = deb_rw_ar_header(&o, name, hdr, ctl.len);
            }
            if (rc == PACKLIB_OK) {
                rc = mc_out_write(&o, ctl.data, ctl.len);
            }
            if (rc == PACKLIB_OK && (ctl.len & 1)) {
                rc = mc_out_write(&o, "\n", 1);
            }
            mc_buf_free(&ctl);
            free(in);
            have_control = 1;
        } else {
            /* debian-binary, data.tar.* and unknown members: verbatim */
            if (!strncmp(name, "data.tar", 8)) {
                have_data = 1;
            }
            rc = mc_out_write(&o, hdr, DEB_AR_HEADER);
            if (rc == PACKLIB_OK) {
                rc = mc_out_copy_range(&o, fd, off, size);
            }
            if (rc == PACKLIB_OK && (size & 1)) {
                rc = mc_out_write(&o, "\n", 1);
            }
        }
        off += size + (size & 1);
    }
    if (rc == PACKLIB_OK && (!have_control || !have_data)) {
        rc = PACKLIB_ERR_PARSE;
    }
    close(fd);
    free(hdr);
    free(name);
    if (rc != PACKLIB_OK) {
        mc_out_abort(&o);
        return rc;
    }
    return mc_out_commit(&o);
}
