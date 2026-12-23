#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/file.h"
#include "packlib/content/io.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * Build an RPM v4 package from a packlib model whose content tree carries
 * file data: lead, signature header (immutable region, SHA1/SHA256 header
 * digests, MD5 and size of header+payload, payload size), main header
 * (immutable region) and a gzip-compressed cpio "newc" payload with "./"
 * prefixed names.
 */

/* ------------------------------------------------------------------ */
/* header builder                                                      */
/* ------------------------------------------------------------------ */


static void rw_put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

void rw_free(rw_hdr_t *h)
{
    size_t i;

    for (i = 0; i < h->n; i++) {
        free(h->tags[i].data);
    }
    free(h->tags);
    memset(h, 0, sizeof(*h));
}

void rw_add(rw_hdr_t *h, uint32_t tag, uint32_t type, uint32_t count,
                   const void *data, size_t len)
{
    rw_tag_t *t;

    if (h->failed) {
        return;
    }
    if (h->n == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 32;
        rw_tag_t *grown = (rw_tag_t *)realloc(h->tags, cap * sizeof(*grown));
        if (!grown) {
            h->failed = 1;
            return;
        }
        h->tags = grown;
        h->cap = cap;
    }
    t = &h->tags[h->n];
    t->data = (unsigned char *)malloc(len ? len : 1);
    if (!t->data) {
        h->failed = 1;
        return;
    }
    if (len) {
        memcpy(t->data, data, len);
    }
    t->tag = tag;
    t->type = type;
    t->count = count;
    t->len = len;
    h->n++;
}

void rw_str(rw_hdr_t *h, uint32_t tag, uint32_t type, const char *s)
{
    s = s ? s : "";
    rw_add(h, tag, type, 1, s, strlen(s) + 1);
}

void rw_strs(rw_hdr_t *h, uint32_t tag, char **list, size_t n)
{
    mc_buf_t b;
    size_t i;
    char *data;
    size_t len;

    if (!n) {
        return;
    }
    mc_buf_init(&b);
    for (i = 0; i < n; i++) {
        mc_buf_put(&b, list[i] ? list[i] : "", strlen(list[i] ? list[i] : "") + 1);
    }
    data = mc_buf_take(&b, &len);
    if (!data) {
        h->failed = 1;
        return;
    }
    rw_add(h, tag, RPM_T_STRING_ARRAY, (uint32_t)n, data, len);
    free(data);
}

void rw_i32s(rw_hdr_t *h, uint32_t tag, const uint32_t *v, size_t n)
{
    unsigned char *buf;
    size_t i;

    if (!n) {
        return;
    }
    buf = (unsigned char *)malloc(n * 4);
    if (!buf) {
        h->failed = 1;
        return;
    }
    for (i = 0; i < n; i++) {
        rw_put32(buf + i * 4, v[i]);
    }
    rw_add(h, tag, RPM_T_INT32, (uint32_t)n, buf, n * 4);
    free(buf);
}

void rw_i32(rw_hdr_t *h, uint32_t tag, uint32_t v)
{
    rw_i32s(h, tag, &v, 1);
}

static void rw_i16s(rw_hdr_t *h, uint32_t tag, const uint32_t *v, size_t n)
{
    unsigned char *buf;
    size_t i;

    if (!n) {
        return;
    }
    buf = (unsigned char *)malloc(n * 2);
    if (!buf) {
        h->failed = 1;
        return;
    }
    for (i = 0; i < n; i++) {
        buf[i * 2] = (unsigned char)(v[i] >> 8);
        buf[i * 2 + 1] = (unsigned char)v[i];
    }
    rw_add(h, tag, RPM_T_INT16, (uint32_t)n, buf, n * 2);
    free(buf);
}

static int rw_tag_cmp(const void *a, const void *b)
{
    uint32_t x = ((const rw_tag_t *)a)->tag;
    uint32_t y = ((const rw_tag_t *)b)->tag;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static size_t rw_align(uint32_t type)
{
    switch (type) {
    case RPM_T_INT16: return 2;
    case RPM_T_INT32: return 4;
    case RPM_T_INT64: return 8;
    default: return 1;
    }
}

/* Serialize with an immutable region `region` (62 or 63) as first entry. */
int rw_build(rw_hdr_t *h, uint32_t region, unsigned char **out, size_t *outlen)
{
    size_t il;
    size_t dl = 0;
    size_t i;
    size_t *offs;
    unsigned char *buf;
    unsigned char *index;
    unsigned char *data;

    if (h->failed) {
        return PACKLIB_ERR_NOMEM;
    }
    qsort(h->tags, h->n, sizeof(*h->tags), rw_tag_cmp);
    il = h->n + 1;
    offs = (size_t *)calloc(h->n ? h->n : 1, sizeof(*offs));
    if (!offs) {
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < h->n; i++) {
        size_t a = rw_align(h->tags[i].type);
        dl = (dl + a - 1) / a * a;
        offs[i] = dl;
        dl += h->tags[i].len;
    }
    /* region trailer last */
    if (dl + 16 > RPM_HDR_MAX_DL || il > RPM_HDR_MAX_IL) {
        free(offs);
        return PACKLIB_ERR_UNSUPPORTED;
    }
    buf = (unsigned char *)calloc(1, RPM_HDR_INTRO + il * 16 + dl + 16);
    if (!buf) {
        free(offs);
        return PACKLIB_ERR_NOMEM;
    }
    buf[0] = 0x8e;
    buf[1] = 0xad;
    buf[2] = 0xe8;
    buf[3] = 0x01;
    rw_put32(buf + 8, (uint32_t)il);
    rw_put32(buf + 12, (uint32_t)(dl + 16));
    index = buf + RPM_HDR_INTRO;
    data = index + il * 16;
    rw_put32(index, region);
    rw_put32(index + 4, RPM_T_BIN);
    rw_put32(index + 8, (uint32_t)dl);
    rw_put32(index + 12, 16);
    for (i = 0; i < h->n; i++) {
        unsigned char *e = index + (i + 1) * 16;
        rw_put32(e, h->tags[i].tag);
        rw_put32(e + 4, h->tags[i].type);
        rw_put32(e + 8, (uint32_t)offs[i]);
        rw_put32(e + 12, h->tags[i].count);
        memcpy(data + offs[i], h->tags[i].data, h->tags[i].len);
    }
    rw_put32(data + dl, region);
    rw_put32(data + dl + 4, RPM_T_BIN);
    rw_put32(data + dl + 8, (uint32_t)(-(int64_t)(il * 16)));
    rw_put32(data + dl + 12, 16);
    free(offs);
    *out = buf;
    *outlen = RPM_HDR_INTRO + il * 16 + dl + 16;
    return PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* file collection                                                     */
/* ------------------------------------------------------------------ */

typedef struct rw_file {
    char *path;
    packlib_content_type_t type;
    uint32_t mode;
    uint32_t mtime;
    char *data;
    size_t size;
    char *target;
    char *digest;
} rw_file_t;

typedef struct rw_files {
    const package_t *pkg;
    rw_file_t *v;
    size_t n;
    size_t cap;
    int rc;
} rw_files_t;

static uint32_t rw_type_bits(packlib_content_type_t t)
{
    switch (t) {
    case PACKLIB_CONTENT_TYPE_DIR: return S_IFDIR;
    case PACKLIB_CONTENT_TYPE_SYMLINK: return S_IFLNK;
    case PACKLIB_CONTENT_TYPE_FIFO: return S_IFIFO;
    case PACKLIB_CONTENT_TYPE_DEVICE: return S_IFCHR;
    default: return S_IFREG;
    }
}

static int rw_collect(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    rw_files_t *c = (rw_files_t *)ctx;
    rw_file_t *f;
    uint32_t mode = st->mode;

    (void)size;
    if (st->type == PACKLIB_CONTENT_TYPE_DIR && (mode & S_IFMT) != S_IFDIR) {
        /* implicit parent directory (no S_IFDIR in mode): not owned */
        return 0;
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64;
        rw_file_t *grown = (rw_file_t *)realloc(c->v, cap * sizeof(*grown));
        if (!grown) {
            c->rc = PACKLIB_ERR_NOMEM;
            return 1;
        }
        c->v = grown;
        c->cap = cap;
    }
    f = &c->v[c->n];
    memset(f, 0, sizeof(*f));
    if ((mode & S_IFMT) == 0) {
        mode |= rw_type_bits(st->type);
        if ((mode & 07777) == 0) {
            mode |= st->type == PACKLIB_CONTENT_TYPE_DIR ? 0755 : 0644;
        }
    }
    f->path = strdup(path);
    f->type = st->type;
    f->mode = mode & 0xffff;
    f->mtime = (uint32_t)st->mtime;
    if (!f->path) {
        c->rc = PACKLIB_ERR_NOMEM;
        return 1;
    }
    if (st->type == PACKLIB_CONTENT_TYPE_SYMLINK) {
        f->target = strdup(st->symlink_target ? st->symlink_target : "");
        if (!f->target) {
            free(f->path);
            c->rc = PACKLIB_ERR_NOMEM;
            return 1;
        }
    } else if (st->type == PACKLIB_CONTENT_TYPE_FILE) {
        package_content_file_t file;

        memset(&file, 0, sizeof(file));
        if (packlib_package_content_lookup(c->pkg, path, &file) != PACKLIB_OK ||
            packlib_content_readf(&file, &f->size, &f->data) != PACKLIB_OK) {
            free(f->path);
            c->rc = PACKLIB_ERR_IO;
            return 1;
        }
        if (f->size > 0xffffffffu) {
            free(f->path);
            free(f->data);
            c->rc = PACKLIB_ERR_UNSUPPORTED;
            return 1;
        }
        f->digest = mc_digest_hex("sha256", f->data, f->size);
        if (!f->digest) {
            free(f->path);
            free(f->data);
            c->rc = PACKLIB_ERR_NOMEM;
            return 1;
        }
    }
    c->n++;
    return 0;
}

static int rw_file_cmp(const void *a, const void *b)
{
    return strcmp(((const rw_file_t *)a)->path, ((const rw_file_t *)b)->path);
}

static void rw_files_free(rw_files_t *c)
{
    size_t i;

    for (i = 0; i < c->n; i++) {
        free(c->v[i].path);
        free(c->v[i].data);
        free(c->v[i].target);
        free(c->v[i].digest);
    }
    free(c->v);
}

/* ------------------------------------------------------------------ */
/* cpio newc payload                                                   */
/* ------------------------------------------------------------------ */

static void rw_cpio_entry(mc_buf_t *b, uint32_t ino, uint32_t mode, uint32_t nlink,
                          uint32_t mtime, const char *name, const char *data, size_t size)
{
    size_t namesize = strlen(name) + 1;
    const char zeros[4] = { 0, 0, 0, 0 };

    mc_buf_printf(b, "070701%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X",
                  ino, mode, 0u, 0u, nlink, mtime, (unsigned)size, 0u, 0u, 0u, 0u,
                  (unsigned)namesize, 0u);
    mc_buf_put(b, name, namesize);
    mc_buf_put(b, zeros, (4 - ((110 + namesize) % 4)) % 4);
    if (size) {
        mc_buf_put(b, data, size);
        mc_buf_put(b, zeros, (4 - (size % 4)) % 4);
    }
}

/* ------------------------------------------------------------------ */
/* relations                                                           */
/* ------------------------------------------------------------------ */


void rw_rel_add(rw_rel_t *r, const char *name, const char *ver, uint32_t flags)
{
    if (r->failed) {
        return;
    }
    if (r->n == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 8;
        char **nn = (char **)realloc(r->names, cap * sizeof(char *));
        char **nv = nn ? (char **)realloc(r->vers, cap * sizeof(char *)) : NULL;
        uint32_t *nf;

        if (nn) {
            r->names = nn;
        }
        if (nv) {
            r->vers = nv;
        }
        nf = nv ? (uint32_t *)realloc(r->flags, cap * sizeof(uint32_t)) : NULL;
        if (!nn || !nv || !nf) {
            r->failed = 1;
            return;
        }
        r->flags = nf;
        r->cap = cap;
    }
    r->names[r->n] = strdup(name);
    r->vers[r->n] = strdup(ver ? ver : "");
    r->flags[r->n] = flags;
    if (!r->names[r->n] || !r->vers[r->n]) {
        free(r->names[r->n]);
        free(r->vers[r->n]);
        r->failed = 1;
        return;
    }
    r->n++;
}

void rw_rel_free(rw_rel_t *r)
{
    rpm_strings_free(r->names, r->n);
    rpm_strings_free(r->vers, r->n);
    free(r->flags);
    memset(r, 0, sizeof(*r));
}

void rw_rel_from(rw_rel_t *r, const package_t *p, packlib_dep_kind_t kind)
{
    size_t i;

    for (i = 0; i < p->ndeps; i++) {
        const package_dependency_t *d = &p->deps[i];
        const char *evr = NULL;
        uint32_t flags;

        if (d->kind != kind || !d->name || !*d->name) {
            continue;
        }
        flags = rpm_flags_from_range(d->version_range, &evr);
        if (kind == PACKLIB_DEP_REQUIRES && (d->flags & PACKLIB_DEP_FLAG_PRE)) {
            flags |= RPMSENSE_SCRIPT_PRE;
        }
        if (kind == PACKLIB_DEP_REQUIRES && !strncmp(d->name, "rpmlib(", 7)) {
            flags |= RPMSENSE_RPMLIB;
        }
        rw_rel_add(r, d->name, evr, flags);
    }
}

void rw_rel_emit(rw_hdr_t *h, rw_rel_t *r, uint32_t tname, uint32_t tflags,
                        uint32_t tver)
{
    if (r->failed) {
        h->failed = 1;
        return;
    }
    if (!r->n) {
        return;
    }
    rw_strs(h, tname, r->names, r->n);
    rw_i32s(h, tflags, r->flags, r->n);
    rw_strs(h, tver, r->vers, r->n);
}

int rw_has(const rw_rel_t *r, const char *name)
{
    size_t i;

    for (i = 0; i < r->n; i++) {
        if (!strcmp(r->names[i], name)) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* main entry                                                          */
/* ------------------------------------------------------------------ */

static const char *rw_attr(const package_t *p, const char *key, const char *def)
{
    const char *v = packlib_package_attr_get(p, key);
    return v && *v ? v : def;
}

static int rw_main_header(const package_t *p, rw_files_t *files, const char *payload_sha,
                          uint64_t installed, unsigned char **out, size_t *outlen)
{
    rw_hdr_t h;
    char *evr;
    char *srpm;
    const char *arch = rpm_pkg_arch(p);
    const char *i18n = "C";
    rw_rel_t rel;
    mc_buf_t b;
    size_t i;
    int rc;

    memset(&h, 0, sizeof(h));
    rw_strs(&h, RPMTAG_HEADERI18NTABLE, (char **)&i18n, 1);
    rw_str(&h, RPMTAG_NAME, RPM_T_STRING, p->name);
    rw_str(&h, RPMTAG_VERSION, RPM_T_STRING, p->version.version);
    rw_str(&h, RPMTAG_RELEASE, RPM_T_STRING,
           p->version.release && *p->version.release ? p->version.release : "1");
    if (p->version.epoch) {
        rw_i32(&h, RPMTAG_EPOCH, (uint32_t)p->version.epoch);
    }
    rw_str(&h, RPMTAG_SUMMARY, RPM_T_I18NSTRING,
           p->summary && *p->summary ? p->summary : p->name);
    rw_str(&h, RPMTAG_DESCRIPTION, RPM_T_I18NSTRING,
           rw_attr(p, "description", p->summary && *p->summary ? p->summary : p->name));
    rw_i32(&h, RPMTAG_BUILDTIME, (uint32_t)strtoull(rw_attr(p, "build.time", "0"), NULL, 10));
    rw_str(&h, RPMTAG_BUILDHOST, RPM_T_STRING, rw_attr(p, "rpm.buildhost", "localhost"));
    rw_i32(&h, RPMTAG_SIZE, (uint32_t)installed);
    if (p->vendor && *p->vendor) {
        rw_str(&h, RPMTAG_VENDOR, RPM_T_STRING, p->vendor);
    }
    rw_str(&h, RPMTAG_LICENSE, RPM_T_STRING, p->license && *p->license ? p->license : "Unknown");
    if (packlib_package_attr_get(p, "packager")) {
        rw_str(&h, RPMTAG_PACKAGER, RPM_T_STRING, rw_attr(p, "packager", ""));
    }
    rw_str(&h, RPMTAG_GROUP, RPM_T_I18NSTRING, rw_attr(p, "group", "Unspecified"));
    if (packlib_package_attr_get(p, "url")) {
        rw_str(&h, RPMTAG_URL, RPM_T_STRING, rw_attr(p, "url", ""));
    }
    rw_str(&h, RPMTAG_OS, RPM_T_STRING, "linux");
    rw_str(&h, RPMTAG_ARCH, RPM_T_STRING, arch);

    mc_buf_init(&b);
    mc_buf_printf(&b, "%s-%s-%s.src.rpm", p->name, p->version.version,
                  p->version.release && *p->version.release ? p->version.release : "1");
    srpm = mc_buf_take(&b, NULL);
    rw_str(&h, RPMTAG_SOURCERPM, RPM_T_STRING, rw_attr(p, "rpm.sourcerpm", srpm ? srpm : ""));
    free(srpm);

    if (files->n) {
        size_t n = files->n;
        uint32_t *sizes = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *modes = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *zeros = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *mtimes = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *flags = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *verify = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *devs = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *inodes = (uint32_t *)calloc(n, sizeof(uint32_t));
        uint32_t *dirindex = (uint32_t *)calloc(n, sizeof(uint32_t));
        char **digests = (char **)calloc(n, sizeof(char *));
        char **links = (char **)calloc(n, sizeof(char *));
        char **users = (char **)calloc(n, sizeof(char *));
        char **langs = (char **)calloc(n, sizeof(char *));
        char **bases = (char **)calloc(n, sizeof(char *));
        char **dirs = (char **)calloc(n, sizeof(char *));
        size_t ndirs = 0;

        if (!sizes || !modes || !zeros || !mtimes || !flags || !verify || !devs || !inodes ||
            !dirindex || !digests || !links || !users || !langs || !bases || !dirs) {
            h.failed = 1;
        }
        for (i = 0; i < n && !h.failed; i++) {
            const rw_file_t *f = &files->v[i];
            const char *slash = strrchr(f->path, '/');
            size_t dlen = (size_t)(slash - f->path) + 1;
            size_t k;

            sizes[i] = f->type == PACKLIB_CONTENT_TYPE_FILE ? (uint32_t)f->size
                       : (f->type == PACKLIB_CONTENT_TYPE_SYMLINK ? (uint32_t)strlen(f->target)
                                                                  : (f->type == PACKLIB_CONTENT_TYPE_DIR ? 4096u : 0u));
            modes[i] = f->mode;
            mtimes[i] = f->mtime;
            verify[i] = 0xffffffffu;
            devs[i] = 1;
            inodes[i] = (uint32_t)(i + 1);
            digests[i] = f->digest ? f->digest : (char *)"";
            links[i] = f->target ? f->target : (char *)"";
            users[i] = (char *)"root";
            langs[i] = (char *)"";
            bases[i] = (char *)slash + 1;
            for (k = 0; k < ndirs; k++) {
                if (strlen(dirs[k]) == dlen && !strncmp(dirs[k], f->path, dlen)) {
                    break;
                }
            }
            if (k == ndirs) {
                dirs[ndirs] = strndup(f->path, dlen);
                if (!dirs[ndirs]) {
                    h.failed = 1;
                    break;
                }
                ndirs++;
            }
            dirindex[i] = (uint32_t)k;
        }
        if (!h.failed) {
            rw_i32s(&h, RPMTAG_FILESIZES, sizes, n);
            rw_i16s(&h, RPMTAG_FILEMODES, modes, n);
            rw_i16s(&h, RPMTAG_FILERDEVS, zeros, n);
            rw_i32s(&h, RPMTAG_FILEMTIMES, mtimes, n);
            rw_strs(&h, RPMTAG_FILEDIGESTS, digests, n);
            rw_strs(&h, RPMTAG_FILELINKTOS, links, n);
            rw_i32s(&h, RPMTAG_FILEFLAGS, flags, n);
            rw_strs(&h, RPMTAG_FILEUSERNAME, users, n);
            rw_strs(&h, RPMTAG_FILEGROUPNAME, users, n);
            rw_i32s(&h, RPMTAG_FILEVERIFYFLAGS, verify, n);
            rw_i32s(&h, RPMTAG_FILEDEVICES, devs, n);
            rw_i32s(&h, RPMTAG_FILEINODES, inodes, n);
            rw_strs(&h, RPMTAG_FILELANGS, langs, n);
            rw_i32s(&h, RPMTAG_DIRINDEXES, dirindex, n);
            rw_strs(&h, RPMTAG_BASENAMES, bases, n);
            rw_strs(&h, RPMTAG_DIRNAMES, dirs, ndirs);
            rw_i32(&h, RPMTAG_FILEDIGESTALGO, 8);
        }
        rpm_strings_free(dirs, ndirs);
        free(sizes);
        free(modes);
        free(zeros);
        free(mtimes);
        free(flags);
        free(verify);
        free(devs);
        free(inodes);
        free(dirindex);
        free(digests);
        free(links);
        free(users);
        free(langs);
        free(bases);
    }

    /* provides (+ self provide), requires (+ rpmlib features), others */
    evr = mc_evr(&p->version);
    memset(&rel, 0, sizeof(rel));
    rw_rel_from(&rel, p, PACKLIB_DEP_PROVIDES);
    if (!rw_has(&rel, p->name)) {
        mc_buf_init(&b);
        mc_buf_printf(&b, "%s%s%s", evr ? evr : "",
                      p->version.release && *p->version.release ? "" : "-",
                      p->version.release && *p->version.release ? "" : "1");
        {
            char *full = mc_buf_take(&b, NULL);
            rw_rel_add(&rel, p->name, full ? full : "", RPMSENSE_EQUAL);
            free(full);
        }
    }
    rw_rel_emit(&h, &rel, RPMTAG_PROVIDENAME, RPMTAG_PROVIDEFLAGS, RPMTAG_PROVIDEVERSION);
    rw_rel_free(&rel);
    free(evr);

    rw_rel_from(&rel, p, PACKLIB_DEP_REQUIRES);
    rw_rel_add(&rel, "rpmlib(CompressedFileNames)", "3.0.4-1",
               RPMSENSE_RPMLIB | RPMSENSE_LESS | RPMSENSE_EQUAL);
    rw_rel_add(&rel, "rpmlib(FileDigests)", "4.6.0-1",
               RPMSENSE_RPMLIB | RPMSENSE_LESS | RPMSENSE_EQUAL);
    rw_rel_add(&rel, "rpmlib(PayloadFilesHavePrefix)", "4.0-1",
               RPMSENSE_RPMLIB | RPMSENSE_LESS | RPMSENSE_EQUAL);
    rw_rel_emit(&h, &rel, RPMTAG_REQUIRENAME, RPMTAG_REQUIREFLAGS, RPMTAG_REQUIREVERSION);
    rw_rel_free(&rel);

    rw_rel_from(&rel, p, PACKLIB_DEP_CONFLICTS);
    rw_rel_emit(&h, &rel, RPMTAG_CONFLICTNAME, RPMTAG_CONFLICTFLAGS, RPMTAG_CONFLICTVERSION);
    rw_rel_free(&rel);
    rw_rel_from(&rel, p, PACKLIB_DEP_OBSOLETES);
    rw_rel_emit(&h, &rel, RPMTAG_OBSOLETENAME, RPMTAG_OBSOLETEFLAGS, RPMTAG_OBSOLETEVERSION);
    rw_rel_free(&rel);
    rw_rel_from(&rel, p, PACKLIB_DEP_RECOMMENDS);
    rw_rel_emit(&h, &rel, RPMTAG_RECOMMENDNAME, RPMTAG_RECOMMENDFLAGS, RPMTAG_RECOMMENDVERSION);
    rw_rel_free(&rel);
    rw_rel_from(&rel, p, PACKLIB_DEP_SUGGESTS);
    rw_rel_emit(&h, &rel, RPMTAG_SUGGESTNAME, RPMTAG_SUGGESTFLAGS, RPMTAG_SUGGESTVERSION);
    rw_rel_free(&rel);
    rw_rel_from(&rel, p, PACKLIB_DEP_SUPPLEMENTS);
    rw_rel_emit(&h, &rel, RPMTAG_SUPPLEMENTNAME, RPMTAG_SUPPLEMENTFLAGS,
                RPMTAG_SUPPLEMENTVERSION);
    rw_rel_free(&rel);
    rw_rel_from(&rel, p, PACKLIB_DEP_ENHANCES);
    rw_rel_emit(&h, &rel, RPMTAG_ENHANCENAME, RPMTAG_ENHANCEFLAGS, RPMTAG_ENHANCEVERSION);
    rw_rel_free(&rel);

    rw_str(&h, RPMTAG_PAYLOADFORMAT, RPM_T_STRING, "cpio");
    rw_str(&h, RPMTAG_PAYLOADCOMPRESSOR, RPM_T_STRING, "gzip");
    rw_str(&h, RPMTAG_PAYLOADFLAGS, RPM_T_STRING, "9");
    {
        char *pd = (char *)payload_sha;
        rw_strs(&h, RPMTAG_PAYLOADDIGEST, &pd, 1);
    }
    rw_i32(&h, RPMTAG_PAYLOADDIGESTALGO, 8);

    rc = rw_build(&h, RPMTAG_HEADERIMMUTABLE, out, outlen);
    rw_free(&h);
    return rc;
}

int rw_hex_to_bin(const char *hex, unsigned char *out, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        unsigned v = 0;
        int k;
        for (k = 0; k < 2; k++) {
            char c = hex[i * 2 + (size_t)k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else return -1;
        }
        out[i] = (unsigned char)v;
    }
    return 0;
}

int rpm_build_package(const package_t *pkg, char **data, size_t *size)
{
    rw_files_t files;
    mc_buf_t cpio;
    char *raw = NULL;
    size_t rawlen = 0;
    char *payload = NULL;
    size_t paylen = 0;
    char *paysha = NULL;
    unsigned char *hdr = NULL;
    size_t hdrlen = 0;
    unsigned char *sig = NULL;
    size_t siglen = 0;
    uint64_t installed = 0;
    mc_buf_t out;
    size_t i;
    int rc;

    *data = NULL;
    *size = 0;
    if (!pkg || !pkg->name || !*pkg->name || !pkg->version.version ||
        !*pkg->version.version) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(&files, 0, sizeof(files));
    files.pkg = pkg;
    packlib_package_content_walk(pkg, rw_collect, &files);
    if (files.rc != PACKLIB_OK) {
        rw_files_free(&files);
        return files.rc;
    }
    if (files.n) {
        qsort(files.v, files.n, sizeof(*files.v), rw_file_cmp);
    }

    mc_buf_init(&cpio);
    for (i = 0; i < files.n; i++) {
        const rw_file_t *f = &files.v[i];
        mc_buf_t nb;
        char *name;

        mc_buf_init(&nb);
        mc_buf_printf(&nb, ".%s", f->path);
        name = mc_buf_take(&nb, NULL);
        if (!name) {
            cpio.failed = 1;
            break;
        }
        if (f->type == PACKLIB_CONTENT_TYPE_FILE) {
            installed += f->size;
            rw_cpio_entry(&cpio, (uint32_t)(i + 1), f->mode, 1, f->mtime, name, f->data,
                          f->size);
        } else if (f->type == PACKLIB_CONTENT_TYPE_SYMLINK) {
            installed += strlen(f->target);
            rw_cpio_entry(&cpio, (uint32_t)(i + 1), f->mode, 1, f->mtime, name, f->target,
                          strlen(f->target));
        } else {
            rw_cpio_entry(&cpio, (uint32_t)(i + 1), f->mode,
                          f->type == PACKLIB_CONTENT_TYPE_DIR ? 2u : 1u, f->mtime, name,
                          NULL, 0);
        }
        free(name);
    }
    rw_cpio_entry(&cpio, 0, 0, 1, 0, "TRAILER!!!", NULL, 0);
    raw = mc_buf_take(&cpio, &rawlen);
    if (!raw || rawlen > 0xffffffffu) {
        rw_files_free(&files);
        free(raw);
        return raw ? PACKLIB_ERR_UNSUPPORTED : PACKLIB_ERR_NOMEM;
    }
    rc = mc_gzip(raw, rawlen, &payload, &paylen);
    free(raw);
    if (rc == PACKLIB_OK) {
        paysha = mc_digest_hex("sha256", payload, paylen);
        rc = paysha ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
    }
    if (rc == PACKLIB_OK) {
        rc = rw_main_header(pkg, &files, paysha, installed, &hdr, &hdrlen);
    }
    rw_files_free(&files);

    if (rc == PACKLIB_OK) {
        rw_hdr_t s;
        char *sha1 = mc_digest_hex("sha1", hdr, hdrlen);
        char *sha256 = mc_digest_hex("sha256", hdr, hdrlen);
        char *md5hex;
        unsigned char md5[16];
        mc_buf_t all;
        char *joined;
        size_t joinedlen;

        mc_buf_init(&all);
        mc_buf_put(&all, hdr, hdrlen);
        mc_buf_put(&all, payload, paylen);
        joined = mc_buf_take(&all, &joinedlen);
        md5hex = joined ? mc_digest_hex("md5", joined, joinedlen) : NULL;
        free(joined);
        memset(&s, 0, sizeof(s));
        if (!sha1 || !sha256 || !md5hex || rw_hex_to_bin(md5hex, md5, 16) != 0 ||
            hdrlen + paylen > 0xffffffffu) {
            rc = PACKLIB_ERR_NOMEM;
        } else {
            rw_str(&s, RPMSIGTAG_SHA1, RPM_T_STRING, sha1);
            rw_str(&s, RPMSIGTAG_SHA256, RPM_T_STRING, sha256);
            rw_i32(&s, RPMSIGTAG_SIZE, (uint32_t)(hdrlen + paylen));
            rw_add(&s, RPMSIGTAG_MD5, RPM_T_BIN, 16, md5, 16);
            rw_i32(&s, RPMSIGTAG_PAYLOADSIZE, (uint32_t)rawlen);
            rc = rw_build(&s, RPMTAG_HEADERSIGNATURES, &sig, &siglen);
        }
        rw_free(&s);
        free(sha1);
        free(sha256);
        free(md5hex);
    }

    if (rc == PACKLIB_OK) {
        unsigned char lead[RPM_LEAD_SIZE];
        const char zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        mc_buf_t nb;
        char *nvr;

        memset(lead, 0, sizeof(lead));
        lead[0] = 0xed;
        lead[1] = 0xab;
        lead[2] = 0xee;
        lead[3] = 0xdb;
        lead[4] = 3;
        lead[7] = 0;    /* binary */
        lead[9] = 1;    /* archnum (informational) */
        mc_buf_init(&nb);
        mc_buf_printf(&nb, "%s-%s-%s", pkg->name, pkg->version.version,
                      pkg->version.release && *pkg->version.release ? pkg->version.release
                                                                    : "1");
        nvr = mc_buf_take(&nb, NULL);
        if (nvr) {
            strncpy((char *)lead + 10, nvr, 65);
        }
        free(nvr);
        lead[77] = 1;   /* osnum */
        lead[79] = 5;   /* signature type: header-style */
        mc_buf_init(&out);
        mc_buf_put(&out, lead, sizeof(lead));
        mc_buf_put(&out, sig, siglen);
        mc_buf_put(&out, zeros, (8 - (siglen % 8)) % 8);
        mc_buf_put(&out, hdr, hdrlen);
        mc_buf_put(&out, payload, paylen);
        *data = mc_buf_take(&out, size);
        if (!*data) {
            rc = PACKLIB_ERR_NOMEM;
        }
    }
    free(sig);
    free(hdr);
    free(payload);
    free(paysha);
    return rc;
}

int rpm_write_package(const package_t *pkg, const char *path)
{
    char *data = NULL;
    size_t size = 0;
    int rc = rpm_build_package(pkg, &data, &size);

    if (rc == PACKLIB_OK) {
        rc = mc_write_file(path, data, size);
    }
    free(data);
    return rc;
}
