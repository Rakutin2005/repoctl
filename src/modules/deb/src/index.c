#define _GNU_SOURCE
#include "deb.h"
#include "deb_internal.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/package.h"
#include "repolib/index.h"
#include "repolib/repository.h"
#include "repolib/segment.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * repolib_repository_index for deb: rebuild the register from the rendered
 * dists/<dist>/Release + Packages files. No .deb is opened; only the pool
 * files are stat()ed for their mtime (Release "Date" is derived from it).
 */

typedef struct deb_part {
    char *name;      /* dists/<dist>/<comp>/binary-<arch>/Packages[.gz|.xz] */
    char *text;      /* decompressed content */
    size_t len;
} deb_part_t;

typedef struct deb_stanza {
    const char *location;  /* points into a deb_part text copy (owned below) */
    char *loc;             /* owned location */
    size_t part;
    size_t offset;
    size_t length;
} deb_stanza_t;

typedef struct deb_ix {
    deb_part_t *parts;
    size_t nparts;
    size_t cap_parts;
    deb_stanza_t *st;
    size_t nst;
    size_t cap_st;
} deb_ix_t;

static void deb_ix_free(deb_ix_t *x)
{
    size_t i;

    for (i = 0; i < x->nparts; i++) {
        free(x->parts[i].name);
        free(x->parts[i].text);
    }
    for (i = 0; i < x->nst; i++) {
        free(x->st[i].loc);
    }
    free(x->parts);
    free(x->st);
    memset(x, 0, sizeof(*x));
}

static int deb_ix_has_part(const deb_ix_t *x, const char *dir)
{
    size_t i;
    size_t n = strlen(dir);

    for (i = 0; i < x->nparts; i++) {
        if (!strncmp(x->parts[i].name, dir, n) && x->parts[i].name[n] == '/') {
            return 1;
        }
    }
    return 0;
}

/* Load <dir>/Packages (or .gz/.xz) below `root` once. */
static int deb_ix_load(deb_ix_t *x, const char *root, const char *dir)
{
    const char *names[] = { "Packages", "Packages.gz", "Packages.xz" };
    size_t i;

    if (deb_ix_has_part(x, dir)) {
        return REPOLIB_OK;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char *part = NULL;
        char *text = NULL;
        size_t len = 0;
        int rc;

        if (asprintf(&part, "%s/%s", dir, names[i]) < 0) {
            return REPOLIB_ERR_NOMEM;
        }
        rc = mc_part_load(root, part, &text, &len);
        if (rc == PACKLIB_ERR_NOT_FOUND) {
            free(part);
            continue;
        }
        if (rc != PACKLIB_OK) {
            free(part);
            return REPOLIB_ERR_IO;
        }
        if (x->nparts == x->cap_parts) {
            size_t cap = x->cap_parts ? x->cap_parts * 2 : 8;
            deb_part_t *grown = (deb_part_t *)realloc(x->parts, cap * sizeof(*grown));
            if (!grown) {
                free(part);
                free(text);
                return REPOLIB_ERR_NOMEM;
            }
            x->parts = grown;
            x->cap_parts = cap;
        }
        x->parts[x->nparts].name = part;
        x->parts[x->nparts].text = text;
        x->parts[x->nparts].len = len;
        x->nparts++;
        return REPOLIB_OK;
    }
    return REPOLIB_OK;
}

/* Every directory holding a Packages index listed in dists/<dist>/Release. */
static int deb_ix_release(deb_ix_t *x, const char *root, const char *dist)
{
    char *rel = NULL;
    char *text = NULL;
    size_t len = 0;
    const char *p;
    int rc = REPOLIB_OK;

    if (asprintf(&rel, "%s/dists/%s/Release", root, dist) < 0) {
        return REPOLIB_ERR_NOMEM;
    }
    if (mc_read_file(rel, &text, &len) != PACKLIB_OK) {
        free(rel);
        return REPOLIB_OK; /* not a rendered distribution */
    }
    free(rel);
    for (p = text; p && *p && rc == REPOLIB_OK;) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);

        if (l && *p == ' ') {
            /* " <hash> <size> <path>" */
            const char *name = p + l;
            while (name > p && name[-1] != ' ') {
                name--;
            }
            {
                size_t nlen = (size_t)(p + l - name);
                const char *slash = memrchr(name, '/', nlen);
                const char *base = slash ? slash + 1 : name;
                size_t blen = (size_t)(p + l - base);

                if (slash && blen >= 8 && !strncmp(base, "Packages", 8)) {
                    char *dir = NULL;
                    if (asprintf(&dir, "dists/%s/%.*s", dist, (int)(slash - name), name) < 0) {
                        rc = REPOLIB_ERR_NOMEM;
                    } else {
                        rc = deb_ix_load(x, root, dir);
                        free(dir);
                    }
                }
            }
        }
        p = nl ? nl + 1 : NULL;
    }
    free(text);
    return rc;
}

static int deb_ix_push(deb_ix_t *x, size_t part, size_t off, size_t len, const char *loc,
                       size_t loclen)
{
    deb_stanza_t *s;

    if (x->nst == x->cap_st) {
        size_t cap = x->cap_st ? x->cap_st * 2 : 64;
        deb_stanza_t *grown = (deb_stanza_t *)realloc(x->st, cap * sizeof(*grown));
        if (!grown) {
            return REPOLIB_ERR_NOMEM;
        }
        x->st = grown;
        x->cap_st = cap;
    }
    s = &x->st[x->nst];
    s->loc = strndup(loc, loclen);
    if (!s->loc) {
        return REPOLIB_ERR_NOMEM;
    }
    s->location = s->loc;
    s->part = part;
    s->offset = off;
    s->length = len;
    x->nst++;
    return REPOLIB_OK;
}

/* Split every part into stanzas ("...\n\n") and note their Filename. */
static int deb_ix_split(deb_ix_t *x)
{
    size_t i;

    for (i = 0; i < x->nparts; i++) {
        const char *t = x->parts[i].text;
        size_t n = x->parts[i].len;
        size_t pos = 0;

        while (pos < n) {
            size_t start;
            size_t end;
            const char *f;
            const char *stop;

            while (pos < n && t[pos] == '\n') {
                pos++;
            }
            if (pos >= n) {
                break;
            }
            start = pos;
            stop = memmem(t + start, n - start, "\n\n", 2);
            end = stop ? (size_t)(stop - t) + 2 : n;
            pos = end;
            /* Filename field (at line start) */
            f = t + start;
            while (f && f < t + end) {
                if (!strncmp(f, "Filename: ", 10) && (f == t + start || f[-1] == '\n')) {
                    const char *v = f + 10;
                    const char *e = memchr(v, '\n', (size_t)(t + end - v));
                    size_t vl = e ? (size_t)(e - v) : (size_t)(t + end - v);
                    int rc;

                    if (vl >= 7 && !strncmp(v, "groups/", 7)) {
                        break; /* generated group meta-package, not a pool record */
                    }
                    rc = deb_ix_push(x, i, start, end - start, v, vl);
                    if (rc != REPOLIB_OK) {
                        return rc;
                    }
                    break;
                }
                f = memchr(f, '\n', (size_t)(t + end - f));
                f = f ? f + 1 : NULL;
            }
        }
    }
    return REPOLIB_OK;
}

static int deb_st_cmp(const void *a, const void *b)
{
    const deb_stanza_t *x = (const deb_stanza_t *)a;
    const deb_stanza_t *y = (const deb_stanza_t *)b;
    int c = strcmp(x->location, y->location);

    if (c) {
        return c;
    }
    return x->part < y->part ? -1 : x->part > y->part;
}

/* Build one package from stanza group [from, to). */
static int deb_ix_package(const package_parser_t *parser, const char *root, const deb_ix_t *x,
                          size_t from, size_t to, repolib_repository_t *repo)
{
    const deb_stanza_t *s = &x->st[from];
    const char *text = x->parts[s->part].text + s->offset;
    const char *p = text;
    deb_paragraph_t para;
    package_t pkg;
    const char *v;
    size_t k;
    int rc;
    int r;

    memset(&para, 0, sizeof(para));
    r = deb_paragraph_parse(&p, text + s->length, &para);
    if (r <= 0) {
        deb_paragraph_free(&para);
        return REPOLIB_OK; /* unreadable stanza: the package is re-parsed later */
    }
    pkg = packlib_package_create(parser);
    rc = deb_package_from_control(&pkg, &para, NULL, 0);
    if (rc == PACKLIB_OK) {
        /* compact record: the long description stays in the metadata */
        packlib_package_attr_remove(&pkg, "description");
        packlib_package_attr_set(&pkg, REPOLIB_ATTR_LOCATION, s->location);
        if ((v = deb_paragraph_get(&para, "Size")) != NULL) {
            packlib_package_attr_set(&pkg, REPOLIB_ATTR_FILE_SIZE, v);
        }
        if ((v = deb_paragraph_get(&para, "SHA256")) != NULL) {
            packlib_package_attr_set(&pkg, "file.sha256", v);
        }
        if ((v = deb_paragraph_get(&para, "MD5sum")) != NULL) {
            packlib_package_attr_set(&pkg, "deb.md5", v);
        }
        {
            char *path = NULL;
            struct stat st;

            if (asprintf(&path, "%s/%s", root, s->location) >= 0 && stat(path, &st) == 0) {
                char num[32];
                snprintf(num, sizeof(num), "%lld", (long long)st.st_mtime);
                packlib_package_attr_set(&pkg, "file.mtime", num);
            }
            free(path);
        }
        for (k = from; k < to && rc == PACKLIB_OK; k++) {
            if (k > from && x->st[k].part == x->st[k - 1].part) {
                continue; /* duplicate stanza in one part: keep the first */
            }
            rc = repolib_segment_add(&pkg, x->parts[x->st[k].part].name, x->st[k].offset,
                                     x->st[k].length) == REPOLIB_OK
                     ? PACKLIB_OK
                     : PACKLIB_ERR_NOMEM;
        }
        if (rc == PACKLIB_OK) {
            rc = mc_repo_add_package(repo, &pkg) == REPOLIB_OK ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
        }
    } else {
        rc = PACKLIB_OK; /* skip malformed stanza */
    }
    packlib_package_destroy(&pkg);
    deb_paragraph_free(&para);
    return rc == PACKLIB_OK ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

static int deb_cmp_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out)
{
    deb_ix_t x;
    repolib_repository_t *repo = NULL;
    char *dists = NULL;
    DIR *d;
    struct dirent *ent;
    char **names = NULL;
    size_t nnames = 0;
    size_t i;
    const char *base;
    int rc = REPOLIB_OK;

    if (!parser || !dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    memset(&x, 0, sizeof(x));
    if (asprintf(&dists, "%s/dists", dir) < 0) {
        return REPOLIB_ERR_NOMEM;
    }
    d = opendir(dists);
    free(dists);
    if (!d) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    while ((ent = readdir(d)) != NULL) {
        char **grown;

        if (ent->d_name[0] == '.') {
            continue;
        }
        grown = (char **)realloc(names, (nnames + 1) * sizeof(*names));
        if (!grown || !(grown[nnames] = strdup(ent->d_name))) {
            names = grown ? grown : names;
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        names = grown;
        nnames++;
    }
    closedir(d);
    if (nnames) {
        qsort(names, nnames, sizeof(*names), deb_cmp_names);
    }
    for (i = 0; i < nnames && rc == REPOLIB_OK; i++) {
        rc = deb_ix_release(&x, dir, names[i]);
    }
    for (i = 0; i < nnames; i++) {
        free(names[i]);
    }
    free(names);
    if (rc == REPOLIB_OK && !x.nparts) {
        rc = REPOLIB_ERR_NOT_FOUND;
    }
    if (rc == REPOLIB_OK) {
        rc = deb_ix_split(&x);
    }
    if (rc == REPOLIB_OK) {
        base = strrchr(dir, '/');
        base = base && base[1] ? base + 1 : dir;
        rc = repolib_repository_create(base, &repo);
    }
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
        if (x.nst) {
            qsort(x.st, x.nst, sizeof(*x.st), deb_st_cmp);
        }
        for (i = 0; i < x.nst && rc == REPOLIB_OK;) {
            size_t j = i + 1;
            while (j < x.nst && !strcmp(x.st[j].location, x.st[i].location)) {
                j++;
            }
            rc = deb_ix_package(parser, dir, &x, i, j, repo);
            i = j;
        }
    }
    deb_ix_free(&x);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}
