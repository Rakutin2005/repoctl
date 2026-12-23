#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "repolib/index.h"
#include "repolib/repository.h"

#include <stdlib.h>
#include <string.h>

/*
 * Incremental metadata: the repository is described by its own rendered
 * repodata. repolib_repository_index() rebuilds the register from
 * repomd.xml + primary.xml (no package file is opened) and records, for
 * every package, the byte ranges ("beacons") of its fragments in the
 * decompressed primary, filelists and other documents.
 */

static const char *rpm_part_type(int i)
{
    return i == RPM_PART_PRIMARY ? "primary" : (i == RPM_PART_FILELISTS ? "filelists" : "other");
}

#define RPM_FRAG_OPEN "<package pkgid=\""

void rpm_parts_free(char *hrefs[RPM_PARTS])
{
    int i;

    for (i = 0; i < RPM_PARTS; i++) {
        free(hrefs[i]);
        hrefs[i] = NULL;
    }
}

/* Text of attribute `name="..."` inside [from, limit). */
static char *rpm_attr_in(const char *from, const char *limit, const char *name)
{
    size_t nl = strlen(name);
    const char *p = from;

    while (p < limit) {
        const char *hit = memmem(p, (size_t)(limit - p), name, nl);
        const char *q;
        const char *end;

        if (!hit) {
            return NULL;
        }
        q = hit + nl;
        if (q + 2 <= limit && q[0] == '=' && q[1] == '"' &&
            (hit == from || hit[-1] == ' ' || hit[-1] == '\t' || hit[-1] == '\n')) {
            q += 2;
            end = memchr(q, '"', (size_t)(limit - q));
            return end ? strndup(q, (size_t)(end - q)) : NULL;
        }
        p = hit + 1;
    }
    return NULL;
}

int rpm_repomd_parts(const char *dir, char *hrefs[RPM_PARTS])
{
    char *path = NULL;
    char *data = NULL;
    size_t size = 0;
    const char *p;
    const char *end;
    mc_buf_t b;
    int rc;
    int i;

    for (i = 0; i < RPM_PARTS; i++) {
        hrefs[i] = NULL;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s/repodata/repomd.xml", dir);
    path = mc_buf_take(&b, NULL);
    if (!path) {
        return REPOLIB_ERR_NOMEM;
    }
    rc = mc_read_file(path, &data, &size);
    free(path);
    if (rc == PACKLIB_ERR_NOT_FOUND) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    if (rc != PACKLIB_OK) {
        return REPOLIB_ERR_IO;
    }
    p = data;
    end = data + size;
    while (p < end) {
        const char *open = memmem(p, (size_t)(end - p), "<data ", 6);
        const char *close;
        const char *gt;
        char *type;

        if (!open) {
            break;
        }
        close = memmem(open, (size_t)(end - open), "</data>", 7);
        gt = memchr(open, '>', (size_t)(end - open));
        if (!close || !gt) {
            break;
        }
        type = rpm_attr_in(open, gt, "type");
        for (i = 0; type && i < RPM_PARTS; i++) {
            if (!strcmp(type, rpm_part_type(i)) && !hrefs[i]) {
                const char *loc = memmem(gt, (size_t)(close - gt), "<location", 9);
                const char *lgt = loc ? memchr(loc, '>', (size_t)(close - loc)) : NULL;
                hrefs[i] = lgt ? rpm_attr_in(loc, lgt, "href") : NULL;
            }
        }
        free(type);
        p = close + 7;
    }
    free(data);
    if (!hrefs[RPM_PART_PRIMARY]) {
        rpm_parts_free(hrefs);
        return REPOLIB_ERR_PARSE;
    }
    for (i = 0; i < RPM_PARTS; i++) {
        /* refuse hrefs that leave the repository */
        if (hrefs[i] && (hrefs[i][0] == '/' || strstr(hrefs[i], ".."))) {
            rpm_parts_free(hrefs);
            return REPOLIB_ERR_PARSE;
        }
    }
    return REPOLIB_OK;
}

static int rpm_seg_cmp(const void *a, const void *b)
{
    return strcmp(((const rpm_seg_entry_t *)a)->pkgid, ((const rpm_seg_entry_t *)b)->pkgid);
}

void rpm_seg_table_free(rpm_seg_table_t *t)
{
    size_t i;

    if (!t) {
        return;
    }
    for (i = 0; i < t->count; i++) {
        free(t->items[i].pkgid);
    }
    free(t->items);
    t->items = NULL;
    t->count = 0;
}

int rpm_seg_table_build(const char *plain, size_t len, rpm_seg_table_t *out)
{
    const char *open = RPM_FRAG_OPEN;
    const size_t olen = sizeof(RPM_FRAG_OPEN) - 1;
    const char *end = plain + len;
    const char *p = plain;
    size_t cap = 0;

    out->items = NULL;
    out->count = 0;
    while (p < end) {
        const char *hit = memmem(p, (size_t)(end - p), open, olen);
        const char *q;
        const char *close;
        unsigned long long stop;

        if (!hit) {
            break;
        }
        if (hit != plain && hit[-1] != '\n') {
            p = hit + olen;
            continue;
        }
        q = memchr(hit + olen, '"', (size_t)(end - hit - (long)olen));
        close = q ? memmem(q, (size_t)(end - q), "</package>", 10) : NULL;
        if (!q || !close) {
            break;
        }
        stop = (unsigned long long)(close - plain) + 10;
        if (stop < len && plain[stop] == '\n') {
            stop++;
        }
        if (out->count == cap) {
            size_t ncap = cap ? cap * 2 : 256;
            rpm_seg_entry_t *grown =
                (rpm_seg_entry_t *)realloc(out->items, ncap * sizeof(*grown));
            if (!grown) {
                rpm_seg_table_free(out);
                return REPOLIB_ERR_NOMEM;
            }
            out->items = grown;
            cap = ncap;
        }
        out->items[out->count].pkgid = strndup(hit + olen, (size_t)(q - hit - (long)olen));
        if (!out->items[out->count].pkgid) {
            rpm_seg_table_free(out);
            return REPOLIB_ERR_NOMEM;
        }
        out->items[out->count].offset = (unsigned long long)(hit - plain);
        out->items[out->count].length = stop - (unsigned long long)(hit - plain);
        out->count++;
        p = plain + stop;
    }
    if (out->count) {
        qsort(out->items, out->count, sizeof(*out->items), rpm_seg_cmp);
    }
    return REPOLIB_OK;
}

const rpm_seg_entry_t *rpm_seg_table_find(const rpm_seg_table_t *t, const char *pkgid)
{
    rpm_seg_entry_t key;

    if (!t || !t->count || !pkgid) {
        return NULL;
    }
    key.pkgid = (char *)(uintptr_t)pkgid;
    return (const rpm_seg_entry_t *)bsearch(&key, t->items, t->count, sizeof(*t->items),
                                            rpm_seg_cmp);
}

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out)
{
    char *hrefs[RPM_PARTS];
    rpm_seg_table_t tables[RPM_PARTS];
    rpm_index_ctx_t ix;
    repolib_repository_t *repo = NULL;
    char *plain = NULL;
    size_t plen = 0;
    const char *base;
    int rc;
    int i;

    if (!parser || !dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rc = rpm_repomd_parts(dir, hrefs);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    memset(tables, 0, sizeof(tables));
    memset(&ix, 0, sizeof(ix));
    /* filelists/other: only fragment boundaries, no XML tree */
    for (i = RPM_PART_FILELISTS; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        if (!hrefs[i]) {
            continue;
        }
        if (mc_part_load(dir, hrefs[i], &plain, &plen) != PACKLIB_OK) {
            continue; /* missing part: packages simply get no beacon for it */
        }
        rc = rpm_seg_table_build(plain, plen, &tables[i]);
        free(plain);
        plain = NULL;
        ix.part[i] = hrefs[i];
        ix.table[i] = &tables[i];
    }
    ix.part[RPM_PART_PRIMARY] = hrefs[RPM_PART_PRIMARY];
    if (rc == REPOLIB_OK) {
        int lr = mc_part_load(dir, hrefs[RPM_PART_PRIMARY], &plain, &plen);
        rc = lr == PACKLIB_OK ? REPOLIB_OK
                              : (lr == PACKLIB_ERR_NOT_FOUND ? REPOLIB_ERR_NOT_FOUND
                                                             : REPOLIB_ERR_PARSE);
    }
    base = strrchr(dir, '/');
    base = base && base[1] ? base + 1 : dir;
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_create(base, &repo);
    }
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
        rc = rpm_primary_parse(parser, plain, plen, &ix, repo);
    }
    free(plain);
    for (i = 0; i < RPM_PARTS; i++) {
        rpm_seg_table_free(&tables[i]);
    }
    rpm_parts_free(hrefs);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}
