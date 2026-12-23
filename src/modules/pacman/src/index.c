#define _GNU_SOURCE
/*
 * Rebuild the register of a rendered pacman repository from its databases
 * (os/<arch>/<db>.db.tar.gz and .files.tar.gz) -- no package file is opened.
 *
 * Every package gets "location" (resolved through the os/<arch>/<file>
 * symlink the renderer creates), "file.size" (%CSIZE%) and one "segment" per
 * database part: the contiguous tar members "<name>-<evr>/", ".../desc" and
 * ".../files" in the decompressed archive.
 *
 * Older versions kept in the pool are not listed by a pacman database (it
 * holds the newest version of every name). They are reported as stubs
 * derived from the storage layout (name and version from the path, arch
 * from the canonical file name, size from stat) so that a caller does not
 * mistake them for new packages; a stub has no segments and no content
 * tree, so if it ever becomes the newest version the renderer reads its file.
 */
#include "pm.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/package.h"
#include "packlib/metadata/version.h"
#include "repolib/bundle.h"
#include "repolib/index.h"
#include "repolib/repository.h"
#include "repolib/segment.h"
#include "repolib/storage.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct pm_ipkg {
    char *file;          /* %FILENAME% */
    package_t pkg;
} pm_ipkg_t;

typedef struct pm_byname {
    const char *name;
    size_t index;        /* into pm_iset.v */
} pm_byname_t;

typedef struct pm_iset {
    const package_parser_t *parser;
    const char *dir;
    pm_ipkg_t *v;
    size_t n;
    size_t cap;
    const char **locs;   /* sorted locations of indexed packages (stub pass) */
    size_t nlocs;
    struct pm_byname *names; /* indexed packages sorted by name (stub pass) */
    size_t nnames;
    int failed;
} pm_iset_t;

static char *pm_cat(const char *a, const char *b, const char *c, const char *d)
{
    mc_buf_t p;

    mc_buf_init(&p);
    mc_buf_printf(&p, "%s%s%s%s", a, b, c, d);
    return mc_buf_take(&p, NULL);
}

static pm_ipkg_t *pm_iset_find(pm_iset_t *s, const char *file)
{
    size_t i;

    for (i = 0; i < s->n; i++) {
        if (s->v[i].file && !strcmp(s->v[i].file, file)) {
            return &s->v[i];
        }
    }
    return NULL;
}

static pm_ipkg_t *pm_iset_push(pm_iset_t *s)
{
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        pm_ipkg_t *grown = (pm_ipkg_t *)realloc(s->v, cap * sizeof(*grown));
        if (!grown) {
            return NULL;
        }
        s->v = grown;
        s->cap = cap;
    }
    memset(&s->v[s->n], 0, sizeof(s->v[s->n]));
    s->v[s->n].pkg = packlib_package_create(s->parser);
    return &s->v[s->n++];
}

/* ------------------------------------------------------------------ */
/* ustar reader over decompressed bytes                                */
/* ------------------------------------------------------------------ */

static unsigned long long pm_unoctal(const char *f, size_t width)
{
    unsigned long long v = 0;
    size_t i;

    for (i = 0; i < width && f[i] == ' '; i++) {
    }
    for (; i < width && f[i] >= '0' && f[i] <= '7'; i++) {
        v = (v << 3) | (unsigned long long)(f[i] - '0');
    }
    return v;
}

typedef struct pm_member {
    char *path;
    size_t start;      /* header offset */
    size_t data;       /* data offset */
    size_t size;
    size_t end;        /* offset after padding */
} pm_member_t;

/* Next member at *off; 1 member, 0 end of archive, -1 malformed. */
static int pm_tar_next(const char *buf, size_t len, size_t *off, pm_member_t *m)
{
    const char *h;
    size_t i;
    size_t nlen;
    size_t plen;
    unsigned long long size;
    mc_buf_t b;

    memset(m, 0, sizeof(*m));
    if (*off + PM_TAR_BLOCK > len) {
        return *off == len ? 0 : -1;
    }
    h = buf + *off;
    for (i = 0; i < PM_TAR_BLOCK && !h[i]; i++) {
    }
    if (i == PM_TAR_BLOCK) {
        return 0;
    }
    size = pm_unoctal(h + 124, 12);
    nlen = strnlen(h, 100);
    plen = strnlen(h + 345, 155);
    if (size > len) {
        return -1;
    }
    m->start = *off;
    m->data = *off + PM_TAR_BLOCK;
    m->size = (size_t)size;
    m->end = m->data + ((m->size + PM_TAR_BLOCK - 1) / PM_TAR_BLOCK) * PM_TAR_BLOCK;
    if (m->end > len || m->end < m->data) {
        return -1;
    }
    mc_buf_init(&b);
    if (plen && !memcmp(h + 257, "ustar", 5)) {
        mc_buf_put(&b, h + 345, plen);
        mc_buf_put(&b, "/", 1);
    }
    mc_buf_put(&b, h, nlen);
    m->path = mc_buf_take(&b, NULL);
    if (!m->path) {
        return -1;
    }
    *off = m->end;
    return 1;
}

/* Value of the first line after "%FILENAME%\n" in a desc text; caller frees. */
static char *pm_desc_filename(const char *text, size_t size)
{
    const char *key = "%FILENAME%\n";
    const char *p = memmem(text, size, key, strlen(key));
    const char *end;

    if (!p) {
        return NULL;
    }
    p += strlen(key);
    end = memchr(p, '\n', size - (size_t)(p - text));
    return end && end > p ? strndup(p, (size_t)(end - p)) : NULL;
}

typedef struct pm_group {
    char *top;          /* "<name>-<evr>" */
    size_t start;
    size_t end;
    size_t desc;        /* desc data offset, valid when has_desc */
    size_t desc_size;
    int has_desc;
} pm_group_t;

/* Called for every contiguous group of members sharing a top directory. */
typedef int (*pm_group_fn)(pm_iset_t *s, const char *part, const char *arch,
                           const char *buf, const pm_group_t *g, int is_db);

static int pm_part_walk(pm_iset_t *s, const char *part, const char *arch, int is_db,
                        pm_group_fn fn)
{
    char *buf = NULL;
    size_t len = 0;
    size_t off = 0;
    pm_member_t m;
    pm_group_t g;
    int r;
    int rc = 0;

    if (mc_part_load(s->dir, part, &buf, &len) != PACKLIB_OK) {
        return is_db ? -1 : 0; /* a missing .files part is tolerated */
    }
    memset(&g, 0, sizeof(g));
    while (rc == 0 && (r = pm_tar_next(buf, len, &off, &m)) == 1) {
        const char *slash = strchr(m.path, '/');
        size_t toplen = slash ? (size_t)(slash - m.path) : strlen(m.path);

        if (!g.top || strlen(g.top) != toplen || strncmp(g.top, m.path, toplen)) {
            if (g.top) {
                rc = fn(s, part, arch, buf, &g, is_db);
                free(g.top);
            }
            memset(&g, 0, sizeof(g));
            g.top = strndup(m.path, toplen);
            g.start = m.start;
            if (!g.top) {
                rc = -1;
            }
        }
        g.end = m.end;
        if (slash && !strcmp(slash + 1, "desc")) {
            g.has_desc = 1;
            g.desc = m.data;
            g.desc_size = m.size;
        }
        free(m.path);
    }
    if (rc == 0 && r < 0) {
        rc = -1;
    }
    if (rc == 0 && g.top) {
        rc = fn(s, part, arch, buf, &g, is_db);
    }
    free(g.top);
    free(buf);
    return rc;
}

/* Pool location behind os/<arch>/<file> (a "../../pool/..." symlink). */
static char *pm_location(const char *dir, const char *arch, const char *file)
{
    char *link = pm_cat(dir, "/os/", arch, "/");
    char *full = link ? pm_cat(link, file, "", "") : NULL;
    char *target = NULL;
    char *loc = NULL;
    struct stat st;

    if (full && lstat(full, &st) == 0 && S_ISLNK(st.st_mode) && st.st_size > 0) {
        size_t cap = (size_t)st.st_size + 2;
        target = (char *)malloc(cap);
        if (target) {
            ssize_t n = readlink(full, target, cap);
            if (n > 6 && (size_t)n < cap && !strncmp(target, "../../", 6)) {
                target[n] = '\0';
                if (repolib_bundle_path_valid(target + 6)) {
                    loc = strdup(target + 6);
                }
            }
        }
    }
    free(link);
    free(full);
    free(target);
    return loc;
}

static int pm_group_db(pm_iset_t *s, const char *part, const char *arch, const char *buf,
                       const pm_group_t *g, int is_db)
{
    char *file;
    pm_ipkg_t *ip;
    repolib_segment_t seg;

    if (!g->has_desc) {
        return 0;
    }
    file = pm_desc_filename(buf + g->desc, g->desc_size);
    if (!file) {
        return 0;
    }
    ip = pm_iset_find(s, file);
    if (!ip && is_db) {
        char *loc;

        ip = pm_iset_push(s);
        if (!ip) {
            free(file);
            return -1;
        }
        ip->file = file;
        file = NULL;
        if (pm_desc_parse(&ip->pkg, buf + g->desc, g->desc_size) != PACKLIB_OK) {
            return -1;
        }
        loc = pm_location(s->dir, arch, ip->file);
        if (loc && packlib_package_attr_set(&ip->pkg, REPOLIB_ATTR_LOCATION, loc) != 0) {
            free(loc);
            return -1;
        }
        free(loc);
    }
    free(file);
    if (!ip || repolib_segment_get(&ip->pkg, part, &seg) == REPOLIB_OK) {
        return 0; /* unknown package or a repeated (non-contiguous) group */
    }
    return repolib_segment_add(&ip->pkg, part, g->start, g->end - g->start) == REPOLIB_OK
               ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* stubs for pool versions a pacman database does not list            */
/* ------------------------------------------------------------------ */

static int pm_cmp_cstr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* "<name>-<ver>-<rel>-<arch>.pkg.tar.<ext>" -> arch; caller frees. */
static char *pm_file_arch(const char *file)
{
    const char *ext = strstr(file, ".pkg.tar");
    const char *dash;
    const char *p;

    if (!ext) {
        return NULL;
    }
    for (dash = NULL, p = file; p < ext; p++) {
        if (*p == '-') {
            dash = p;
        }
    }
    if (!dash || dash + 1 >= ext) {
        return NULL;
    }
    return strndup(dash + 1, (size_t)(ext - dash - 1));
}

static int pm_byname_cmp(const void *a, const void *b)
{
    return strcmp(((const pm_byname_t *)a)->name, ((const pm_byname_t *)b)->name);
}

/* 1 when the database lists a newer version of `stub` for its architecture. */
static int pm_superseded(const pm_iset_t *s, const package_t *stub)
{
    pm_byname_t key;
    const pm_byname_t *hit;
    const char *arch = pm_arch(stub);
    size_t lo;
    size_t i;

    if (!s->nnames) {
        return 0;
    }
    key.name = stub->name;
    hit = (const pm_byname_t *)bsearch(&key, s->names, s->nnames, sizeof(*s->names),
                                       pm_byname_cmp);
    if (!hit) {
        return 0;
    }
    lo = (size_t)(hit - s->names);
    while (lo > 0 && !strcmp(s->names[lo - 1].name, stub->name)) {
        lo--;
    }
    for (i = lo; i < s->nnames && !strcmp(s->names[i].name, stub->name); i++) {
        const package_t *cur = &s->v[s->names[i].index].pkg;
        const char *ca = pm_arch(cur);

        if ((!strcmp(ca, arch) || !strcmp(ca, "any") || !strcmp(arch, "any")) &&
            packlib_meta_ver_cmp(&cur->version, &stub->version) > 0) {
            return 1;
        }
    }
    return 0;
}

static int pm_stub_visit(void *ctx, const repolib_storage_item_t *item)
{
    pm_iset_t *s = (pm_iset_t *)ctx;
    pm_ipkg_t *ip;
    package_t stub;
    char *arch;
    char size[32];
    int ok;

    if (item->disabled) {
        return 0;
    }
    if (s->nlocs && bsearch(&item->relpath, s->locs, s->nlocs, sizeof(*s->locs),
                            pm_cmp_cstr)) {
        return 0;
    }
    arch = pm_file_arch(item->file);
    if (!arch) {
        return 0; /* cannot be placed without reading it: let the caller parse it */
    }
    snprintf(size, sizeof(size), "%llu", item->size);
    stub = packlib_package_create(s->parser);
    ok = pm_pkginfo_apply(&stub, "pkgname", item->name) == PACKLIB_OK &&
         pm_pkginfo_apply(&stub, "pkgver", item->version) == PACKLIB_OK &&
         pm_pkginfo_apply(&stub, "arch", arch) == PACKLIB_OK &&
         packlib_package_attr_set(&stub, REPOLIB_ATTR_LOCATION, item->relpath) == 0 &&
         packlib_package_attr_set(&stub, REPOLIB_ATTR_FILE_SIZE, size) == 0;
    free(arch);
    if (!ok) {
        packlib_package_destroy(&stub);
        s->failed = 1;
        return 1;
    }
    /*
     * Only versions hidden behind a newer listed one are stubs. Anything
     * else is new to the metadata: the caller must parse it and render.
     */
    if (!pm_superseded(s, &stub)) {
        packlib_package_destroy(&stub);
        return 0;
    }
    ip = pm_iset_push(s);
    if (!ip) {
        packlib_package_destroy(&stub);
        s->failed = 1;
        return 1;
    }
    packlib_package_destroy(&ip->pkg);
    ip->pkg = stub;
    return 0;
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */

static void pm_list_free(char **v, size_t n);

/* Sorted names of entries of `path` (directories or *.db.tar.gz files). */
static int pm_list(const char *path, int want_dirs, char ***out, size_t *n)
{
    DIR *d = opendir(path);
    struct dirent *e;
    char **v = NULL;
    size_t cap = 0;
    const char *suffix = ".db.tar.gz";

    *out = NULL;
    *n = 0;
    if (!d) {
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        char *full;
        struct stat st;
        size_t len = strlen(e->d_name);
        char *name = NULL;

        if (e->d_name[0] == '.') {
            continue;
        }
        full = pm_cat(path, "/", e->d_name, "");
        if (!full || lstat(full, &st) != 0) {
            free(full);
            continue;
        }
        free(full);
        if (want_dirs && S_ISDIR(st.st_mode)) {
            name = strdup(e->d_name);
        } else if (!want_dirs && S_ISREG(st.st_mode) && len > strlen(suffix) &&
                   !strcmp(e->d_name + len - strlen(suffix), suffix)) {
            name = strndup(e->d_name, len - strlen(suffix));
        } else {
            continue;
        }
        if (name && *n == cap) {
            size_t ncap = cap ? cap * 2 : 8;
            char **grown = (char **)realloc(v, ncap * sizeof(*grown));
            if (!grown) {
                free(name);
                name = NULL;
            } else {
                v = grown;
                cap = ncap;
            }
        }
        if (!name) {
            pm_list_free(v, *n);
            *n = 0;
            closedir(d);
            return -1;
        }
        v[(*n)++] = name;
    }
    closedir(d);
    if (*n) {
        qsort(v, *n, sizeof(*v), pm_cmp_cstr);
    }
    *out = v;
    return 0;
}

static void pm_list_free(char **v, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        free(v[i]);
    }
    free(v);
}

int pm_index(const package_parser_t *parser, const char *dir, repolib_repository_t **out)
{
    pm_iset_t s;
    char *os = NULL;
    char **arches = NULL;
    size_t narches = 0;
    size_t parts = 0;
    size_t i;
    size_t k;
    repolib_repository_t *repo = NULL;
    const char *base;
    int rc = REPOLIB_OK;

    if (!parser || !dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    memset(&s, 0, sizeof(s));
    s.parser = parser;
    s.dir = dir;
    os = pm_cat(dir, "/os", "", "");
    if (!os || pm_list(os, 1, &arches, &narches) != 0) {
        free(os);
        return REPOLIB_ERR_NOMEM;
    }
    for (i = 0; i < narches && rc == REPOLIB_OK; i++) {
        char *adir = pm_cat(os, "/", arches[i], "");
        char **dbs = NULL;
        size_t ndbs = 0;

        if (!adir || pm_list(adir, 0, &dbs, &ndbs) != 0) {
            rc = REPOLIB_ERR_NOMEM;
        }
        for (k = 0; k < ndbs && rc == REPOLIB_OK; k++) {
            char *pdb = pm_cat("os/", arches[i], "/", dbs[k]);
            char *part = pdb ? pm_cat(pdb, ".db.tar.gz", "", "") : NULL;
            char *pfiles = pdb ? pm_cat(pdb, ".files.tar.gz", "", "") : NULL;

            if (!part || !pfiles) {
                rc = REPOLIB_ERR_NOMEM;
            } else if (pm_part_walk(&s, part, arches[i], 1, pm_group_db) != 0 ||
                       pm_part_walk(&s, pfiles, arches[i], 0, pm_group_db) != 0) {
                rc = REPOLIB_ERR_PARSE;
            } else {
                parts++;
            }
            free(pdb);
            free(part);
            free(pfiles);
        }
        pm_list_free(dbs, ndbs);
        free(adir);
    }
    pm_list_free(arches, narches);
    free(os);
    if (rc == REPOLIB_OK && !parts) {
        rc = REPOLIB_ERR_NOT_FOUND;
    }
    if (rc == REPOLIB_OK && s.n) {
        s.locs = (const char **)malloc(s.n * sizeof(*s.locs));
        if (!s.locs) {
            rc = REPOLIB_ERR_NOMEM;
        }
        for (i = 0; s.locs && i < s.n; i++) {
            const char *loc = packlib_package_attr_get(&s.v[i].pkg, REPOLIB_ATTR_LOCATION);
            if (loc) {
                s.locs[s.nlocs++] = loc;
            }
        }
        if (s.nlocs) {
            qsort((void *)s.locs, s.nlocs, sizeof(*s.locs), pm_cmp_cstr);
        }
        s.names = (pm_byname_t *)malloc(s.n * sizeof(*s.names));
        if (!s.names) {
            rc = REPOLIB_ERR_NOMEM;
        }
        for (i = 0; s.names && i < s.n; i++) {
            if (s.v[i].pkg.name) {
                s.names[s.nnames].name = s.v[i].pkg.name;
                s.names[s.nnames++].index = i;
            }
        }
        if (s.nnames) {
            qsort(s.names, s.nnames, sizeof(*s.names), pm_byname_cmp);
        }
    }
    if (rc == REPOLIB_OK) {
        int r = repolib_storage_scan(dir, pm_stub_visit, &s);
        if (s.failed) {
            rc = REPOLIB_ERR_NOMEM;
        } else if (r != 0) {
            rc = REPOLIB_ERR_IO;
        }
    }
    if (rc == REPOLIB_OK) {
        base = strrchr(dir, '/');
        base = base && base[1] ? base + 1 : dir;
        rc = repolib_repository_create(base, &repo);
    }
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
    }
    /* stubs were pushed after the locations were collected: the array is
     * not touched again, it only borrowed strings of indexed packages */
    free((void *)s.locs);
    free(s.names);
    for (i = 0; i < s.n; i++) {
        const char *loc = packlib_package_attr_get(&s.v[i].pkg, REPOLIB_ATTR_LOCATION);

        /* generated group meta-packages (groups/...) are not pool records */
        if (rc == REPOLIB_OK && s.v[i].pkg.name && *s.v[i].pkg.name &&
            !(loc && !strncmp(loc, "groups/", 7))) {
            rc = mc_repo_add_package(repo, &s.v[i].pkg);
        }
        packlib_package_destroy(&s.v[i].pkg);
        free(s.v[i].file);
    }
    free(s.v);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}
