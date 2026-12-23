#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/package.h"
#include "repolib/index.h"
#include "repolib/repository.h"
#include "repolib/segment.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static const char *rpm_attr(const package_t *p, const char *key, const char *def)
{
    const char *v = packlib_package_attr_get(p, key);
    return v ? v : def;
}

static unsigned long long rpm_attr_u64(const package_t *p, const char *key)
{
    const char *v = packlib_package_attr_get(p, key);
    return v ? strtoull(v, NULL, 10) : 0;
}

/* Split "E:V-R" into parts (copies). */
static int rpm_evr_split(const char *evr, char **e, char **v, char **r)
{
    const char *colon = strchr(evr, ':');
    const char *ver = evr;
    const char *dash;

    *e = NULL;
    *v = NULL;
    *r = NULL;
    if (colon) {
        *e = strndup(evr, (size_t)(colon - evr));
        ver = colon + 1;
    } else {
        *e = strdup("0");
    }
    dash = strrchr(ver, '-');
    if (dash) {
        *v = strndup(ver, (size_t)(dash - ver));
        *r = strdup(dash + 1);
    } else {
        *v = strdup(ver);
        *r = strdup("");
    }
    if (!*e || !*v || !*r) {
        free(*e);
        free(*v);
        free(*r);
        return -1;
    }
    return 0;
}

static void rpm_xml_version(mc_buf_t *b, const package_t *p)
{
    mc_buf_printf(b, "<version epoch=\"%llu\" ver=\"", p->version.epoch);
    mc_buf_xml(b, p->version.version);
    mc_buf_puts(b, "\" rel=\"");
    mc_buf_xml(b, p->version.release);
    mc_buf_puts(b, "\"/>\n");
}

static const char *rpm_flag_name(uint32_t flags)
{
    switch (flags & (RPMSENSE_LESS | RPMSENSE_GREATER | RPMSENSE_EQUAL)) {
    case RPMSENSE_EQUAL: return "EQ";
    case RPMSENSE_LESS: return "LT";
    case RPMSENSE_GREATER: return "GT";
    case RPMSENSE_LESS | RPMSENSE_EQUAL: return "LE";
    case RPMSENSE_GREATER | RPMSENSE_EQUAL: return "GE";
    default: return NULL;
    }
}

static int rpm_dep_dup(const package_t *p, size_t upto, const package_dependency_t *d)
{
    size_t i;

    for (i = 0; i < upto; i++) {
        const package_dependency_t *o = &p->deps[i];
        if (o->kind == d->kind && !strcmp(o->name, d->name) &&
            !strcmp(o->version_range ? o->version_range : "",
                    d->version_range ? d->version_range : "")) {
            return 1;
        }
    }
    return 0;
}

/* Like createrepo_c: duplicates collapse into one entry, "pre" if any is. */
static int rpm_dep_any_pre(const package_t *p, size_t from, const package_dependency_t *d)
{
    size_t i;

    for (i = from; i < p->ndeps; i++) {
        const package_dependency_t *o = &p->deps[i];
        if (o->kind == d->kind && !strcmp(o->name, d->name) &&
            !strcmp(o->version_range ? o->version_range : "",
                    d->version_range ? d->version_range : "") &&
            (o->flags & PACKLIB_DEP_FLAG_PRE)) {
            return 1;
        }
    }
    return 0;
}

static void rpm_xml_relations(mc_buf_t *b, const package_t *p, packlib_dep_kind_t kind,
                              const char *tag)
{
    size_t i;
    int opened = 0;

    for (i = 0; i < p->ndeps; i++) {
        const package_dependency_t *d = &p->deps[i];
        const char *evr = NULL;
        uint32_t flags;
        const char *fname;

        if (d->kind != kind || !d->name) {
            continue;
        }
        if (kind == PACKLIB_DEP_REQUIRES && !strncmp(d->name, "rpmlib(", 7)) {
            continue;
        }
        if (rpm_dep_dup(p, i, d)) {
            continue;
        }
        if (!opened) {
            mc_buf_printf(b, "      <rpm:%s>\n", tag);
            opened = 1;
        }
        mc_buf_puts(b, "        <rpm:entry name=\"");
        mc_buf_xml(b, d->name);
        mc_buf_puts(b, "\"");
        flags = rpm_flags_from_range(d->version_range, &evr);
        fname = rpm_flag_name(flags);
        if (fname && evr && *evr) {
            char *e;
            char *v;
            char *r;

            if (rpm_evr_split(evr, &e, &v, &r) == 0) {
                mc_buf_printf(b, " flags=\"%s\" epoch=\"", fname);
                mc_buf_xml(b, e);
                mc_buf_puts(b, "\" ver=\"");
                mc_buf_xml(b, v);
                mc_buf_puts(b, "\"");
                if (*r) {
                    mc_buf_puts(b, " rel=\"");
                    mc_buf_xml(b, r);
                    mc_buf_puts(b, "\"");
                }
                free(e);
                free(v);
                free(r);
            }
        }
        if (kind == PACKLIB_DEP_REQUIRES && rpm_dep_any_pre(p, i, d)) {
            mc_buf_puts(b, " pre=\"1\"");
        }
        mc_buf_puts(b, "/>\n");
    }
    if (opened) {
        mc_buf_printf(b, "      </rpm:%s>\n", tag);
    }
}

/* ------------------------------------------------------------------ */
/* file lists                                                          */
/* ------------------------------------------------------------------ */

typedef struct rpm_files_ctx {
    const package_t *pkg;
    mc_buf_t *b;
    int primary;        /* only the primary subset */
    const char *indent;
} rpm_files_ctx_t;

static int rpm_is_ghost(const package_t *p, const char *path)
{
    size_t i;
    size_t n = packlib_package_attr_count(p, "rpm.ghost");

    for (i = 0; i < n; i++) {
        const char *g = packlib_package_attr_nth(p, "rpm.ghost", i);
        if (g && !strcmp(g, path)) {
            return 1;
        }
    }
    return 0;
}

static int rpm_primary_file(const char *path)
{
    return !strncmp(path, "/etc/", 5) || strstr(path, "bin/") != NULL ||
           !strcmp(path, "/usr/lib/sendmail");
}

static int rpm_file_visit(void *vctx, const char *path, const packlib_stat_t *st, size_t size)
{
    rpm_files_ctx_t *c = (rpm_files_ctx_t *)vctx;
    const char *type = NULL;

    (void)size;
    if (st->type == PACKLIB_CONTENT_TYPE_DIR) {
        if ((st->mode & S_IFMT) != S_IFDIR) {
            return 0; /* implicit parent directory, not owned by the package */
        }
        type = "dir";
    }
    if (c->primary && !rpm_primary_file(path)) {
        return 0;
    }
    if (rpm_is_ghost(c->pkg, path)) {
        type = "ghost";
    }
    mc_buf_printf(c->b, "%s<file", c->indent);
    if (type) {
        mc_buf_printf(c->b, " type=\"%s\"", type);
    }
    mc_buf_puts(c->b, ">");
    mc_buf_xml(c->b, path);
    mc_buf_puts(c->b, "</file>\n");
    return 0;
}

static void rpm_xml_files(mc_buf_t *b, const package_t *p, int primary, const char *indent)
{
    rpm_files_ctx_t c;

    c.pkg = p;
    c.b = b;
    c.primary = primary;
    c.indent = indent;
    packlib_package_content_walk(p, rpm_file_visit, &c);
}

/* ------------------------------------------------------------------ */
/* the three documents                                                 */
/* ------------------------------------------------------------------ */

typedef struct rpm_docs {
    repolib_composer_t *c[RPM_PARTS];
    const char *part[RPM_PARTS];     /* current hrefs below base (reuse source) */
    const package_parser_t *parser;
    const char *base;                /* render.base or NULL */
    unsigned long changelog_limit;
    long long newest;
    int rc;
} rpm_docs_t;

static void rpm_xml_text(mc_buf_t *b, const char *tag, const char *text)
{
    mc_buf_printf(b, "  <%s>", tag);
    mc_buf_xml(b, text);
    mc_buf_printf(b, "</%s>\n", tag);
}

static void rpm_xml_fmt_text(mc_buf_t *b, const char *tag, const char *text)
{
    mc_buf_printf(b, "    <rpm:%s>", tag);
    mc_buf_xml(b, text);
    mc_buf_printf(b, "</rpm:%s>\n", tag);
}

static void rpm_frag_primary(mc_buf_t *b, const package_t *p)
{
    const char *pkgid = rpm_attr(p, "file.sha256", "");
    const char *loc = rpm_attr(p, "location", rpm_attr(p, "file.name", ""));

    mc_buf_puts(b, "<package type=\"rpm\">\n");
    rpm_xml_text(b, "name", p->name);
    rpm_xml_text(b, "arch", rpm_pkg_arch(p));
    mc_buf_puts(b, "  ");
    rpm_xml_version(b, p);
    mc_buf_puts(b, "  <checksum type=\"sha256\" pkgid=\"YES\">");
    mc_buf_xml(b, pkgid);
    mc_buf_puts(b, "</checksum>\n");
    rpm_xml_text(b, "summary", p->summary);
    rpm_xml_text(b, "description", rpm_attr(p, "description", ""));
    rpm_xml_text(b, "packager", rpm_attr(p, "packager", ""));
    rpm_xml_text(b, "url", rpm_attr(p, "url", ""));
    mc_buf_printf(b, "  <time file=\"%lld\" build=\"%llu\"/>\n",
                  (long long)rpm_attr_u64(p, "file.mtime"), rpm_attr_u64(p, "build.time"));
    mc_buf_printf(b, "  <size package=\"%llu\" installed=\"%llu\" archive=\"%llu\"/>\n",
                  rpm_attr_u64(p, "file.size"), rpm_attr_u64(p, "installed.size"),
                  rpm_attr_u64(p, "rpm.archive.size"));
    mc_buf_puts(b, "  <location href=\"");
    mc_buf_xml(b, loc);
    mc_buf_puts(b, "\"/>\n  <format>\n");
    rpm_xml_fmt_text(b, "license", p->license);
    rpm_xml_fmt_text(b, "vendor", p->vendor);
    rpm_xml_fmt_text(b, "group", rpm_attr(p, "group", ""));
    rpm_xml_fmt_text(b, "buildhost", rpm_attr(p, "rpm.buildhost", ""));
    rpm_xml_fmt_text(b, "sourcerpm", rpm_attr(p, "rpm.sourcerpm", ""));
    mc_buf_printf(b, "    <rpm:header-range start=\"%llu\" end=\"%llu\"/>\n",
                  rpm_attr_u64(p, "rpm.header.start"), rpm_attr_u64(p, "rpm.header.end"));
    rpm_xml_relations(b, p, PACKLIB_DEP_PROVIDES, "provides");
    rpm_xml_relations(b, p, PACKLIB_DEP_REQUIRES, "requires");
    rpm_xml_relations(b, p, PACKLIB_DEP_CONFLICTS, "conflicts");
    rpm_xml_relations(b, p, PACKLIB_DEP_OBSOLETES, "obsoletes");
    rpm_xml_relations(b, p, PACKLIB_DEP_SUGGESTS, "suggests");
    rpm_xml_relations(b, p, PACKLIB_DEP_ENHANCES, "enhances");
    rpm_xml_relations(b, p, PACKLIB_DEP_RECOMMENDS, "recommends");
    rpm_xml_relations(b, p, PACKLIB_DEP_SUPPLEMENTS, "supplements");
    rpm_xml_files(b, p, 1, "    ");
    mc_buf_puts(b, "  </format>\n</package>\n");
}

static void rpm_frag_open(mc_buf_t *b, const package_t *p)
{
    mc_buf_puts(b, "<package pkgid=\"");
    mc_buf_xml(b, rpm_attr(p, "file.sha256", ""));
    mc_buf_puts(b, "\" name=\"");
    mc_buf_xml(b, p->name);
    mc_buf_puts(b, "\" arch=\"");
    mc_buf_xml(b, rpm_pkg_arch(p));
    mc_buf_puts(b, "\">\n  ");
    rpm_xml_version(b, p);
}

static void rpm_frag_filelists(mc_buf_t *b, const package_t *p)
{
    rpm_frag_open(b, p);
    rpm_xml_files(b, p, 0, "  ");
    mc_buf_puts(b, "</package>\n");
}

/* other: newest `limit` changelog entries, oldest first */
static void rpm_frag_other(mc_buf_t *b, const package_t *p, unsigned long limit)
{
    size_t nlog = packlib_package_attr_count(p, "rpm.changelog");
    size_t first = nlog < limit ? nlog : limit;
    size_t i;

    rpm_frag_open(b, p);
    for (i = first; i > 0; i--) {
        const char *entry = packlib_package_attr_nth(p, "rpm.changelog", i - 1);
        const char *nl1 = entry ? strchr(entry, '\n') : NULL;
        const char *nl2 = nl1 ? strchr(nl1 + 1, '\n') : NULL;
        char *author;

        if (!nl2) {
            continue;
        }
        author = strndup(nl1 + 1, (size_t)(nl2 - nl1 - 1));
        mc_buf_puts(b, "  <changelog author=\"");
        mc_buf_xml(b, author ? author : "");
        mc_buf_printf(b, "\" date=\"%llu\">", strtoull(entry, NULL, 10));
        mc_buf_xml(b, nl2 + 1);
        mc_buf_puts(b, "</changelog>\n");
        free(author);
    }
    mc_buf_puts(b, "</package>\n");
}

/*
 * Reuse the package's fragment of part `i` from the current document after
 * checking its beacon: the fragment must start with the package's own
 * opening tag (filelists/other: its pkgid) and (primary) name its location.
 */
static int rpm_try_reuse(rpm_docs_t *d, const package_t *p, int i)
{
    repolib_segment_t seg;
    mc_buf_t beacon;
    mc_buf_t needle;
    char *bs;
    char *ns = NULL;
    int ok;

    if (!d->part[i] || repolib_segment_get(p, d->part[i], &seg) != REPOLIB_OK) {
        return 0;
    }
    mc_buf_init(&beacon);
    mc_buf_init(&needle);
    if (i == RPM_PART_PRIMARY) {
        mc_buf_puts(&beacon, "<package type=\"rpm\">\n");
        mc_buf_puts(&needle, "\n  <location href=\"");
        mc_buf_xml(&needle, rpm_attr(p, "location", ""));
        mc_buf_puts(&needle, "\"/>\n");
        ns = mc_buf_take(&needle, NULL);
    } else {
        mc_buf_puts(&beacon, "<package pkgid=\"");
        mc_buf_xml(&beacon, rpm_attr(p, "file.sha256", ""));
        mc_buf_puts(&beacon, "\" name=\"");
        mc_buf_xml(&beacon, p->name);
        mc_buf_puts(&beacon, "\"");
        mc_buf_free(&needle);
    }
    bs = mc_buf_take(&beacon, NULL);
    ok = bs && (i != RPM_PART_PRIMARY || ns) &&
         repolib_composer_reuse(d->c[i], &seg, bs, ns) == REPOLIB_OK;
    free(bs);
    free(ns);
    return ok;
}

static void rpm_put(rpm_docs_t *d, int i, mc_buf_t *b)
{
    if (b->failed || repolib_composer_put(d->c[i], b->data, b->len) != REPOLIB_OK) {
        d->rc = REPOLIB_ERR_NOMEM;
    }
    mc_buf_free(b);
}

static int rpm_doc_visit(void *ctx, const package_t *p)
{
    rpm_docs_t *d = (rpm_docs_t *)ctx;
    int done[RPM_PARTS];
    const package_t *src = p;
    package_t full;
    int owned = 0;
    long long mtime;
    mc_buf_t b;
    int i;

    for (i = 0; i < RPM_PARTS; i++) {
        done[i] = rpm_try_reuse(d, p, i);
    }
    if (!done[0] || !done[1] || !done[2]) {
        /*
         * A package taken from the index carries only what primary.xml says
         * (no full file list, no changelog). When one of its beacons does not
         * hold any more, the package file itself is read.
         */
        if (packlib_package_attr_count(p, "segment") && d->base) {
            const char *loc = rpm_attr(p, "location", "");
            mc_buf_init(&b);
            mc_buf_printf(&b, "%s/%s", d->base, loc);
            full = packlib_package_create(d->parser);
            if (b.failed || !*loc || rpm_parse_file(d->parser, b.data, &full) != PACKLIB_OK ||
                packlib_package_attr_set(&full, "location", loc) != PACKLIB_OK) {
                mc_buf_free(&b);
                packlib_package_destroy(&full);
                d->rc = REPOLIB_ERR_IO;
                return 1;
            }
            mc_buf_free(&b);
            src = &full;
            owned = 1;
        }
        for (i = 0; i < RPM_PARTS && d->rc == REPOLIB_OK; i++) {
            if (done[i]) {
                continue;
            }
            mc_buf_init(&b);
            if (i == RPM_PART_PRIMARY) {
                rpm_frag_primary(&b, src);
            } else if (i == RPM_PART_FILELISTS) {
                rpm_frag_filelists(&b, src);
            } else {
                rpm_frag_other(&b, src, d->changelog_limit);
            }
            rpm_put(d, i, &b);
        }
    }
    mtime = (long long)rpm_attr_u64(src, "file.mtime");
    if (mtime > d->newest) {
        d->newest = mtime;
    }
    if (owned) {
        packlib_package_destroy(&full);
    }
    return d->rc != REPOLIB_OK;
}

typedef struct rpm_meta {
    const char *type;
    char *gz;
    size_t gzlen;
    char *gzsha;
    char *opensha;
    size_t openlen;
    char *href;
} rpm_meta_t;

static int rpm_meta_make(rpm_meta_t *m, const char *type, char *xml, size_t len)
{
    mc_buf_t b;

    memset(m, 0, sizeof(*m));
    m->type = type;
    m->openlen = len;
    m->opensha = mc_digest_hex("sha256", xml, len);
    if (!m->opensha || mc_gzip(xml, len, &m->gz, &m->gzlen) != PACKLIB_OK) {
        return REPOLIB_ERR_NOMEM;
    }
    m->gzsha = mc_digest_hex("sha256", m->gz, m->gzlen);
    if (!m->gzsha) {
        return REPOLIB_ERR_NOMEM;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "repodata/%s-%s.xml.gz", m->gzsha, type);
    m->href = mc_buf_take(&b, NULL);
    return m->href ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

static void rpm_meta_free(rpm_meta_t *m)
{
    free(m->gz);
    free(m->gzsha);
    free(m->opensha);
    free(m->href);
}

/*
 * comps.xml of the "meta" package groups (repository attributes, see
 * mc_groups_load): `dnf groupinstall <id>` / `dnf install @<id>`.
 * *xml stays NULL when the repository has no groups.
 */
static int rpm_comps(const repolib_repository_t *repo, char **xml, size_t *len)
{
    mc_groups_t groups;
    mc_buf_t b;
    size_t i;
    size_t j;
    int rc;

    *xml = NULL;
    *len = 0;
    rc = mc_groups_load(repo, &groups);
    if (rc != PACKLIB_OK) {
        return REPOLIB_ERR_NOMEM;
    }
    if (groups.count == 0) {
        return REPOLIB_OK;
    }
    mc_buf_init(&b);
    mc_buf_puts(&b, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<!DOCTYPE comps PUBLIC \"-//Red Hat, Inc.//DTD Comps info//EN\" "
                    "\"comps.dtd\">\n<comps>\n");
    for (i = 0; i < groups.count; i++) {
        const mc_group_t *g = &groups.items[i];

        mc_buf_puts(&b, "  <group>\n    <id>");
        mc_buf_xml(&b, g->id);
        mc_buf_puts(&b, "</id>\n    <name>");
        mc_buf_xml(&b, g->name);
        mc_buf_puts(&b, "</name>\n    <description>");
        mc_buf_xml(&b, g->description);
        mc_buf_puts(&b, "</description>\n    <default>true</default>\n"
                        "    <uservisible>true</uservisible>\n    <packagelist>\n");
        for (j = 0; j < g->npackages; j++) {
            mc_buf_puts(&b, "      <packagereq type=\"mandatory\">");
            mc_buf_xml(&b, g->packages[j]);
            mc_buf_puts(&b, "</packagereq>\n");
        }
        mc_buf_puts(&b, "    </packagelist>\n  </group>\n");
    }
    mc_buf_puts(&b, "</comps>\n");
    mc_groups_free(&groups);
    *xml = mc_buf_take(&b, len);
    return *xml ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

int rpm_render_bundle(const package_parser_t *parser, const repolib_repository_t *repo,
                      repolib_bundle_t *bundle)
{
    rpm_docs_t d;
    size_t count;
    const char *limit;
    rpm_meta_t meta[RPM_PARTS];
    char *docs[RPM_PARTS];
    size_t lens[RPM_PARTS];
    char *old_href[RPM_PARTS];
    char *old[RPM_PARTS];
    size_t old_len[RPM_PARTS];
    mc_buf_t md;
    char *repomd = NULL;
    size_t repomd_len;
    char *comps = NULL;
    size_t comps_len = 0;
    char *comps_sha = NULL;
    char *comps_href = NULL;
    rpm_meta_t comps_gz;
    int rc = REPOLIB_OK;
    int i;

    memset(&comps_gz, 0, sizeof(comps_gz));
    memset(&d, 0, sizeof(d));
    memset(meta, 0, sizeof(meta));
    memset(docs, 0, sizeof(docs));
    memset(lens, 0, sizeof(lens));
    memset(old, 0, sizeof(old));
    memset(old_len, 0, sizeof(old_len));
    for (i = 0; i < RPM_PARTS; i++) {
        old_href[i] = NULL;
    }
    d.parser = parser;
    d.base = repolib_repository_attr_get(repo, REPOLIB_ATTR_RENDER_BASE);
    if (d.base && !*d.base) {
        d.base = NULL;
    }
    limit = repolib_repository_attr_get(repo, "changelog_limit");
    d.changelog_limit = limit ? strtoul(limit, NULL, 10) : 10;
    count = mc_repo_count(repo);

    /* the documents currently published: source of reusable fragments */
    if (d.base && rpm_repomd_parts(d.base, old_href) == REPOLIB_OK) {
        for (i = 0; i < RPM_PARTS; i++) {
            if (old_href[i] &&
                mc_part_load(d.base, old_href[i], &old[i], &old_len[i]) == PACKLIB_OK) {
                d.part[i] = old_href[i];
            }
        }
    }
    for (i = 0; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        rc = repolib_composer_create(old[i], old_len[i], &d.c[i]);
    }
    if (rc == REPOLIB_OK) {
        mc_buf_t h;

        mc_buf_init(&h);
        mc_buf_printf(&h,
                      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<metadata xmlns=\"http://linux.duke.edu/metadata/common\" "
                      "xmlns:rpm=\"http://linux.duke.edu/metadata/rpm\" packages=\"%zu\">\n",
                      count);
        rpm_put(&d, RPM_PART_PRIMARY, &h);
        mc_buf_init(&h);
        mc_buf_printf(&h,
                      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<filelists xmlns=\"http://linux.duke.edu/metadata/filelists\" "
                      "packages=\"%zu\">\n", count);
        rpm_put(&d, RPM_PART_FILELISTS, &h);
        mc_buf_init(&h);
        mc_buf_printf(&h,
                      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<otherdata xmlns=\"http://linux.duke.edu/metadata/other\" "
                      "packages=\"%zu\">\n", count);
        rpm_put(&d, RPM_PART_OTHER, &h);
        if (d.rc == REPOLIB_OK) {
            mc_repo_each(repo, rpm_doc_visit, &d);
        }
        rc = d.rc;
    }
    if (rc == REPOLIB_OK &&
        (repolib_composer_puts(d.c[RPM_PART_PRIMARY], "</metadata>\n") != REPOLIB_OK ||
         repolib_composer_puts(d.c[RPM_PART_FILELISTS], "</filelists>\n") != REPOLIB_OK ||
         repolib_composer_puts(d.c[RPM_PART_OTHER], "</otherdata>\n") != REPOLIB_OK)) {
        rc = REPOLIB_ERR_NOMEM;
    }
    for (i = 0; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        rc = repolib_composer_take(d.c[i], &docs[i], &lens[i]);
    }
    for (i = 0; i < RPM_PARTS; i++) {
        repolib_composer_destroy(d.c[i]);
        free(old[i]);
        old[i] = NULL;
    }
    rpm_parts_free(old_href);
    for (i = 0; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        rc = rpm_meta_make(&meta[i], i == 0 ? "primary" : (i == 1 ? "filelists" : "other"),
                           docs[i], lens[i]);
    }

    if (rc == REPOLIB_OK) {
        rc = rpm_comps(repo, &comps, &comps_len);
    }
    if (rc == REPOLIB_OK && comps) {
        mc_buf_t h;

        comps_sha = mc_digest_hex("sha256", comps, comps_len);
        mc_buf_init(&h);
        mc_buf_printf(&h, "repodata/%s-comps.xml", comps_sha ? comps_sha : "");
        comps_href = mc_buf_take(&h, NULL);
        rc = comps_sha && comps_href ? rpm_meta_make(&comps_gz, "comps", comps, comps_len)
                                     : REPOLIB_ERR_NOMEM;
    }

    mc_buf_init(&md);
    /* deterministic: revision/timestamps derive from the newest package file */
    mc_buf_printf(&md,
                  "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                  "<repomd xmlns=\"http://linux.duke.edu/metadata/repo\" "
                  "xmlns:rpm=\"http://linux.duke.edu/metadata/rpm\">\n"
                  "  <revision>%lld</revision>\n", d.newest);
    for (i = 0; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        mc_buf_printf(&md,
                      "  <data type=\"%s\">\n"
                      "    <checksum type=\"sha256\">%s</checksum>\n"
                      "    <open-checksum type=\"sha256\">%s</open-checksum>\n"
                      "    <location href=\"%s\"/>\n"
                      "    <timestamp>%lld</timestamp>\n"
                      "    <size>%zu</size>\n"
                      "    <open-size>%zu</open-size>\n"
                      "  </data>\n",
                      meta[i].type, meta[i].gzsha, meta[i].opensha, meta[i].href,
                      d.newest, meta[i].gzlen, meta[i].openlen);
    }
    if (rc == REPOLIB_OK && comps) {
        /* createrepo -g layout: plain "group" plus compressed "group_gz" */
        mc_buf_printf(&md,
                      "  <data type=\"group\">\n"
                      "    <checksum type=\"sha256\">%s</checksum>\n"
                      "    <location href=\"%s\"/>\n"
                      "    <timestamp>%lld</timestamp>\n"
                      "    <size>%zu</size>\n"
                      "  </data>\n"
                      "  <data type=\"group_gz\">\n"
                      "    <checksum type=\"sha256\">%s</checksum>\n"
                      "    <open-checksum type=\"sha256\">%s</open-checksum>\n"
                      "    <location href=\"%s\"/>\n"
                      "    <timestamp>%lld</timestamp>\n"
                      "    <size>%zu</size>\n"
                      "    <open-size>%zu</open-size>\n"
                      "  </data>\n",
                      comps_sha, comps_href, d.newest, comps_len, comps_gz.gzsha,
                      comps_gz.opensha, comps_gz.href, d.newest, comps_gz.gzlen,
                      comps_gz.openlen);
    }
    mc_buf_puts(&md, "</repomd>\n");
    if (rc == REPOLIB_OK) {
        repomd = mc_buf_take(&md, &repomd_len);
        if (!repomd) {
            rc = REPOLIB_ERR_NOMEM;
        }
    } else {
        mc_buf_free(&md);
    }
    for (i = 0; i < RPM_PARTS && rc == REPOLIB_OK; i++) {
        rc = repolib_bundle_add_file_take(bundle, meta[i].href, meta[i].gz, meta[i].gzlen,
                                          0644);
        if (rc == REPOLIB_OK) {
            meta[i].gz = NULL;
        }
    }
    if (rc == REPOLIB_OK && comps) {
        rc = repolib_bundle_add_file_take(bundle, comps_href, comps, comps_len, 0644);
        if (rc == REPOLIB_OK) {
            comps = NULL;
            rc = repolib_bundle_add_file_take(bundle, comps_gz.href, comps_gz.gz,
                                              comps_gz.gzlen, 0644);
        }
        if (rc == REPOLIB_OK) {
            comps_gz.gz = NULL;
        }
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_file_take(bundle, "repodata/repomd.xml", repomd, repomd_len,
                                          0644);
        if (rc == REPOLIB_OK) {
            repomd = NULL;
        }
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_add_prune(bundle, "repodata");
    }
    free(repomd);
    free(comps);
    free(comps_sha);
    free(comps_href);
    rpm_meta_free(&comps_gz);
    for (i = 0; i < RPM_PARTS; i++) {
        free(docs[i]);
        rpm_meta_free(&meta[i]);
    }
    return rc;
}
