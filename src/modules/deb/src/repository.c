#define _GNU_SOURCE
#include "deb.h"
#include "deb_internal.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/dependency.h"
#include "packlib/package.h"
#include "repolib/bundle.h"
#include "repolib/index.h"
#include "repolib/registry.h"
#include "repolib/render.h"
#include "repolib/segment.h"
#include "repolib/repository.h"
#include "repolib/repository/file.h"
#include "repolib/repository/mem.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ */
/* Packages stanzas                                                    */
/* ------------------------------------------------------------------ */

static int deb_field_is_index(const char *name, size_t len)
{
    const char *drop[] = { "Filename", "Size", "MD5sum", "SHA1", "SHA256", "SHA512" };
    size_t i;

    for (i = 0; i < sizeof(drop) / sizeof(drop[0]); i++) {
        if (strlen(drop[i]) == len && !strncasecmp(name, drop[i], len)) {
            return 1;
        }
    }
    return 0;
}

/* Copy a control paragraph without index-only fields; ends with '\n'. */
static void deb_put_control(mc_buf_t *b, const char *control)
{
    const char *p = control;
    int skipping = 0;

    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);

        if (len == 0) {
            p = nl ? nl + 1 : NULL;
            continue; /* never emit a blank line inside a stanza */
        }
        if (*p == ' ' || *p == '\t') {
            if (!skipping) {
                mc_buf_put(b, p, len);
                mc_buf_puts(b, "\n");
            }
        } else {
            const char *colon = memchr(p, ':', len);
            skipping = colon && deb_field_is_index(p, (size_t)(colon - p));
            if (!skipping) {
                mc_buf_put(b, p, len);
                mc_buf_puts(b, "\n");
            }
        }
        p = nl ? nl + 1 : NULL;
    }
}

static int deb_put_stanza(mc_buf_t *b, const package_t *pkg)
{
    const char *control = packlib_package_attr_get(pkg, "deb.control");
    const char *location = packlib_package_attr_get(pkg, "location");
    const char *size = packlib_package_attr_get(pkg, "file.size");
    const char *sha256 = packlib_package_attr_get(pkg, "file.sha256");
    const char *md5 = packlib_package_attr_get(pkg, "deb.md5");
    const char *source = packlib_package_attr_get(pkg, "file.source");
    char *md5_own = NULL;

    if (!location || !size || !sha256) {
        return 0; /* not indexable: no file behind it */
    }
    if (control && *control) {
        deb_put_control(b, control);
    } else {
        char *generated = deb_control_generate(pkg);
        if (!generated) {
            return -1;
        }
        deb_put_control(b, generated);
        free(generated);
    }
    if (!md5 && source) {
        md5_own = mc_file_digest_hex("md5", source, NULL);
        md5 = md5_own;
    }
    mc_buf_printf(b, "Filename: %s\nSize: %s\n", location, size);
    if (md5) {
        mc_buf_printf(b, "MD5sum: %s\n", md5);
    }
    mc_buf_printf(b, "SHA256: %s\n\n", sha256);
    free(md5_own);
    return b->failed ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* architecture list                                                    */
/* ------------------------------------------------------------------ */

typedef struct deb_arches {
    char **names;
    size_t count;
    size_t cap;
} deb_arches_t;

static int deb_arches_add(deb_arches_t *a, const char *name, size_t len)
{
    size_t i;
    char *copy;

    if (!len || (len == 3 && !strncmp(name, "all", 3))) {
        return 0;
    }
    for (i = 0; i < a->count; i++) {
        if (strlen(a->names[i]) == len && !strncmp(a->names[i], name, len)) {
            return 0;
        }
    }
    if (a->count == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 8;
        char **grown = (char **)realloc(a->names, cap * sizeof(*grown));
        if (!grown) {
            return -1;
        }
        a->names = grown;
        a->cap = cap;
    }
    copy = strndup(name, len);
    if (!copy) {
        return -1;
    }
    a->names[a->count++] = copy;
    return 0;
}

static void deb_arches_free(deb_arches_t *a)
{
    size_t i;

    for (i = 0; i < a->count; i++) {
        free(a->names[i]);
    }
    free(a->names);
    memset(a, 0, sizeof(*a));
}

static int deb_arches_visit(void *ctx, const package_t *pkg)
{
    const char *n = deb_arch_name(pkg);
    return deb_arches_add((deb_arches_t *)ctx, n, strlen(n));
}

static int deb_cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int deb_arches_collect(const repolib_repository_t *repo, deb_arches_t *a)
{
    const char *conf = repolib_repository_attr_get(repo, "architectures");

    memset(a, 0, sizeof(*a));
    if (conf && *conf) {
        const char *p = conf;
        while (*p) {
            size_t len;
            while (*p && (isspace((unsigned char)*p) || *p == ',')) {
                p++;
            }
            len = 0;
            while (p[len] && !isspace((unsigned char)p[len]) && p[len] != ',') {
                len++;
            }
            if (len && deb_arches_add(a, p, len)) {
                return -1;
            }
            p += len;
        }
    } else if (mc_repo_each(repo, deb_arches_visit, a) != REPOLIB_OK) {
        return -1;
    }
    if (!a->count && deb_arches_add(a, "amd64", 5)) {
        return -1;
    }
    qsort(a->names, a->count, sizeof(*a->names), deb_cmp_str);
    return 0;
}

/* ------------------------------------------------------------------ */
/* bundle                                                              */
/* ------------------------------------------------------------------ */

/*
 * A package can be rendered from its data only when it carries everything a
 * stanza needs: the original control paragraph and the file digests. Packages
 * rebuilt from rendered metadata (repolib_repository_index) do not.
 */
static int deb_renderable(const package_t *pkg)
{
    return packlib_package_attr_get(pkg, "deb.control") &&
           packlib_package_attr_get(pkg, "file.sha256") &&
           packlib_package_attr_get(pkg, "file.size") &&
           (packlib_package_attr_get(pkg, "deb.md5") ||
            packlib_package_attr_get(pkg, "file.source"));
}

static char *deb_join(const char *a, const char *b)
{
    char *out = NULL;

    if (asprintf(&out, "%s/%s", a, b) < 0) {
        return NULL;
    }
    return out;
}

typedef struct deb_pkgs_ctx {
    const package_parser_t *parser;
    repolib_composer_t *c;
    const char *arch;
    const char *base;   /* render.base or NULL */
    const char *part;   /* dists/<dist>/<comp>/binary-<arch>/Packages */
    int rc;
} deb_pkgs_ctx_t;

/* Render one stanza from package data (parsing the pool file if needed). */
static int deb_stanza_fresh(deb_pkgs_ctx_t *c, const package_t *pkg)
{
    const char *location = packlib_package_attr_get(pkg, "location");
    package_t parsed;
    mc_buf_t b;
    int rc = REPOLIB_OK;
    int own = 0;

    if (!deb_renderable(pkg) && c->base && location) {
        char *path = deb_join(c->base, location);

        if (!path) {
            return REPOLIB_ERR_NOMEM;
        }
        parsed = packlib_package_create(c->parser);
        if (deb_parse_file(c->parser, path, &parsed) != PACKLIB_OK) {
            free(path);
            packlib_package_destroy(&parsed);
            return REPOLIB_ERR_IO;
        }
        free(path);
        packlib_package_attr_set(&parsed, "location", location);
        pkg = &parsed;
        own = 1;
    }
    mc_buf_init(&b);
    if (deb_put_stanza(&b, pkg) || b.failed) {
        rc = REPOLIB_ERR_NOMEM;
    } else {
        rc = repolib_composer_put(c->c, b.data, b.len);
    }
    mc_buf_free(&b);
    if (own) {
        packlib_package_destroy(&parsed);
    }
    return rc;
}

static int deb_pkgs_visit(void *ctx, const package_t *pkg)
{
    deb_pkgs_ctx_t *c = (deb_pkgs_ctx_t *)ctx;
    const char *a = deb_arch_name(pkg);
    const char *location = packlib_package_attr_get(pkg, "location");
    repolib_segment_t seg;

    if (strcmp(a, "all") && strcmp(a, c->arch)) {
        return 0;
    }
    if (!location) {
        return 0; /* not indexable: no file behind it */
    }
    if (c->base && repolib_segment_get(pkg, c->part, &seg) == REPOLIB_OK) {
        char *needle = NULL;
        int rc;

        if (asprintf(&needle, "\nFilename: %s\n", location) < 0) {
            c->rc = REPOLIB_ERR_NOMEM;
            return 1;
        }
        rc = repolib_composer_reuse(c->c, &seg, "Package: ", needle);
        free(needle);
        if (rc == REPOLIB_OK) {
            return 0;
        }
        if (rc != REPOLIB_ERR_CONFLICT) {
            c->rc = rc;
            return 1;
        }
    }
    c->rc = deb_stanza_fresh(c, pkg);
    return c->rc != REPOLIB_OK;
}

/* Release "Date": newest package file, so equal input gives equal output. */
typedef struct deb_date_ctx {
    const char *base;
    long long newest;
} deb_date_ctx_t;

static int deb_date_visit(void *ctx, const package_t *pkg)
{
    deb_date_ctx_t *d = (deb_date_ctx_t *)ctx;
    const char *m = packlib_package_attr_get(pkg, "file.mtime");
    const char *location = packlib_package_attr_get(pkg, "location");
    long long t = 0;

    if (!location) {
        return 0;
    }
    if (m) {
        t = strtoll(m, NULL, 10);
    } else if (d->base) {
        char *path = deb_join(d->base, location);
        struct stat st;

        if (path && stat(path, &st) == 0) {
            t = (long long)st.st_mtime;
        }
        free(path);
    }
    if (t > d->newest) {
        d->newest = t;
    }
    return 0;
}

typedef struct deb_index {
    char *rel;      /* path relative to dists/<dist>/ */
    char *md5;
    char *sha256;
    size_t size;
} deb_index_t;

typedef struct deb_indexes {
    deb_index_t *items;
    size_t count;
    size_t cap;
} deb_indexes_t;

static void deb_indexes_free(deb_indexes_t *x)
{
    size_t i;

    for (i = 0; i < x->count; i++) {
        free(x->items[i].rel);
        free(x->items[i].md5);
        free(x->items[i].sha256);
    }
    free(x->items);
    memset(x, 0, sizeof(*x));
}

/* Add file to bundle under dists/<dist>/<rel> and remember its digests. */
static int deb_emit(repolib_bundle_t *bundle, deb_indexes_t *idx, const char *dist,
                    const char *rel, char *data, size_t size)
{
    deb_index_t *it;
    char *path = NULL;
    int rc;

    if (idx->count == idx->cap) {
        size_t cap = idx->cap ? idx->cap * 2 : 16;
        deb_index_t *grown = (deb_index_t *)realloc(idx->items, cap * sizeof(*grown));
        if (!grown) {
            free(data);
            return REPOLIB_ERR_NOMEM;
        }
        idx->items = grown;
        idx->cap = cap;
    }
    it = &idx->items[idx->count];
    memset(it, 0, sizeof(*it));
    it->rel = strdup(rel);
    it->md5 = mc_digest_hex("md5", data, size);
    it->sha256 = mc_digest_hex("sha256", data, size);
    it->size = size;
    if (!it->rel || !it->md5 || !it->sha256 || asprintf(&path, "dists/%s/%s", dist, rel) < 0) {
        free(it->rel);
        free(it->md5);
        free(it->sha256);
        free(data);
        return REPOLIB_ERR_NOMEM;
    }
    idx->count++;
    rc = repolib_bundle_add_file_take(bundle, path, data, size, 0644);
    if (rc != REPOLIB_OK) {
        free(data);
    }
    free(path);
    return rc;
}

static const char *deb_attr(const repolib_repository_t *repo, const char *key,
                            const char *def)
{
    const char *v = repolib_repository_attr_get(repo, key);
    return v && *v ? v : def;
}

static int deb_token_valid(const char *s)
{
    const char *p;

    if (!s || !*s || *s == '.') {
        return 0;
    }
    for (p = s; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr("._-+~", *p)) {
            return 0;
        }
    }
    return 1;
}

/*
 * Meta-package of a "meta" group (repository attributes, mc_groups_load):
 * groups/<id>/<id>_<version>_all.deb depending on the members, listed in
 * every binary-<arch>/Packages -> `apt-get install <id>`. Deterministic
 * bytes (mtime 0, root ownership, empty payload).
 */
static int deb_meta_build(const package_parser_t *parser, const repolib_repository_t *repo,
                          const mc_group_t *g, package_t *out, repolib_bundle_t *bundle)
{
    const char *maint = deb_attr(repo, "maintainer", "repoctl <root@localhost>");
    char *bytes = NULL;
    size_t len = 0;
    char *evr = NULL;
    char *loc = NULL;
    char *num = NULL;
    char *md5 = NULL;
    char *sha = NULL;
    char *control = NULL;
    size_t i;
    int rc;

    *out = packlib_package_create(parser);
    out->name = strdup(g->id);
    out->summary = strdup(g->name);
    out->arch = PACKAGE_ARCH_GENERIC;
    rc = out->name && out->summary ? mc_ver_parse(g->version, &out->version)
                                   : PACKLIB_ERR_NOMEM;
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "deb.arch", "all");
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "maintainer", maint);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "section", "metapackages");
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "priority", "optional");
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "build.time", "0");
    if (rc == PACKLIB_OK && *g->description) {
        rc = packlib_package_attr_set(out, "description", g->description);
    }
    for (i = 0; i < g->npackages && rc == PACKLIB_OK; i++) {
        rc = packlib_package_relation_add(out, PACKLIB_DEP_REQUIRES, g->packages[i], "",
                                          PACKAGE_ARCH_UNKNOWN, 0);
    }
    if (rc == PACKLIB_OK) {
        rc = deb_build(out, &bytes, &len);
    }
    if (rc == PACKLIB_OK) {
        evr = mc_evr(&out->version);
        md5 = mc_digest_hex("md5", bytes, len);
        sha = mc_digest_hex("sha256", bytes, len);
        control = deb_control_generate(out);
        if (!evr || !md5 || !sha || !control ||
            asprintf(&loc, "groups/%s/%s_%s_all.deb", g->id, g->id,
                     strchr(evr, ':') ? strchr(evr, ':') + 1 : evr) < 0 ||
            asprintf(&num, "%zu", len) < 0) {
            rc = PACKLIB_ERR_NOMEM;
        }
    }
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "location", loc);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.size", num);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "file.sha256", sha);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "deb.md5", md5);
    if (rc == PACKLIB_OK) rc = packlib_package_attr_set(out, "deb.control", control);
    if (rc == PACKLIB_OK) {
        rc = repolib_bundle_add_file_take(bundle, loc, bytes, len, 0644) == REPOLIB_OK
                 ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
        if (rc == PACKLIB_OK) {
            bytes = NULL;
        }
    }
    free(bytes);
    free(evr);
    free(loc);
    free(num);
    free(md5);
    free(sha);
    free(control);
    return rc;
}

static int deb_metas_build(const package_parser_t *parser, const repolib_repository_t *repo,
                           package_t **metas, size_t *nmeta, repolib_bundle_t *bundle)
{
    mc_groups_t groups;
    size_t i;
    int rc = REPOLIB_OK;

    *metas = NULL;
    *nmeta = 0;
    if (mc_groups_load(repo, &groups) != PACKLIB_OK) {
        return REPOLIB_ERR_NOMEM;
    }
    if (groups.count) {
        *metas = (package_t *)calloc(groups.count, sizeof(**metas));
        rc = *metas ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
    }
    for (i = 0; i < groups.count && rc == REPOLIB_OK; i++) {
        repolib_package_record_t *rec = NULL;

        /* a real package of that name wins over the generated one */
        if (repolib_repository_record_find(repo, groups.items[i].id, &rec) == REPOLIB_OK &&
            rec) {
            continue;
        }
        rc = deb_meta_build(parser, repo, &groups.items[i], &(*metas)[*nmeta], bundle) ==
                     PACKLIB_OK
                 ? REPOLIB_OK : REPOLIB_ERR_IO;
        (*nmeta)++;
    }
    mc_groups_free(&groups);
    return rc;
}

int deb_render_bundle(const package_parser_t *parser,
                      const repolib_repository_t *repository,
                      repolib_bundle_t *bundle)
{
    const char *dist = deb_attr(repository, "distribution", "stable");
    const char *comp = deb_attr(repository, "component", "main");
    const char *origin = deb_attr(repository, "origin", NULL);
    const char *label = deb_attr(repository, "label", NULL);
    const char *descr = deb_attr(repository, "description", NULL);
    deb_arches_t arches;
    deb_indexes_t idx;
    package_t *metas = NULL;
    size_t nmeta = 0;
    mc_buf_t rel;
    char *date;
    char *path = NULL;
    size_t i;
    int rc = REPOLIB_OK;

    const char *base = deb_attr(repository, REPOLIB_ATTR_RENDER_BASE, NULL);
    deb_date_ctx_t when;

    if (!deb_token_valid(dist) || !deb_token_valid(comp)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (deb_arches_collect(repository, &arches)) {
        deb_arches_free(&arches);
        return REPOLIB_ERR_NOMEM;
    }
    memset(&idx, 0, sizeof(idx));
    rc = deb_metas_build(parser, repository, &metas, &nmeta, bundle);
    for (i = 0; i < arches.count && rc == REPOLIB_OK; i++) {
        deb_pkgs_ctx_t c;
        char *text;
        size_t len = 0;
        char *part = NULL;
        char *old = NULL;
        size_t oldlen = 0;
        char *gz = NULL;
        size_t gzlen = 0;
        char *relpath = NULL;

        if (!deb_token_valid(arches.names[i])) {
            rc = REPOLIB_ERR_INVALID_ARG;
            break;
        }
        if (asprintf(&part, "dists/%s/%s/binary-%s/Packages", dist, comp,
                     arches.names[i]) < 0) {
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        if (base && mc_part_load(base, part, &old, &oldlen) != PACKLIB_OK) {
            old = NULL;
            oldlen = 0;
        }
        memset(&c, 0, sizeof(c));
        c.parser = parser;
        c.arch = arches.names[i];
        c.base = base;
        c.part = part;
        c.rc = repolib_composer_create(old, oldlen, &c.c);
        if (c.rc == REPOLIB_OK) {
            mc_repo_each(repository, deb_pkgs_visit, &c);
        }
        for (size_t k = 0; k < nmeta && c.rc == REPOLIB_OK; k++) {
            c.rc = deb_stanza_fresh(&c, &metas[k]); /* Architecture: all */
        }
        if (c.rc == REPOLIB_OK) {
            c.rc = repolib_composer_take(c.c, &text, &len);
        } else {
            text = NULL;
        }
        repolib_composer_destroy(c.c);
        free(old);
        old = NULL;
        free(part);
        part = NULL;
        if (c.rc != REPOLIB_OK || !text) {
            free(text);
            rc = c.rc != REPOLIB_OK ? c.rc : REPOLIB_ERR_NOMEM;
            break;
        }
        if (mc_gzip(text, len, &gz, &gzlen) != PACKLIB_OK) {
            free(text);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        if (asprintf(&relpath, "%s/binary-%s/Packages", comp, arches.names[i]) < 0) {
            free(text);
            free(gz);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        rc = deb_emit(bundle, &idx, dist, relpath, text, len);
        free(relpath);
        relpath = NULL;
        if (rc == REPOLIB_OK && asprintf(&relpath, "%s/binary-%s/Packages.gz", comp,
                                         arches.names[i]) >= 0) {
            rc = deb_emit(bundle, &idx, dist, relpath, gz, gzlen);
        } else {
            free(gz);
            if (rc == REPOLIB_OK) {
                rc = REPOLIB_ERR_NOMEM;
            }
        }
        free(relpath);
        relpath = NULL;
        if (rc == REPOLIB_OK) {
            mc_buf_t r;
            char *rtext;
            size_t rlen = 0;

            mc_buf_init(&r);
            mc_buf_printf(&r, "Archive: %s\n", dist);
            if (origin) {
                mc_buf_printf(&r, "Origin: %s\n", origin);
            }
            if (label) {
                mc_buf_printf(&r, "Label: %s\n", label);
            }
            mc_buf_printf(&r, "Component: %s\nArchitecture: %s\n", comp, arches.names[i]);
            rtext = mc_buf_take(&r, &rlen);
            if (!rtext || asprintf(&relpath, "%s/binary-%s/Release", comp,
                                   arches.names[i]) < 0) {
                free(rtext);
                rc = REPOLIB_ERR_NOMEM;
            } else {
                rc = deb_emit(bundle, &idx, dist, relpath, rtext, rlen);
                free(relpath);
            }
        }
    }

    if (rc == REPOLIB_OK) {
        mc_buf_init(&rel);
        if (origin) {
            mc_buf_printf(&rel, "Origin: %s\n", origin);
        }
        if (label) {
            mc_buf_printf(&rel, "Label: %s\n", label);
        }
        mc_buf_printf(&rel, "Suite: %s\nCodename: %s\n", dist, dist);
        when.base = base;
        when.newest = 0;
        mc_repo_each(repository, deb_date_visit, &when);
        date = mc_rfc2822(when.newest);
        mc_buf_printf(&rel, "Date: %s\n", date ? date : "");
        free(date);
        mc_buf_puts(&rel, "Architectures:");
        for (i = 0; i < arches.count; i++) {
            mc_buf_printf(&rel, " %s", arches.names[i]);
        }
        mc_buf_printf(&rel, "\nComponents: %s\n", comp);
        if (descr) {
            mc_buf_printf(&rel, "Description: %s\n", descr);
        }
        mc_buf_puts(&rel, "MD5Sum:\n");
        for (i = 0; i < idx.count; i++) {
            mc_buf_printf(&rel, " %s %16zu %s\n", idx.items[i].md5, idx.items[i].size,
                          idx.items[i].rel);
        }
        mc_buf_puts(&rel, "SHA256:\n");
        for (i = 0; i < idx.count; i++) {
            mc_buf_printf(&rel, " %s %16zu %s\n", idx.items[i].sha256, idx.items[i].size,
                          idx.items[i].rel);
        }
        if (rel.failed || asprintf(&path, "dists/%s/Release", dist) < 0) {
            mc_buf_free(&rel);
            rc = REPOLIB_ERR_NOMEM;
        } else {
            size_t len = 0;
            char *text = mc_buf_take(&rel, &len);

            rc = text ? repolib_bundle_add_file_take(bundle, path, text, len, 0644)
                      : REPOLIB_ERR_NOMEM;
            if (rc != REPOLIB_OK) {
                free(text);
            }
            free(path);
            path = NULL;
        }
    }
    if (rc == REPOLIB_OK && asprintf(&path, "dists/%s", dist) >= 0) {
        rc = repolib_bundle_add_prune(bundle, path);
        free(path);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, "groups");
    }
    for (i = 0; i < nmeta; i++) {
        packlib_package_destroy(&metas[i]);
    }
    free(metas);
    deb_indexes_free(&idx);
    deb_arches_free(&arches);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Packages index -> repository                                         */
/* ------------------------------------------------------------------ */

static int deb_index_parse(const package_parser_t *parser, const char *text, size_t len,
                           repolib_repository_t *repo)
{
    const char *p = text;
    const char *end = text + len;

    while (p < end) {
        const char *start = p;
        deb_paragraph_t para;
        package_t pkg;
        const char *v;
        int r = deb_paragraph_parse(&p, end, &para);
        int rc;

        if (r == 0) {
            break;
        }
        if (r < 0) {
            return REPOLIB_ERR_PARSE;
        }
        pkg = packlib_package_create(parser);
        rc = deb_package_from_control(&pkg, &para, start, (size_t)(p - start));
        if (rc == PACKLIB_OK) {
            if ((v = deb_paragraph_get(&para, "Filename")) != NULL) {
                packlib_package_attr_set(&pkg, "location", v);
            }
            if ((v = deb_paragraph_get(&para, "Size")) != NULL) {
                packlib_package_attr_set(&pkg, "file.size", v);
            }
            if ((v = deb_paragraph_get(&para, "SHA256")) != NULL) {
                packlib_package_attr_set(&pkg, "file.sha256", v);
            }
            if ((v = deb_paragraph_get(&para, "MD5sum")) != NULL) {
                packlib_package_attr_set(&pkg, "deb.md5", v);
            }
            rc = mc_repo_add_package(repo, &pkg);
        }
        packlib_package_destroy(&pkg);
        deb_paragraph_free(&para);
        if (rc != PACKLIB_OK) {
            return rc == PACKLIB_ERR_NOMEM ? REPOLIB_ERR_NOMEM : REPOLIB_ERR_PARSE;
        }
    }
    return REPOLIB_OK;
}

/* ------------------------------------------------------------------ */
/* exported repolib entry points                                        */
/* ------------------------------------------------------------------ */

int repolib_repository_fload(const package_parser_t *parser, const char *path,
                             repolib_repository_t **out)
{
    return mc_repo_load_dir(parser, path, deb_parse_file, out);
}

int repolib_repository_fflush(const package_parser_t *parser,
                              repolib_repository_t *repository, const char *path)
{
    return mc_repo_fflush(parser, repository, path, deb_render_bundle);
}

int repolib_repository_mload(const package_parser_t *parser, const char *data, size_t size,
                             repolib_repository_t **out)
{
    repolib_repository_t *repo = NULL;
    char *plain = NULL;
    size_t plain_len = 0;
    int rc;

    if (!data || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (mc_decompress(data, size, &plain, &plain_len) != PACKLIB_OK) {
        return REPOLIB_ERR_PARSE;
    }
    rc = repolib_repository_create("deb", &repo);
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
        rc = deb_index_parse(parser, plain, plain_len, repo);
    }
    free(plain);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}

int repolib_repository_mflush(const package_parser_t *parser,
                              repolib_repository_t *repository, size_t *size, char **data)
{
    return mc_repo_render(parser, repository, NULL, deb_render_bundle, size, data);
}

int repolib_repository_render(const package_parser_t *parser,
                              const repolib_repository_t *repository,
                              const char *target, size_t *size, char **data)
{
    return mc_repo_render(parser, repository, target, deb_render_bundle, size, data);
}

int repolib_registry_render(const package_parser_t *parser,
                            const repolib_repository_t *repository,
                            const char *target, size_t *size, char **data)
{
    (void)parser;
    return mc_render_registry(repository, target, size, data);
}

int repolib_graph_render(const package_parser_t *parser,
                         const repolib_dependency_graph_t *graph,
                         const char *target, size_t *size, char **data)
{
    (void)parser;
    return mc_render_graph(graph, target, size, data);
}

int repolib_summary_render(const package_parser_t *parser,
                           const repolib_summary_t *summary,
                           const char *target, size_t *size, char **data)
{
    (void)parser;
    return mc_render_summary(summary, target, size, data);
}
