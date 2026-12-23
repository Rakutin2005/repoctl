/*
 * packlib_package_rewrite for .rpm: metadata editing of a stored package.
 *
 * The main header is re-assembled from the original one: every tag the
 * editor does not own (file lists, scripts, triggers, changelog, payload
 * digest, build info, ...) is copied as is; the owned tags are written from
 * the edited model. The compressed payload is streamed unchanged, so the
 * payload digest stays valid. The signature header is rebuilt (SHA1/SHA256
 * of the new header, MD5 + size of header+payload, original payload size);
 * RSA/PGP/DSA/GPG/IMA signatures are dropped.
 */
#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/dependency.h"
#include "packlib/error.h"
#include "packlib/package/rewrite.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct rr_kind {
    packlib_dep_kind_t kind;
    uint32_t tname;
    uint32_t tflags;
    uint32_t tver;
} rr_kind_t;

#define RR_NKINDS 8

static const rr_kind_t rr_kind_table[RR_NKINDS] = {
    { PACKLIB_DEP_PROVIDES, RPMTAG_PROVIDENAME, RPMTAG_PROVIDEFLAGS, RPMTAG_PROVIDEVERSION },
    { PACKLIB_DEP_REQUIRES, RPMTAG_REQUIRENAME, RPMTAG_REQUIREFLAGS, RPMTAG_REQUIREVERSION },
    { PACKLIB_DEP_CONFLICTS, RPMTAG_CONFLICTNAME, RPMTAG_CONFLICTFLAGS, RPMTAG_CONFLICTVERSION },
    { PACKLIB_DEP_OBSOLETES, RPMTAG_OBSOLETENAME, RPMTAG_OBSOLETEFLAGS, RPMTAG_OBSOLETEVERSION },
    { PACKLIB_DEP_RECOMMENDS, RPMTAG_RECOMMENDNAME, RPMTAG_RECOMMENDFLAGS,
      RPMTAG_RECOMMENDVERSION },
    { PACKLIB_DEP_SUGGESTS, RPMTAG_SUGGESTNAME, RPMTAG_SUGGESTFLAGS, RPMTAG_SUGGESTVERSION },
    { PACKLIB_DEP_SUPPLEMENTS, RPMTAG_SUPPLEMENTNAME, RPMTAG_SUPPLEMENTFLAGS,
      RPMTAG_SUPPLEMENTVERSION },
    { PACKLIB_DEP_ENHANCES, RPMTAG_ENHANCENAME, RPMTAG_ENHANCEFLAGS, RPMTAG_ENHANCEVERSION }
};

/* Tags written from the edited model (never copied from the original). */
static int rr_owned(uint32_t tag)
{
    const rr_kind_t *k = rr_kind_table;
    size_t i;

    switch (tag) {
    case RPMTAG_HEADERIMMUTABLE:
    case RPMTAG_HEADERSIGNATURES:
    case RPMTAG_NAME:
    case RPMTAG_VERSION:
    case RPMTAG_RELEASE:
    case RPMTAG_EPOCH:
    case RPMTAG_SUMMARY:
    case RPMTAG_DESCRIPTION:
    case RPMTAG_LICENSE:
    case RPMTAG_VENDOR:
    case RPMTAG_URL:
    case RPMTAG_PACKAGER:
    case RPMTAG_GROUP:
    case RPMTAG_ARCH:
        return 1;
    default:
        break;
    }
    for (i = 0; i < RR_NKINDS; i++) {
        if (tag == k[i].tname || tag == k[i].tflags || tag == k[i].tver) {
            return 1;
        }
    }
    return 0;
}

static uint32_t rr_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

/* Byte length of one header entry's data, bounded by the data store. */
static int rr_entry_len(const rpm_hdr_t *h, uint32_t type, uint32_t off, uint32_t count,
                        size_t *len)
{
    size_t unit = 0;
    size_t p;
    uint32_t i;

    if (off > h->dl) {
        return -1;
    }
    switch (type) {
    case RPM_T_CHAR:
    case RPM_T_INT8:
    case RPM_T_BIN: unit = 1; break;
    case RPM_T_INT16: unit = 2; break;
    case RPM_T_INT32: unit = 4; break;
    case RPM_T_INT64: unit = 8; break;
    case RPM_T_STRING:
    case RPM_T_STRING_ARRAY:
    case RPM_T_I18NSTRING:
        p = off;
        for (i = 0; i < count; i++) {
            const unsigned char *nul = memchr(h->data + p, 0, h->dl - p);
            if (!nul) {
                return -1;
            }
            p = (size_t)(nul - h->data) + 1;
        }
        *len = p - off;
        return 0;
    default:
        return -1;
    }
    if ((size_t)count > (h->dl - off) / unit) {
        return -1;
    }
    *len = (size_t)count * unit;
    return 0;
}

/* Copy every entry of `src` that `skip` does not reject into `out`. */
static int rr_copy_tags(const rpm_hdr_t *src, int (*skip)(uint32_t), rw_hdr_t *out)
{
    uint32_t i;

    for (i = 0; i < src->il; i++) {
        const unsigned char *e = src->index + (size_t)i * 16;
        uint32_t tag = rr_be32(e);
        uint32_t type = rr_be32(e + 4);
        uint32_t off = rr_be32(e + 8);
        uint32_t count = rr_be32(e + 12);
        size_t len = 0;

        if (skip(tag)) {
            continue;
        }
        if (rr_entry_len(src, type, off, count, &len) != 0) {
            return PACKLIB_ERR_PARSE;
        }
        rw_add(out, tag, type, count, src->data + off, len);
    }
    return out->failed ? PACKLIB_ERR_NOMEM : PACKLIB_OK;
}

/* Signature tags kept from the original: the uncompressed payload size. */
static int rr_sig_skip(uint32_t tag)
{
    return !(tag == RPMSIGTAG_PAYLOADSIZE || tag == RPMSIGTAG_LONGARCHIVESIZE);
}

/* Original triplets of one relation kind (to keep their exact flags). */
typedef struct rr_orig {
    char **names;
    char **vers;
    uint64_t *flags;
    unsigned char *used;
    size_t n;
} rr_orig_t;

static void rr_orig_load(const rpm_hdr_t *h, const rr_kind_t *k, rr_orig_t *o)
{
    size_t nn = 0;
    size_t nv = 0;
    size_t nf = 0;

    memset(o, 0, sizeof(*o));
    rpm_hdr_strings(h, k->tname, &o->names, &nn);
    rpm_hdr_strings(h, k->tver, &o->vers, &nv);
    rpm_hdr_ints(h, k->tflags, &o->flags, &nf);
    if (nn == nv && nn == nf) {
        o->used = (unsigned char *)calloc(nn ? nn : 1, 1);
        if (o->used) {
            o->n = nn;
            return;
        }
    }
    /* inconsistent triplet: do not trust it */
    rpm_strings_free(o->names, nn);
    rpm_strings_free(o->vers, nv);
    free(o->flags);
    memset(o, 0, sizeof(*o));
}

static void rr_orig_free(rr_orig_t *o)
{
    rpm_strings_free(o->names, o->n);
    rpm_strings_free(o->vers, o->n);
    free(o->flags);
    free(o->used);
    memset(o, 0, sizeof(*o));
}

#define RR_SENSE_MASK (RPMSENSE_LESS | RPMSENSE_GREATER | RPMSENSE_EQUAL)

/*
 * Original flags of an identical relation (same name, comparison, version
 * and pre-ness); every original entry is matched at most once, so repeated
 * names (Requires(pre): /bin/sh + auto-generated /bin/sh) keep their flags.
 */
static int rr_orig_flags(rr_orig_t *o, const char *name, const char *ver, uint32_t flags,
                         int pre, uint32_t *out)
{
    size_t i;

    for (i = 0; i < o->n; i++) {
        uint32_t f = (uint32_t)o->flags[i];

        if (!o->used[i] && !strcmp(o->names[i], name) && !strcmp(o->vers[i], ver ? ver : "") &&
            (f & RR_SENSE_MASK) == (flags & RR_SENSE_MASK) &&
            ((f & RPMSENSE_PRE_MASK) != 0) == (pre != 0)) {
            o->used[i] = 1;
            *out = f;
            return 1;
        }
    }
    return 0;
}

/* "[E:]V-R" of the edited package, release defaulting to "1" like the writer. */
static char *rr_full_evr(const package_t *p)
{
    mc_buf_t b;

    mc_buf_init(&b);
    if (p->version.epoch) {
        mc_buf_printf(&b, "%llu:", p->version.epoch);
    }
    mc_buf_printf(&b, "%s-%s", p->version.version ? p->version.version : "",
                  p->version.release && *p->version.release ? p->version.release : "1");
    return mc_buf_take(&b, NULL);
}

/* "config(<orig name>)" generated by rpmbuild for %config files. */
static int rr_is_config(const char *dep, const char *orig_name)
{
    size_t n = orig_name ? strlen(orig_name) : 0;

    return orig_name && !strncmp(dep, "config(", 7) && !strncmp(dep + 7, orig_name, n) &&
           !strcmp(dep + 7 + n, ")");
}

static void rr_relations(rw_hdr_t *h, const rpm_hdr_t *orig, const package_t *p,
                         const char *orig_name)
{
    const rr_kind_t *k = rr_kind_table;
    size_t i;
    size_t j;

    for (i = 0; i < RR_NKINDS && !h->failed; i++) {
        rr_orig_t o;
        rw_rel_t rel;

        rr_orig_load(orig, &k[i], &o);
        memset(&rel, 0, sizeof(rel));
        for (j = 0; j < p->ndeps; j++) {
            const package_dependency_t *d = &p->deps[j];
            const char *evr = NULL;
            uint32_t flags;
            uint32_t keep = 0;
            int pre;
            int matched;

            if (d->kind != k[i].kind || !d->name || !*d->name) {
                continue;
            }
            flags = rpm_flags_from_range(d->version_range, &evr);
            if (k[i].kind == PACKLIB_DEP_PROVIDES && (flags & RR_SENSE_MASK) == RPMSENSE_EQUAL &&
                (!strcmp(d->name, p->name) || (orig_name && !strcmp(d->name, orig_name)))) {
                /* the self-provide follows the edited name and version */
                continue;
            }
            pre = k[i].kind == PACKLIB_DEP_REQUIRES && (d->flags & PACKLIB_DEP_FLAG_PRE);
            matched = rr_orig_flags(&o, d->name, evr, flags, pre, &keep);
            if (matched) {
                flags = keep;
            }
            if ((k[i].kind == PACKLIB_DEP_PROVIDES || k[i].kind == PACKLIB_DEP_REQUIRES) &&
                (flags & RR_SENSE_MASK) == RPMSENSE_EQUAL && rr_is_config(d->name, orig_name)) {
                /* rpmbuild's config(<name>) = <evr> pair follows the new version */
                char *cname = NULL;
                char *full = rr_full_evr(p);

                if (asprintf(&cname, "config(%s)", p->name) < 0) {
                    cname = NULL;
                }
                if (!cname || !full) {
                    h->failed = 1;
                } else {
                    rw_rel_add(&rel, cname, full, flags);
                }
                free(cname);
                free(full);
                continue;
            }
            if (!matched) {
                if (k[i].kind == PACKLIB_DEP_REQUIRES && (d->flags & PACKLIB_DEP_FLAG_PRE)) {
                    flags |= RPMSENSE_SCRIPT_PRE;
                }
                if (k[i].kind == PACKLIB_DEP_REQUIRES && !strncmp(d->name, "rpmlib(", 7)) {
                    flags |= RPMSENSE_RPMLIB;
                }
            }
            rw_rel_add(&rel, d->name, evr, flags);
        }
        if (k[i].kind == PACKLIB_DEP_PROVIDES) {
            char *full = rr_full_evr(p);
            rw_rel_add(&rel, p->name, full ? full : "", RPMSENSE_EQUAL);
            free(full);
        }
        if (k[i].kind == PACKLIB_DEP_REQUIRES) {
            /* rpmlib() features describe the payload: never dropped */
            for (j = 0; j < o.n; j++) {
                if (((uint32_t)o.flags[j] & RPMSENSE_RPMLIB) && !rw_has(&rel, o.names[j])) {
                    rw_rel_add(&rel, o.names[j], o.vers[j], (uint32_t)o.flags[j]);
                }
            }
        }
        rw_rel_emit(h, &rel, k[i].tname, k[i].tflags, k[i].tver);
        rw_rel_free(&rel);
        rr_orig_free(&o);
    }
}

static const char *rr_attr(const package_t *p, const char *key)
{
    const char *v = packlib_package_attr_get(p, key);
    return v && *v ? v : NULL;
}

static int rr_main_header(const rpm_hdr_t *orig, const package_t *p, unsigned char **out,
                          size_t *outlen)
{
    rw_hdr_t h;
    char *orig_name = rpm_hdr_string(orig, RPMTAG_NAME);
    char *orig_arch = rpm_hdr_string(orig, RPMTAG_ARCH);
    const char *arch = rpm_pkg_arch(p);
    const char *v;
    int rc;

    memset(&h, 0, sizeof(h));
    rc = rr_copy_tags(orig, rr_owned, &h);
    if (rc != PACKLIB_OK) {
        rw_free(&h);
        free(orig_name);
        free(orig_arch);
        return rc;
    }
    rw_str(&h, RPMTAG_NAME, RPM_T_STRING, p->name);
    rw_str(&h, RPMTAG_VERSION, RPM_T_STRING, p->version.version);
    rw_str(&h, RPMTAG_RELEASE, RPM_T_STRING,
           p->version.release && *p->version.release ? p->version.release : "1");
    if (p->version.epoch || rpm_hdr_has(orig, RPMTAG_EPOCH)) {
        rw_i32(&h, RPMTAG_EPOCH, (uint32_t)p->version.epoch);
    }
    rw_str(&h, RPMTAG_SUMMARY, RPM_T_I18NSTRING,
           p->summary && *p->summary ? p->summary : p->name);
    v = rr_attr(p, "description");
    rw_str(&h, RPMTAG_DESCRIPTION, RPM_T_I18NSTRING,
           v ? v : (p->summary && *p->summary ? p->summary : p->name));
    rw_str(&h, RPMTAG_LICENSE, RPM_T_STRING, p->license && *p->license ? p->license : "Unknown");
    if (p->vendor && *p->vendor) {
        rw_str(&h, RPMTAG_VENDOR, RPM_T_STRING, p->vendor);
    }
    if ((v = rr_attr(p, "url")) != NULL) {
        rw_str(&h, RPMTAG_URL, RPM_T_STRING, v);
    }
    if ((v = rr_attr(p, "packager")) != NULL || (v = rr_attr(p, "maintainer")) != NULL) {
        rw_str(&h, RPMTAG_PACKAGER, RPM_T_STRING, v);
    }
    if ((v = rr_attr(p, "group")) == NULL) {
        v = rr_attr(p, "section");
    }
    rw_str(&h, RPMTAG_GROUP, RPM_T_I18NSTRING, v ? v : "Unspecified");
    /* arch only changes when the edited model names a different one */
    rw_str(&h, RPMTAG_ARCH, RPM_T_STRING, arch && *arch ? arch : (orig_arch ? orig_arch : ""));
    rr_relations(&h, orig, p, orig_name);
    free(orig_name);
    free(orig_arch);
    rc = rw_build(&h, RPMTAG_HEADERIMMUTABLE, out, outlen);
    rw_free(&h);
    return rc;
}

static void rr_put64(unsigned char *b, uint64_t v)
{
    int i;

    for (i = 7; i >= 0; i--) {
        b[i] = (unsigned char)v;
        v >>= 8;
    }
}

/* MD5 over the new header followed by the payload range of the source. */
static int rr_md5(const unsigned char *hdr, size_t hdrlen, int fd, unsigned long long off,
                  unsigned long long len, unsigned char *md5)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t chunk_size = 1u << 20;
    char *chunk = (char *)malloc(chunk_size);
    unsigned int mdlen = 0;
    int rc = PACKLIB_OK;

    if (!ctx || !chunk || EVP_DigestInit_ex(ctx, EVP_md5(), NULL) != 1 ||
        EVP_DigestUpdate(ctx, hdr, hdrlen) != 1) {
        rc = PACKLIB_ERR_NOMEM;
    }
    while (rc == PACKLIB_OK && len) {
        size_t want = len < chunk_size ? (size_t)len : chunk_size;
        ssize_t n = pread(fd, chunk, want, (off_t)off);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            rc = PACKLIB_ERR_IO;
            break;
        }
        if (EVP_DigestUpdate(ctx, chunk, (size_t)n) != 1) {
            rc = PACKLIB_ERR_NOMEM;
        }
        off += (unsigned long long)n;
        len -= (unsigned long long)n;
    }
    if (rc == PACKLIB_OK && (EVP_DigestFinal_ex(ctx, md5, &mdlen) != 1 || mdlen != 16)) {
        rc = PACKLIB_ERR_NOMEM;
    }
    EVP_MD_CTX_free(ctx);
    free(chunk);
    return rc;
}

static int rr_sig_header(const rpm_hdr_t *orig_sig, const unsigned char *hdr, size_t hdrlen,
                         int fd, unsigned long long payoff, unsigned long long paylen,
                         unsigned char **out, size_t *outlen)
{
    rw_hdr_t s;
    char *sha1 = mc_digest_hex("sha1", hdr, hdrlen);
    char *sha256 = mc_digest_hex("sha256", hdr, hdrlen);
    unsigned char *md5 = (unsigned char *)malloc(16 + 8);
    unsigned long long total = (unsigned long long)hdrlen + paylen;
    int rc;

    memset(&s, 0, sizeof(s));
    if (!sha1 || !sha256 || !md5) {
        rc = PACKLIB_ERR_NOMEM;
        goto out;
    }
    rc = rr_md5(hdr, hdrlen, fd, payoff, paylen, md5);
    if (rc != PACKLIB_OK) {
        goto out;
    }
    rc = rr_copy_tags(orig_sig, rr_sig_skip, &s);
    if (rc != PACKLIB_OK) {
        goto out;
    }
    rw_str(&s, RPMSIGTAG_SHA1, RPM_T_STRING, sha1);
    rw_str(&s, RPMSIGTAG_SHA256, RPM_T_STRING, sha256);
    if (total > 0xffffffffull) {
        rr_put64(md5 + 16, total);
        rw_add(&s, RPMSIGTAG_LONGSIZE, RPM_T_INT64, 1, md5 + 16, 8);
    } else {
        rw_i32(&s, RPMSIGTAG_SIZE, (uint32_t)total);
    }
    rw_add(&s, RPMSIGTAG_MD5, RPM_T_BIN, 16, md5, 16);
    rc = rw_build(&s, RPMTAG_HEADERSIGNATURES, out, outlen);
out:
    rw_free(&s);
    free(sha1);
    free(sha256);
    free(md5);
    return rc;
}

int packlib_package_rewrite(const package_parser_t *parser, const package_t *edited,
                            const char *src, const char *dst)
{
    unsigned char *head = NULL;
    size_t headlen = 0;
    rpm_layout_t layout;
    unsigned char *hdr = NULL;
    size_t hdrlen = 0;
    unsigned char *sig = NULL;
    size_t siglen = 0;
    unsigned char *lead = NULL;
    struct stat st;
    unsigned long long payoff;
    unsigned long long paylen;
    mc_out_t o;
    int fd = -1;
    int rc;

    (void)parser;
    if (!edited || !edited->name || !*edited->name || !edited->version.version ||
        !*edited->version.version || !src || !dst || !strcmp(src, dst)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    rc = rpm_read_headers(src, &head, &headlen);
    if (rc == PACKLIB_OK) {
        rc = rpm_layout_parse(head, headlen, &layout);
    }
    if (rc == PACKLIB_OK && layout.source) {
        rc = PACKLIB_ERR_UNSUPPORTED;
    }
    if (rc == PACKLIB_OK) {
        fd = open(src, O_RDONLY | O_CLOEXEC);
        if (fd < 0 || fstat(fd, &st) != 0 ||
            (unsigned long long)st.st_size < (unsigned long long)layout.hdr_end) {
            rc = PACKLIB_ERR_IO;
        }
    }
    if (rc != PACKLIB_OK) {
        goto out;
    }
    payoff = layout.hdr_end;
    paylen = (unsigned long long)st.st_size - payoff;
    rc = rr_main_header(&layout.hdr, edited, &hdr, &hdrlen);
    if (rc == PACKLIB_OK) {
        rc = rr_sig_header(&layout.sig, hdr, hdrlen, fd, payoff, paylen, &sig, &siglen);
    }
    if (rc != PACKLIB_OK) {
        goto out;
    }

    /* lead: original bytes with the new name-version-release */
    lead = (unsigned char *)malloc(RPM_LEAD_SIZE + 8);
    if (!lead) {
        rc = PACKLIB_ERR_NOMEM;
        goto out;
    }
    memcpy(lead, head, RPM_LEAD_SIZE);
    {
        mc_buf_t nb;
        char *nvr;

        mc_buf_init(&nb);
        mc_buf_printf(&nb, "%s-%s-%s", edited->name, edited->version.version,
                      edited->version.release && *edited->version.release
                          ? edited->version.release
                          : "1");
        nvr = mc_buf_take(&nb, NULL);
        memset(lead + 10, 0, 66);
        if (nvr) {
            size_t n = strlen(nvr);
            memcpy(lead + 10, nvr, n > 65 ? 65 : n);
        }
        free(nvr);
    }
    memset(lead + RPM_LEAD_SIZE, 0, 8);

    rc = mc_out_open(&o, dst);
    if (rc != PACKLIB_OK) {
        goto out;
    }
    rc = mc_out_write(&o, lead, RPM_LEAD_SIZE);
    if (rc == PACKLIB_OK) {
        rc = mc_out_write(&o, sig, siglen);
    }
    if (rc == PACKLIB_OK) {
        rc = mc_out_write(&o, lead + RPM_LEAD_SIZE, (8 - (siglen % 8)) % 8);
    }
    if (rc == PACKLIB_OK) {
        rc = mc_out_write(&o, hdr, hdrlen);
    }
    if (rc == PACKLIB_OK) {
        rc = mc_out_copy_range(&o, fd, payoff, paylen);
    }
    if (rc == PACKLIB_OK) {
        rc = mc_out_commit(&o);
    } else {
        mc_out_abort(&o);
    }
out:
    if (fd >= 0) {
        close(fd);
    }
    free(head);
    free(hdr);
    free(sig);
    free(lead);
    return rc;
}
