#define _GNU_SOURCE
#include "pm.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/metadata/version.h"
#include "packlib/package.h"
#include "repolib/bundle.h"
#include "repolib/index.h"
#include "repolib/repository.h"
#include "repolib/segment.h"

#include <archive.h>
#include <archive_entry.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* architecture set                                                    */
/* ------------------------------------------------------------------ */

typedef struct pm_strs {
    char **v;
    size_t n;
    size_t cap;
} pm_strs_t;

static int pm_strs_has(const pm_strs_t *s, const char *x)
{
    size_t i;

    for (i = 0; i < s->n; i++) {
        if (!strcmp(s->v[i], x)) {
            return 1;
        }
    }
    return 0;
}

static int pm_strs_add(pm_strs_t *s, const char *x, size_t len)
{
    char *copy;

    if (!len) {
        return 0;
    }
    copy = strndup(x, len);
    if (!copy) {
        return -1;
    }
    if (pm_strs_has(s, copy)) {
        free(copy);
        return 0;
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 8;
        char **grown = (char **)realloc(s->v, cap * sizeof(*grown));
        if (!grown) {
            free(copy);
            return -1;
        }
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->n++] = copy;
    return 0;
}

static void pm_strs_free(pm_strs_t *s)
{
    size_t i;

    for (i = 0; i < s->n; i++) {
        free(s->v[i]);
    }
    free(s->v);
    memset(s, 0, sizeof(*s));
}

static int pm_cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* ------------------------------------------------------------------ */
/* per-arch package selection: newest version of every name            */
/* ------------------------------------------------------------------ */

typedef struct pm_sel {
    const char *arch;           /* db architecture */
    const package_t **pkgs;
    size_t n;
    size_t cap;
    pm_strs_t *derive;          /* collect architectures when not configured */
    int failed;
} pm_sel_t;

static int pm_derive_visit(void *ctx, const package_t *pkg)
{
    pm_sel_t *s = (pm_sel_t *)ctx;
    const char *a = pm_arch(pkg);

    if (strcmp(a, "any") && pm_strs_add(s->derive, a, strlen(a)) != 0) {
        s->failed = 1;
        return 1;
    }
    return 0;
}

static int pm_select_visit(void *ctx, const package_t *pkg)
{
    pm_sel_t *s = (pm_sel_t *)ctx;
    const char *a = pm_arch(pkg);
    size_t i;

    if (strcmp(a, "any") && strcmp(a, s->arch)) {
        return 0;
    }
    if (!packlib_package_attr_get(pkg, "location")) {
        return 0;
    }
    /* visited oldest-first: a later entry of the same name replaces it */
    for (i = 0; i < s->n; i++) {
        if (!strcmp(s->pkgs[i]->name, pkg->name)) {
            if (packlib_meta_ver_cmp(&pkg->version, &s->pkgs[i]->version) >= 0) {
                s->pkgs[i] = pkg;
            }
            return 0;
        }
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        const package_t **grown =
            (const package_t **)realloc((void *)s->pkgs, cap * sizeof(*grown));
        if (!grown) {
            s->failed = 1;
            return 1;
        }
        s->pkgs = grown;
        s->cap = cap;
    }
    s->pkgs[s->n++] = pkg;
    return 0;
}

static int pm_pkg_cmp(const void *a, const void *b)
{
    const package_t *pa = *(const package_t *const *)a;
    const package_t *pb = *(const package_t *const *)b;
    return strcmp(pa->name, pb->name);
}

/* ------------------------------------------------------------------ */
/* desc / files rendering (repo-add format)                            */
/* ------------------------------------------------------------------ */

static void pm_section(mc_buf_t *b, const char *key, const char *value)
{
    if (value && *value) {
        mc_buf_printf(b, "%%%s%%\n%s\n\n", key, value);
    }
}

static void pm_section_attrs(mc_buf_t *b, const char *key, const package_t *pkg,
                             const char *attr)
{
    size_t n = packlib_package_attr_count(pkg, attr);
    size_t i;

    if (!n) {
        return;
    }
    mc_buf_printf(b, "%%%s%%\n", key);
    for (i = 0; i < n; i++) {
        mc_buf_printf(b, "%s\n", packlib_package_attr_nth(pkg, attr, i));
    }
    mc_buf_puts(b, "\n");
}

static void pm_section_rel(mc_buf_t *b, const char *key, const package_t *pkg,
                           packlib_dep_kind_t kind)
{
    size_t i;
    int open = 0;

    for (i = 0; i < pkg->ndeps; i++) {
        char *text;

        if (pkg->deps[i].kind != kind) {
            continue;
        }
        text = pm_relation_text(&pkg->deps[i]);
        if (!text) {
            b->failed = 1;
            return;
        }
        if (!open) {
            mc_buf_printf(b, "%%%s%%\n", key);
            open = 1;
        }
        mc_buf_printf(b, "%s\n", text);
        free(text);
    }
    if (open) {
        mc_buf_puts(b, "\n");
    }
}

static char *pm_desc(const package_t *pkg, const char *filename)
{
    mc_buf_t b;
    char *evr = mc_evr(&pkg->version);
    const char *v;

    if (!evr) {
        return NULL;
    }
    mc_buf_init(&b);
    pm_section(&b, "FILENAME", filename);
    pm_section(&b, "NAME", pkg->name);
    v = packlib_package_attr_get(pkg, "pacman.base");
    pm_section(&b, "BASE", v && *v ? v : pkg->name);
    pm_section(&b, "VERSION", evr);
    free(evr);
    v = packlib_package_attr_get(pkg, "description");
    pm_section(&b, "DESC", v && *v ? v : pkg->summary);
    pm_section_attrs(&b, "GROUPS", pkg, "pacman.group");
    pm_section(&b, "CSIZE", packlib_package_attr_get(pkg, "file.size"));
    pm_section(&b, "ISIZE", packlib_package_attr_get(pkg, "installed.size"));
    pm_section(&b, "MD5SUM", packlib_package_attr_get(pkg, "file.md5"));
    pm_section(&b, "SHA256SUM", packlib_package_attr_get(pkg, "file.sha256"));
    pm_section(&b, "PGPSIG", packlib_package_attr_get(pkg, "pacman.pgpsig"));
    pm_section(&b, "URL", packlib_package_attr_get(pkg, "url"));
    if (packlib_package_attr_count(pkg, "pacman.license")) {
        pm_section_attrs(&b, "LICENSE", pkg, "pacman.license");
    } else {
        pm_section(&b, "LICENSE", pkg->license);
    }
    pm_section(&b, "ARCH", pm_arch(pkg));
    pm_section(&b, "BUILDDATE", packlib_package_attr_get(pkg, "build.time"));
    pm_section(&b, "PACKAGER", packlib_package_attr_get(pkg, "packager"));
    pm_section_rel(&b, "REPLACES", pkg, PACKLIB_DEP_REPLACES);
    pm_section_rel(&b, "CONFLICTS", pkg, PACKLIB_DEP_CONFLICTS);
    pm_section_rel(&b, "PROVIDES", pkg, PACKLIB_DEP_PROVIDES);
    pm_section_rel(&b, "DEPENDS", pkg, PACKLIB_DEP_REQUIRES);
    if (packlib_package_attr_count(pkg, "pacman.optdepend")) {
        pm_section_attrs(&b, "OPTDEPENDS", pkg, "pacman.optdepend");
    } else {
        pm_section_rel(&b, "OPTDEPENDS", pkg, PACKLIB_DEP_OPTIONAL);
    }
    if (packlib_package_attr_count(pkg, "pacman.makedepend") ||
        packlib_package_attr_count(pkg, "pacman.checkdepend")) {
        pm_section_attrs(&b, "MAKEDEPENDS", pkg, "pacman.makedepend");
        pm_section_attrs(&b, "CHECKDEPENDS", pkg, "pacman.checkdepend");
    } else {
        pm_section_rel(&b, "MAKEDEPENDS", pkg, PACKLIB_DEP_BUILD_REQUIRES);
    }
    return mc_buf_take(&b, NULL);
}

static int pm_files_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    pm_strs_t *s = (pm_strs_t *)ctx;
    mc_buf_t b;
    char *line;
    int rc;

    (void)size;
    mc_buf_init(&b);
    mc_buf_puts(&b, path[0] == '/' ? path + 1 : path);
    if (st->type == PACKLIB_CONTENT_TYPE_DIR) {
        mc_buf_puts(&b, "/");
    }
    line = mc_buf_take(&b, NULL);
    if (!line) {
        return 1;
    }
    rc = pm_strs_add(s, line, strlen(line));
    free(line);
    return rc ? 1 : 0;
}

static char *pm_files(const package_t *pkg)
{
    pm_strs_t s;
    mc_buf_t b;
    size_t i;

    memset(&s, 0, sizeof(s));
    if (packlib_package_content_walk(pkg, pm_files_visit, &s) != 0) {
        pm_strs_free(&s);
        return NULL;
    }
    if (s.n) {
        qsort(s.v, s.n, sizeof(*s.v), pm_cmp_str);
    }
    mc_buf_init(&b);
    mc_buf_puts(&b, "%FILES%\n");
    for (i = 0; i < s.n; i++) {
        mc_buf_printf(&b, "%s\n", s.v[i]);
    }
    mc_buf_puts(&b, "\n");
    pm_strs_free(&s);
    return mc_buf_take(&b, NULL);
}

/* ------------------------------------------------------------------ */
/* deterministic ustar writer                                          */
/* ------------------------------------------------------------------ */

static void pm_octal(unsigned char *field, size_t width, unsigned long long v)
{
    size_t i = width - 1;

    field[i] = '\0';
    while (i > 0) {
        i--;
        field[i] = (unsigned char)('0' + (v & 7u));
        v >>= 3;
    }
}

int pm_tar_header(unsigned char *h, const char *path, int dir, size_t size, long long mtime)
{
    size_t len = strlen(path);
    unsigned sum = 0;
    size_t i;

    memset(h, 0, PM_TAR_BLOCK);
    if (len <= 100) {
        memcpy(h, path, len);
    } else {
        /* split into prefix (<=155) '/' name (<=100) */
        const char *cut = NULL;
        const char *p;

        for (p = path; *p; p++) {
            if (*p == '/' && (size_t)(p - path) <= 155 && len - (size_t)(p - path) - 1 <= 100 &&
                p[1]) {
                cut = p;
                break;
            }
        }
        if (!cut) {
            return -1;
        }
        memcpy(h + 345, path, (size_t)(cut - path));
        memcpy(h, cut + 1, len - (size_t)(cut - path) - 1);
    }
    pm_octal(h + 100, 8, dir ? 0755 : 0644);
    pm_octal(h + 108, 8, 0);
    pm_octal(h + 116, 8, 0);
    pm_octal(h + 124, 12, dir ? 0 : (unsigned long long)size);
    pm_octal(h + 136, 12, mtime > 0 ? (unsigned long long)mtime : 0);
    h[156] = dir ? '5' : '0';
    memcpy(h + 257, "ustar", 6);
    h[263] = '0';
    h[264] = '0';
    memcpy(h + 265, "root", 4);
    memcpy(h + 297, "root", 4);
    pm_octal(h + 329, 8, 0);
    pm_octal(h + 337, 8, 0);
    memset(h + 148, ' ', 8);
    for (i = 0; i < PM_TAR_BLOCK; i++) {
        sum += h[i];
    }
    pm_octal(h + 148, 7, sum);
    h[155] = ' ';
    return 0;
}

static int pm_tar_member(mc_buf_t *b, const char *path, int dir, const char *data,
                         size_t size, long long mtime)
{
    unsigned char h[PM_TAR_BLOCK];
    size_t pad;

    if (pm_tar_header(h, path, dir, size, mtime) != 0) {
        return -1;
    }
    mc_buf_put(b, h, sizeof(h));
    if (!dir && size) {
        mc_buf_put(b, data, size);
        pad = (PM_TAR_BLOCK - size % PM_TAR_BLOCK) % PM_TAR_BLOCK;
        memset(h, 0, sizeof(h));
        mc_buf_put(b, h, pad);
    }
    return b->failed ? -1 : 0;
}

long long pm_build_time(const package_t *pkg)
{
    const char *bt = packlib_package_attr_get(pkg, "build.time");
    long long t = bt ? strtoll(bt, NULL, 10) : 0;

    return t > 0 ? t : 0;
}

char *pm_entry_dir(const package_t *pkg)
{
    char *evr = mc_evr(&pkg->version);
    mc_buf_t p;

    if (!evr) {
        return NULL;
    }
    mc_buf_init(&p);
    mc_buf_printf(&p, "%s-%s", pkg->name, evr);
    free(evr);
    return mc_buf_take(&p, NULL);
}

/* "<name>-<evr>/" dir entry + desc [+ files] of one package. */
static int pm_members(const package_t *pkg, int with_files, mc_buf_t *out)
{
    const char *loc = packlib_package_attr_get(pkg, "location");
    long long mtime = pm_build_time(pkg);
    char *dir = pm_entry_dir(pkg);
    char *desc = NULL;
    char *path = NULL;
    mc_buf_t p;
    int rc = 0;

    desc = dir && loc ? pm_desc(pkg, mc_basename(loc)) : NULL;
    if (!dir || !desc) {
        rc = -1;
    }
    if (rc == 0) {
        mc_buf_init(&p);
        mc_buf_printf(&p, "%s/", dir);
        path = mc_buf_take(&p, NULL);
        rc = path ? pm_tar_member(out, path, 1, NULL, 0, mtime) : -1;
        free(path);
    }
    if (rc == 0) {
        mc_buf_init(&p);
        mc_buf_printf(&p, "%s/desc", dir);
        path = mc_buf_take(&p, NULL);
        rc = path ? pm_tar_member(out, path, 0, desc, strlen(desc), mtime) : -1;
        free(path);
    }
    if (rc == 0 && with_files) {
        char *files = pm_files(pkg);

        mc_buf_init(&p);
        mc_buf_printf(&p, "%s/files", dir);
        path = mc_buf_take(&p, NULL);
        rc = path && files ? pm_tar_member(out, path, 0, files, strlen(files), mtime) : -1;
        free(path);
        free(files);
    }
    free(dir);
    free(desc);
    return rc;
}

static long long pm_old_mtime(const char *h)
{
    long long v = 0;
    size_t i;

    for (i = 136; i < 147 && h[i] >= '0' && h[i] <= '7'; i++) {
        v = v * 8 + (h[i] - '0');
    }
    return v;
}

typedef struct pm_render {
    const package_parser_t *parser;
    const char *base;           /* render.base or NULL: nothing to reuse */
    const package_t *meta;      /* generated group meta-packages (location groups/...) */
    size_t nmeta;
} pm_render_t;

/*
 * Copy the package's fragment of the old part when its beacon holds: the
 * segment must start with exactly the dir header this writer would produce
 * and must name the package file. Returns 1 when reused.
 */
static int pm_try_reuse(repolib_composer_t *c, const char *old, size_t oldlen,
                        const package_t *pkg, const char *part)
{
    repolib_segment_t seg;
    unsigned char h[PM_TAR_BLOCK];
    const char *loc = packlib_package_attr_get(pkg, "location");
    char *dir;
    char *path = NULL;
    char *needle = NULL;
    mc_buf_t b;
    int ok = 0;

    if (!old || !loc || repolib_segment_get(pkg, part, &seg) != REPOLIB_OK ||
        seg.offset > oldlen || seg.length < PM_TAR_BLOCK || seg.length > oldlen - seg.offset) {
        return 0;
    }
    dir = pm_entry_dir(pkg);
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s/", dir ? dir : "");
    path = mc_buf_take(&b, NULL);
    mc_buf_init(&b);
    mc_buf_printf(&b, "%%FILENAME%%\n%s\n", mc_basename(loc));
    needle = mc_buf_take(&b, NULL);
    /*
     * The mtime is taken from the old header (it is the build time the
     * fragment was rendered with; a caller may have dropped that attribute);
     * every other byte must be what this writer produces for the package.
     */
    if (dir && path && needle &&
        pm_tar_header(h, path, 1, 0, pm_old_mtime(old + seg.offset)) == 0 &&
        !memcmp(old + seg.offset, h, PM_TAR_BLOCK)) {
        ok = repolib_composer_reuse(c, &seg, NULL, needle) == REPOLIB_OK;
    }
    free(dir);
    free(path);
    free(needle);
    return ok;
}

/* Build <db>.db.tar.gz (with_files 0) or <db>.files.tar.gz (with_files 1). */
static int pm_db_build(const pm_render_t *r, const package_t *const *pkgs, size_t n,
                       int with_files, const char *part, char **gz, size_t *gzlen)
{
    repolib_composer_t *c = NULL;
    char *old = NULL;
    size_t oldlen = 0;
    char *tar = NULL;
    size_t tarlen = 0;
    size_t i;
    int rc = 0;

    *gz = NULL;
    *gzlen = 0;
    if (r->base && mc_part_load(r->base, part, &old, &oldlen) != PACKLIB_OK) {
        old = NULL;
        oldlen = 0;
    }
    if (repolib_composer_create(old, oldlen, &c) != REPOLIB_OK) {
        free(old);
        return -1;
    }
    for (i = 0; i < n && rc == 0; i++) {
        const package_t *pkg = pkgs[i];
        const char *loc = packlib_package_attr_get(pkg, "location");
        package_t parsed;
        int have = 0;
        mc_buf_t b;

        if (pm_try_reuse(c, old, oldlen, pkg, part)) {
            continue;
        }
        /*
         * A package without content came from the rendered metadata
         * (or was slimmed by the caller): its fragment cannot be reused, so
         * read the package file itself.
         */
        if (r->base && loc && packlib_package_content_count(pkg) == 0 &&
            strncmp(loc, "groups/", 7) != 0) {
            char *path = NULL;

            mc_buf_init(&b);
            mc_buf_printf(&b, "%s/%s", r->base, loc);
            path = mc_buf_take(&b, NULL);
            parsed = packlib_package_create(r->parser);
            if (path && pm_parse_file(r->parser, path, &parsed) == PACKLIB_OK &&
                parsed.name && packlib_package_attr_set(&parsed, "location", loc) == 0) {
                have = 1;
            } else {
                packlib_package_destroy(&parsed);
            }
            free(path);
        }
        mc_buf_init(&b);
        rc = pm_members(have ? &parsed : pkg, with_files, &b);
        if (rc == 0 && !b.failed) {
            rc = repolib_composer_put(c, b.data, b.len) == REPOLIB_OK ? 0 : -1;
        } else {
            rc = -1;
        }
        mc_buf_free(&b);
        if (have) {
            packlib_package_destroy(&parsed);
        }
    }
    if (rc == 0) {
        unsigned char zero[2 * PM_TAR_BLOCK];

        memset(zero, 0, sizeof(zero));
        rc = repolib_composer_put(c, zero, sizeof(zero)) == REPOLIB_OK ? 0 : -1;
    }
    if (rc == 0) {
        rc = repolib_composer_take(c, &tar, &tarlen) == REPOLIB_OK ? 0 : -1;
    }
    repolib_composer_destroy(c);
    free(old);
    if (rc == 0) {
        rc = mc_gzip(tar, tarlen, gz, gzlen) == PACKLIB_OK ? 0 : -1;
    }
    free(tar);
    return rc;
}

/* ------------------------------------------------------------------ */
/* bundle                                                              */
/* ------------------------------------------------------------------ */

static char *pm_join3(const char *a, const char *b, const char *c)
{
    mc_buf_t p;

    mc_buf_init(&p);
    mc_buf_printf(&p, "%s%s%s", a, b, c);
    return mc_buf_take(&p, NULL);
}

static int pm_fill_arch(const pm_render_t *r, const repolib_repository_t *repo,
                        const char *db, const char *arch, repolib_bundle_t *bundle)
{
    pm_sel_t sel;
    char *gz = NULL;
    size_t gzlen = 0;
    char *dir;
    char *p = NULL;
    size_t i;
    int rc = REPOLIB_OK;

    memset(&sel, 0, sizeof(sel));
    sel.arch = arch;
    mc_repo_each(repo, pm_select_visit, &sel);
    for (i = 0; i < r->nmeta && !sel.failed; i++) {
        pm_select_visit(&sel, &r->meta[i]); /* arch "any": every database */
    }
    if (sel.failed) {
        free((void *)sel.pkgs);
        return REPOLIB_ERR_NOMEM;
    }
    if (sel.n) {
        qsort((void *)sel.pkgs, sel.n, sizeof(*sel.pkgs), pm_pkg_cmp);
    }
    dir = pm_join3("os/", arch, "/");
    if (!dir) {
        free((void *)sel.pkgs);
        return REPOLIB_ERR_NOMEM;
    }
    /* package symlinks first, then the databases (index last) */
    for (i = 0; i < sel.n && rc == REPOLIB_OK; i++) {
        const char *loc = packlib_package_attr_get(sel.pkgs[i], "location");
        int sig = packlib_package_attr_get(sel.pkgs[i], "pacman.pgpsig") != NULL;
        char *link = pm_join3(dir, mc_basename(loc), "");
        char *target = pm_join3("../../", loc, "");

        if (!sig && r->base) {
            /* the caller may have dropped the attribute: ask the filesystem */
            char *sp = pm_join3(r->base, "/", loc);
            char *sf = sp ? pm_join3(sp, ".sig", "") : NULL;
            sig = sf && access(sf, F_OK) == 0;
            free(sp);
            free(sf);
        }

        rc = link && target ? repolib_bundle_add_link(bundle, link, target) : REPOLIB_ERR_NOMEM;
        if (rc == REPOLIB_OK && sig) {
            char *l2 = pm_join3(link, ".sig", "");
            char *t2 = pm_join3(target, ".sig", "");
            rc = l2 && t2 ? repolib_bundle_add_link(bundle, l2, t2) : REPOLIB_ERR_NOMEM;
            free(l2);
            free(t2);
        }
        free(link);
        free(target);
    }
    if (rc == REPOLIB_OK) {
        p = pm_join3(dir, db, ".files.tar.gz");
        rc = p && pm_db_build(r, sel.pkgs, sel.n, 1, p, &gz, &gzlen) == 0 ? REPOLIB_OK
                                                                          : REPOLIB_ERR_IO;
        if (rc == REPOLIB_OK) {
            rc = repolib_bundle_add_file_take(bundle, p, gz, gzlen, 0644);
            if (rc != REPOLIB_OK) {
                free(gz);
            }
        }
        free(p);
    }
    if (rc == REPOLIB_OK) {
        char *l = pm_join3(dir, db, ".files");
        char *t = pm_join3(db, ".files.tar.gz", "");
        rc = l && t ? repolib_bundle_add_link(bundle, l, t) : REPOLIB_ERR_NOMEM;
        free(l);
        free(t);
    }
    if (rc == REPOLIB_OK) {
        p = pm_join3(dir, db, ".db.tar.gz");
        rc = p && pm_db_build(r, sel.pkgs, sel.n, 0, p, &gz, &gzlen) == 0 ? REPOLIB_OK
                                                                          : REPOLIB_ERR_IO;
        if (rc == REPOLIB_OK) {
            rc = repolib_bundle_add_file_take(bundle, p, gz, gzlen, 0644);
            if (rc != REPOLIB_OK) {
                free(gz);
            }
        }
        free(p);
    }
    if (rc == REPOLIB_OK) {
        char *l = pm_join3(dir, db, ".db");
        char *t = pm_join3(db, ".db.tar.gz", "");
        rc = l && t ? repolib_bundle_add_link(bundle, l, t) : REPOLIB_ERR_NOMEM;
        free(l);
        free(t);
    }
    free(dir);
    free((void *)sel.pkgs);
    return rc;
}

static int pm_db_name_valid(const char *s)
{
    const char *p;

    if (!s || !*s || *s == '.' || *s == '-' || strlen(s) > 128) {
        return 0;
    }
    for (p = s; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || strchr("._+-@", *p))) {
            return 0;
        }
    }
    return 1;
}

static int pm_fill_groups(const package_parser_t *parser, const repolib_repository_t *repo,
                          const package_t *metas, size_t nmeta, repolib_bundle_t *bundle)
{
    pm_render_t r;
    pm_strs_t arches;
    char *name = NULL;
    const char *db;
    const char *v;
    size_t i;
    int rc = REPOLIB_OK;

    memset(&r, 0, sizeof(r));
    r.parser = parser;
    r.meta = metas;
    r.nmeta = nmeta;
    r.base = repolib_repository_attr_get(repo, REPOLIB_ATTR_RENDER_BASE);
    if (r.base && !*r.base) {
        r.base = NULL;
    }
    memset(&arches, 0, sizeof(arches));
    for (i = 0; (v = repolib_repository_attr_nth(repo, "architectures", i)) != NULL; i++) {
        while (*v) {
            size_t len = strcspn(v, " \t,");
            if (len && strncmp(v, "any", len ? len : 1) != 0 &&
                pm_strs_add(&arches, v, len) != 0) {
                pm_strs_free(&arches);
                return REPOLIB_ERR_NOMEM;
            }
            v += len;
            v += strspn(v, " \t,");
        }
    }
    if (!arches.n) {
        pm_sel_t sel;

        memset(&sel, 0, sizeof(sel));
        sel.derive = &arches;
        mc_repo_each(repo, pm_derive_visit, &sel);
        if (sel.failed || (!arches.n && pm_strs_add(&arches, "x86_64", 6) != 0)) {
            pm_strs_free(&arches);
            return REPOLIB_ERR_NOMEM;
        }
    }
    qsort(arches.v, arches.n, sizeof(*arches.v), pm_cmp_str);

    db = repolib_repository_attr_get(repo, "db_name");
    if (!db || !*db) {
        repolib_repository_name(repo, &name);
        db = name && *name ? name : "repo";
    }
    if (!pm_db_name_valid(db)) {
        repolib_string_free(name);
        pm_strs_free(&arches);
        return REPOLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < arches.n && rc == REPOLIB_OK; i++) {
        if (!pm_db_name_valid(arches.v[i])) {
            rc = REPOLIB_ERR_INVALID_ARG;
            break;
        }
        rc = pm_fill_arch(&r, repo, db, arches.v[i], bundle);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, "os");
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, "groups");
    }
    repolib_string_free(name);
    pm_strs_free(&arches);
    return rc;
}

/*
 * Meta-package of a "meta" group (repository attributes, mc_groups_load):
 * <id>-<version>-1-any.pkg.tar.zst depending on the members, stored at
 * groups/<id>/ and listed in every database -> `pacman -S <id>`.
 * Deterministic bytes: build time 0, no payload. The meta-package also
 * belongs to group <id>, so `pacman -Sg <id>` names it.
 */
static int pm_meta_build(const package_parser_t *parser, const repolib_repository_t *repo,
                         const mc_group_t *g, package_t *out, repolib_bundle_t *bundle)
{
    const char *maint = repolib_repository_attr_get(repo, "maintainer");
    char *bytes = NULL;
    size_t len = 0;
    char *text = NULL;
    char *loc = NULL;
    char *md5 = NULL;
    char *sha = NULL;
    mc_buf_t b;
    size_t i;
    int rc;

    *out = packlib_package_create(parser);
    out->name = strdup(g->id);
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s%s", g->version, strchr(g->version, '-') ? "" : "-1");
    text = mc_buf_take(&b, NULL);
    rc = out->name && text ? mc_ver_parse(text, &out->version) : PACKLIB_ERR_NOMEM;
    free(text);
    text = NULL;
    out->arch = PACKAGE_ARCH_GENERIC;
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s%s%s", g->name, *g->description ? ": " : "", g->description);
    text = mc_buf_take(&b, NULL);
    if (rc == PACKLIB_OK) {
        rc = text ? packlib_package_attr_set(out, "description", text) : PACKLIB_ERR_NOMEM;
    }
    free(text);
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(out, "pacman.arch", "any");
    }
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(out, "build.time", "0");
    }
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(out, "packager",
                                      maint && *maint ? maint : "repoctl <root@localhost>");
    }
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_add(out, "pacman.group", g->id);
    }
    for (i = 0; i < g->npackages && rc == PACKLIB_OK; i++) {
        rc = packlib_package_relation_add(out, PACKLIB_DEP_REQUIRES, g->packages[i], "",
                                          PACKAGE_ARCH_UNKNOWN, 0);
    }
    if (rc == PACKLIB_OK) {
        rc = pm_build(out, &bytes, &len);
    }
    if (rc == PACKLIB_OK) {
        char *evr = mc_evr(&out->version);

        mc_buf_init(&b);
        mc_buf_printf(&b, "groups/%s/%s-%s-any.pkg.tar.zst", g->id, g->id, evr ? evr : "");
        loc = evr ? mc_buf_take(&b, NULL) : NULL;
        if (!evr) {
            mc_buf_free(&b);
        }
        free(evr);
        md5 = mc_digest_hex("md5", bytes, len);
        sha = mc_digest_hex("sha256", bytes, len);
        mc_buf_init(&b);
        mc_buf_printf(&b, "%zu", len);
        text = mc_buf_take(&b, NULL);
        rc = loc && md5 && sha && text ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
    }
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "location", loc);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.name", mc_basename(loc));
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.size", text);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.md5", md5);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.sha256", sha);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "installed.size", "0");
    if (rc == PACKLIB_OK) {
        rc = repolib_bundle_add_file_take(bundle, loc, bytes, len, 0644) == REPOLIB_OK
                 ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
        if (rc == PACKLIB_OK) {
            bytes = NULL;
        }
    }
    free(bytes);
    free(loc);
    free(md5);
    free(sha);
    free(text);
    return rc;
}

int pm_fill_bundle(const package_parser_t *parser, const repolib_repository_t *repo,
                   repolib_bundle_t *bundle)
{
    mc_groups_t groups;
    package_t *metas = NULL;
    size_t nmeta = 0;
    size_t i;
    int rc = REPOLIB_OK;

    if (mc_groups_load(repo, &groups) != PACKLIB_OK) {
        return REPOLIB_ERR_NOMEM;
    }
    if (groups.count) {
        metas = (package_t *)calloc(groups.count, sizeof(*metas));
        rc = metas ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
    }
    for (i = 0; i < groups.count && rc == REPOLIB_OK; i++) {
        repolib_package_record_t *rec = NULL;

        /* a real package of that name wins over the generated one */
        if (repolib_repository_record_find(repo, groups.items[i].id, &rec) == REPOLIB_OK &&
            rec) {
            continue;
        }
        rc = pm_meta_build(parser, repo, &groups.items[i], &metas[nmeta], bundle) == PACKLIB_OK
                 ? REPOLIB_OK : REPOLIB_ERR_IO;
        nmeta++;
    }
    if (rc == REPOLIB_OK) {
        rc = pm_fill_groups(parser, repo, metas, nmeta, bundle);
    }
    for (i = 0; i < nmeta; i++) {
        packlib_package_destroy(&metas[i]);
    }
    free(metas);
    mc_groups_free(&groups);
    return rc;
}

/* ------------------------------------------------------------------ */
/* database loading                                                    */
/* ------------------------------------------------------------------ */

typedef struct pm_dbpkg {
    char *dir;
    package_t pkg;
} pm_dbpkg_t;

typedef struct pm_dbset {
    pm_dbpkg_t *v;
    size_t n;
    size_t cap;
} pm_dbset_t;

static package_t *pm_dbset_get(pm_dbset_t *s, const package_parser_t *parser,
                               const char *dir, size_t dirlen)
{
    size_t i;

    for (i = 0; i < s->n; i++) {
        if (strlen(s->v[i].dir) == dirlen && !strncmp(s->v[i].dir, dir, dirlen)) {
            return &s->v[i].pkg;
        }
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        pm_dbpkg_t *grown = (pm_dbpkg_t *)realloc(s->v, cap * sizeof(*grown));
        if (!grown) {
            return NULL;
        }
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->n].dir = strndup(dir, dirlen);
    if (!s->v[s->n].dir) {
        return NULL;
    }
    s->v[s->n].pkg = packlib_package_create(parser);
    return &s->v[s->n++].pkg;
}

static const char *pm_desc_key(const char *section)
{
    const char *map[][2] = {
        { "NAME", "pkgname" },        { "BASE", "pkgbase" },
        { "VERSION", "pkgver" },      { "DESC", "pkgdesc" },
        { "GROUPS", "group" },        { "ISIZE", "size" },
        { "URL", "url" },             { "LICENSE", "license" },
        { "ARCH", "arch" },           { "BUILDDATE", "builddate" },
        { "PACKAGER", "packager" },   { "REPLACES", "replaces" },
        { "CONFLICTS", "conflict" },  { "PROVIDES", "provides" },
        { "DEPENDS", "depend" },      { "OPTDEPENDS", "optdepend" },
        { "MAKEDEPENDS", "makedepend" }, { "CHECKDEPENDS", "checkdepend" },
    };
    size_t i;

    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strcmp(section, map[i][0])) {
            return map[i][1];
        }
    }
    return NULL;
}

static const char *pm_desc_attr(const char *section)
{
    if (!strcmp(section, "FILENAME")) {
        return "file.name";
    }
    if (!strcmp(section, "CSIZE")) {
        return "file.size";
    }
    if (!strcmp(section, "MD5SUM")) {
        return "file.md5";
    }
    if (!strcmp(section, "SHA256SUM")) {
        return "file.sha256";
    }
    if (!strcmp(section, "PGPSIG")) {
        return "pacman.pgpsig";
    }
    return NULL;
}

int pm_desc_parse(package_t *pkg, const char *text, size_t size)
{
    const char *p = text;
    const char *end = text + size;
    char *section = NULL;
    int rc = PACKLIB_OK;

    while (p < end && rc == PACKLIB_OK) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t len = (size_t)(le - p);
        char *line;

        if (len && p[len - 1] == '\r') {
            len--;
        }
        line = strndup(p, len);
        if (!line) {
            rc = PACKLIB_ERR_NOMEM;
            break;
        }
        if (len >= 2 && line[0] == '%' && line[len - 1] == '%') {
            free(section);
            line[len - 1] = '\0';
            section = strdup(line + 1);
            if (!section) {
                rc = PACKLIB_ERR_NOMEM;
            }
        } else if (len && section && memchr(line, '\0', len) == NULL) {
            const char *key = pm_desc_key(section);
            const char *attr = pm_desc_attr(section);

            if (!strcmp(section, "FILES")) {
                packlib_stat_t st;
                mc_buf_t b;
                char *path;
                size_t plen;

                memset(&st, 0, sizeof(st));
                st.type = line[len - 1] == '/' ? PACKLIB_CONTENT_TYPE_DIR
                                               : PACKLIB_CONTENT_TYPE_FILE;
                st.mode = st.type == PACKLIB_CONTENT_TYPE_DIR ? 0755 : 0644;
                mc_buf_init(&b);
                mc_buf_printf(&b, "/%s", line);
                path = mc_buf_take(&b, &plen);
                if (!path) {
                    rc = PACKLIB_ERR_NOMEM;
                } else {
                    while (plen > 1 && path[plen - 1] == '/') {
                        path[--plen] = '\0';
                    }
                    if (plen > 1) {
                        int r = packlib_package_content_import(pkg, path, &st, NULL, 0);
                        rc = r == PACKLIB_ERR_NOMEM ? r : PACKLIB_OK;
                    }
                    free(path);
                }
            } else if (key) {
                rc = pm_pkginfo_apply(pkg, key, line);
            } else if (attr) {
                rc = packlib_package_attr_set(pkg, attr, line);
            }
        }
        free(line);
        p = nl ? nl + 1 : end;
    }
    free(section);
    return rc;
}

int pm_db_load(const package_parser_t *parser, const char *data, size_t size,
               repolib_repository_t **out)
{
    struct archive *a;
    struct archive_entry *e;
    pm_dbset_t set;
    repolib_repository_t *repo = NULL;
    size_t i;
    int r;
    int rc = REPOLIB_OK;

    if (!data || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    memset(&set, 0, sizeof(set));
    a = archive_read_new();
    if (!a) {
        return REPOLIB_ERR_NOMEM;
    }
    archive_read_support_filter_all(a);
    archive_read_support_format_tar(a);
    archive_read_support_format_empty(a);
    if (archive_read_open_memory(a, data, size) != ARCHIVE_OK) {
        archive_read_free(a);
        return REPOLIB_ERR_PARSE;
    }
    while (rc == REPOLIB_OK && (r = archive_read_next_header(a, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e);
        const char *slash = name ? strchr(name, '/') : NULL;
        package_t *pkg;
        char *text = NULL;
        size_t len = 0;

        if (!slash || archive_entry_filetype(e) != AE_IFREG ||
            (strcmp(slash + 1, "desc") && strcmp(slash + 1, "files"))) {
            continue;
        }
        pkg = pm_dbset_get(&set, parser, name, (size_t)(slash - name));
        if (!pkg) {
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        rc = pm_read_member(a, &text, &len) == PACKLIB_OK ? REPOLIB_OK : REPOLIB_ERR_PARSE;
        if (rc == REPOLIB_OK) {
            rc = pm_desc_parse(pkg, text, len) == PACKLIB_OK ? REPOLIB_OK : REPOLIB_ERR_PARSE;
        }
        free(text);
    }
    if (rc == REPOLIB_OK && r != ARCHIVE_EOF) {
        rc = REPOLIB_ERR_PARSE;
    }
    archive_read_free(a);
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_create("pacman", &repo);
    }
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
    }
    for (i = 0; i < set.n; i++) {
        package_t *pkg = &set.v[i].pkg;

        if (rc == REPOLIB_OK && pkg->name && *pkg->name) {
            const char *fn = packlib_package_attr_get(pkg, "file.name");
            if (fn && *fn) {
                rc = packlib_package_attr_set(pkg, "location", fn) == PACKLIB_OK
                         ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
            }
            if (rc == REPOLIB_OK) {
                rc = mc_repo_add_package(repo, pkg);
            }
        }
        packlib_package_destroy(pkg);
        free(set.v[i].dir);
    }
    free(set.v);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}
