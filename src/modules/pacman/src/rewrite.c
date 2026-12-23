/*
 * packlib_package_rewrite for pacman packages: metadata editing of a stored
 * package.
 *
 * The archive is re-packed entry by entry with the same compression:
 *   .PKGINFO   regenerated from the edited model; keys the model does not
 *              know (makepkgopt, ...) and the original "size" are kept
 *   .MTREE     copied, except that its ./.PKGINFO line gets the new size and
 *              digests (makepkg records .PKGINFO there)
 *   others     (.BUILDINFO, .INSTALL, files) copied unchanged
 * A detached signature (<file>.sig) is not produced: it would not match.
 */
#define _GNU_SOURCE
#include "pm.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/error.h"
#include "packlib/package.h"
#include "packlib/package/rewrite.h"

#include <archive.h>
#include <archive_entry.h>
#include <stdlib.h>
#include <string.h>

/* .PKGINFO keys the model owns (pm_pkginfo_apply / pm_pkginfo_render). */
static int pm_rw_known_key(const char *key, size_t len)
{
    const char *const known[] = { "pkgname", "pkgbase", "pkgver", "pkgdesc", "url",
                                  "builddate", "packager", "size", "arch", "license",
                                  "group", "depend", "optdepend", "makedepend",
                                  "checkdepend", "conflict", "provides", "replaces",
                                  "backup", "xdata" };
    size_t i;

    for (i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (strlen(known[i]) == len && !strncmp(key, known[i], len)) {
            return 1;
        }
    }
    return 0;
}

/* Value of the first "key = value" line (malloc()ed) or NULL. */
static char *pm_rw_value(const char *text, size_t size, const char *key)
{
    const char *p = text;
    const char *end = text + size;
    size_t klen = strlen(key);

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *eq = memchr(p, '=', (size_t)(le - p));

        if (*p != '#' && eq) {
            const char *k = p;
            size_t kl = (size_t)(eq - p);
            const char *v = eq + 1;
            size_t vl;

            while (kl && (k[kl - 1] == ' ' || k[kl - 1] == '\t')) {
                kl--;
            }
            while (v < le && (*v == ' ' || *v == '\t')) {
                v++;
            }
            vl = (size_t)(le - v);
            while (vl && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) {
                vl--;
            }
            if (kl == klen && !strncmp(k, key, klen)) {
                return strndup(v, vl);
            }
        }
        p = nl ? nl + 1 : end;
    }
    return NULL;
}

/* New .PKGINFO: rendered from the model, original size, unknown keys kept. */
static char *pm_rw_pkginfo(const package_t *edited, const char *old, size_t oldlen)
{
    package_t copy = packlib_package_clone(edited);
    char *olddesc = pm_rw_value(old, oldlen, "pkgdesc");
    char *oldsize = pm_rw_value(old, oldlen, "size");
    const char *desc = packlib_package_attr_get(&copy, "description");
    char *gen;
    mc_buf_t b;
    const char *p;
    const char *end;

    /* pacman has one description: an edited summary wins over a stale one */
    if (copy.summary && *copy.summary && (!desc || !*desc || (olddesc && !strcmp(desc, olddesc)))) {
        packlib_package_attr_set(&copy, "description", copy.summary);
    }
    gen = pm_pkginfo_render(&copy);
    packlib_package_destroy(&copy);
    free(olddesc);
    if (!gen) {
        free(oldsize);
        return NULL;
    }
    mc_buf_init(&b);
    p = gen;
    end = gen + strlen(gen);
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl + 1 : end;

        if (oldsize && !strncmp(p, "size = ", 7)) {
            mc_buf_printf(&b, "size = %s\n", oldsize);
        } else {
            mc_buf_put(&b, p, (size_t)(le - p));
        }
        p = le;
    }
    free(gen);
    free(oldsize);
    /* keys unknown to the model, in their original order */
    p = old;
    end = old + oldlen;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *eq = memchr(p, '=', (size_t)(le - p));

        if (*p != '#' && eq) {
            size_t kl = (size_t)(eq - p);
            while (kl && (p[kl - 1] == ' ' || p[kl - 1] == '\t')) {
                kl--;
            }
            if (kl && !pm_rw_known_key(p, kl)) {
                mc_buf_put(&b, p, (size_t)(le - p));
                mc_buf_puts(&b, "\n");
            }
        }
        p = nl ? nl + 1 : end;
    }
    return mc_buf_take(&b, NULL);
}

/* Replace "key=..." inside one mtree line (keys absent stay absent). */
static void pm_rw_mtree_kv(mc_buf_t *out, const char *line, size_t len, const char *size,
                           const char *md5, const char *sha256)
{
    const char *p = line;
    const char *end = line + len;
    int first = 1;

    while (p < end) {
        const char *sp = memchr(p, ' ', (size_t)(end - p));
        const char *we = sp ? sp : end;
        size_t wl = (size_t)(we - p);

        if (!first) {
            mc_buf_puts(out, " ");
        }
        if (wl > 5 && !strncmp(p, "size=", 5)) {
            mc_buf_printf(out, "size=%s", size);
        } else if (wl > 10 && !strncmp(p, "md5digest=", 10)) {
            mc_buf_printf(out, "md5digest=%s", md5);
        } else if (wl > 13 && !strncmp(p, "sha256digest=", 13)) {
            mc_buf_printf(out, "sha256digest=%s", sha256);
        } else {
            mc_buf_put(out, p, wl);
        }
        first = 0;
        p = sp ? sp + 1 : end;
    }
}

/* .MTREE (gzip mtree text) with the ./.PKGINFO entry updated. */
static int pm_rw_mtree(const char *in, size_t inlen, const char *pkginfo, size_t pilen,
                       char **out, size_t *outlen)
{
    char *plain = NULL;
    size_t plen = 0;
    char *md5 = mc_digest_hex("md5", pkginfo, pilen);
    char *sha = mc_digest_hex("sha256", pkginfo, pilen);
    char *num = NULL;
    mc_buf_t b;
    const char *p;
    const char *end;
    char *text;
    size_t tlen;
    int rc;

    if (!md5 || !sha || asprintf(&num, "%zu", pilen) < 0) {
        free(md5);
        free(sha);
        return PACKLIB_ERR_NOMEM;
    }
    rc = mc_decompress(in, inlen, &plain, &plen);
    if (rc != PACKLIB_OK) {
        free(md5);
        free(sha);
        free(num);
        return rc;
    }
    mc_buf_init(&b);
    p = plain;
    end = plain + plen;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t len = (size_t)(le - p);

        if (len > 11 && !strncmp(p, "./.PKGINFO ", 11)) {
            pm_rw_mtree_kv(&b, p, len, num, md5, sha);
        } else {
            mc_buf_put(&b, p, len);
        }
        if (nl) {
            mc_buf_puts(&b, "\n");
        }
        p = nl ? nl + 1 : end;
    }
    free(plain);
    free(md5);
    free(sha);
    free(num);
    text = mc_buf_take(&b, &tlen);
    if (!text) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = mc_gzip(text, tlen, out, outlen);
    free(text);
    return rc;
}

static int pm_rw_filter(struct archive *w, int code)
{
    switch (code) {
    case ARCHIVE_FILTER_NONE: return ARCHIVE_OK;
    case ARCHIVE_FILTER_GZIP: return archive_write_add_filter_gzip(w);
    case ARCHIVE_FILTER_BZIP2: return archive_write_add_filter_bzip2(w);
    case ARCHIVE_FILTER_XZ: return archive_write_add_filter_xz(w);
    case ARCHIVE_FILTER_ZSTD: return archive_write_add_filter_zstd(w);
    case ARCHIVE_FILTER_LZ4: return archive_write_add_filter_lz4(w);
    default: return ARCHIVE_FATAL;
    }
}

/* Whole data of the current entry (metadata members only: bounded). */
static int pm_rw_slurp(struct archive *r, char **data, size_t *size)
{
    return pm_read_member(r, data, size);
}

int packlib_package_rewrite(const package_parser_t *parser, const package_t *edited,
                            const char *src, const char *dst)
{
    struct archive *r = NULL;
    struct archive *w = NULL;
    struct archive_entry *e;
    char *pkginfo = NULL;
    size_t pilen = 0;
    char *chunk = NULL;
    mc_out_t o;
    int opened = 0;
    int have_pkginfo = 0;
    int rc = PACKLIB_OK;
    int x = ARCHIVE_EOF;

    (void)parser;
    if (!edited || !edited->name || !*edited->name || !src || !dst || !strcmp(src, dst)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    r = archive_read_new();
    w = archive_write_new();
    chunk = (char *)malloc(1u << 20);
    if (!r || !w || !chunk) {
        rc = PACKLIB_ERR_NOMEM;
        goto out;
    }
    archive_read_support_filter_all(r);
    archive_read_support_format_tar(r);
    if (archive_read_open_filename(r, src, 1 << 16) != ARCHIVE_OK) {
        rc = PACKLIB_ERR_IO;
        goto out;
    }
    while (rc == PACKLIB_OK && (x = archive_read_next_header(r, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e) ? archive_entry_pathname(e) : "";
        char *data = NULL;
        size_t size = 0;
        int meta = !strcmp(name, ".PKGINFO") || !strcmp(name, ".MTREE");

        if (!opened) {
            /* the filter is known once the first header was read */
            rc = mc_out_open(&o, dst);
            if (rc != PACKLIB_OK) {
                goto out;
            }
            opened = 1;
            if (archive_write_set_format_pax_restricted(w) != ARCHIVE_OK ||
                pm_rw_filter(w, archive_filter_code(r, 0)) != ARCHIVE_OK ||
                archive_write_open_fd(w, o.fd) != ARCHIVE_OK) {
                rc = PACKLIB_ERR_UNSUPPORTED;
                break;
            }
        }
        if (meta) {
            rc = pm_rw_slurp(r, &data, &size);
            if (rc == PACKLIB_OK && !strcmp(name, ".PKGINFO")) {
                char *text = pm_rw_pkginfo(edited, data, size);

                free(data);
                data = text;
                size = text ? strlen(text) : 0;
                rc = text ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
                if (rc == PACKLIB_OK) {
                    free(pkginfo);
                    pkginfo = strndup(text, size);
                    pilen = size;
                    rc = pkginfo ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
                    have_pkginfo = 1;
                }
            } else if (rc == PACKLIB_OK) {
                char *mt = NULL;
                size_t mtlen = 0;

                /* .PKGINFO precedes .MTREE in makepkg archives */
                if (pkginfo && pm_rw_mtree(data, size, pkginfo, pilen, &mt, &mtlen) ==
                                   PACKLIB_OK) {
                    free(data);
                    data = mt;
                    size = mtlen;
                }
            }
            if (rc == PACKLIB_OK) {
                archive_entry_set_size(e, (la_int64_t)size);
                if (archive_write_header(w, e) != ARCHIVE_OK ||
                    (size && archive_write_data(w, data, size) != (la_ssize_t)size)) {
                    rc = PACKLIB_ERR_IO;
                }
            }
            free(data);
            continue;
        }
        if (archive_write_header(w, e) != ARCHIVE_OK) {
            rc = PACKLIB_ERR_IO;
            break;
        }
        for (;;) {
            la_ssize_t n = archive_read_data(r, chunk, 1u << 20);
            if (n < 0) {
                rc = PACKLIB_ERR_PARSE;
                break;
            }
            if (n == 0) {
                break;
            }
            if (archive_write_data(w, chunk, (size_t)n) != n) {
                rc = PACKLIB_ERR_IO;
                break;
            }
        }
    }
    if (rc == PACKLIB_OK && x != ARCHIVE_EOF) {
        rc = PACKLIB_ERR_PARSE;
    }
    if (rc == PACKLIB_OK && !have_pkginfo) {
        rc = PACKLIB_ERR_PARSE;
    }
    if (opened && archive_write_close(w) != ARCHIVE_OK && rc == PACKLIB_OK) {
        rc = PACKLIB_ERR_IO;
    }
out:
    archive_read_free(r);
    archive_write_free(w);
    free(chunk);
    free(pkginfo);
    if (opened) {
        if (rc == PACKLIB_OK) {
            rc = mc_out_commit(&o);
        } else {
            mc_out_abort(&o);
        }
    }
    return rc;
}
