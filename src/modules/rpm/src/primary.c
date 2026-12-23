#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/metadata/arch.h"
#include "packlib/package.h"
#include "repolib/repository.h"
#include "repolib/segment.h"

#include <expat.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * primary.xml -> repository object. Element names are matched in their
 * qualified form ("rpm:entry"), which is what every generator emits.
 */

typedef struct rpm_px {
    const package_parser_t *parser;
    repolib_repository_t *repo;
    package_t pkg;
    int in_package;
    packlib_dep_kind_t kind;
    int in_relations;
    char *file_type;
    mc_buf_t text;
    int rc;
    XML_Parser xp;
    const rpm_index_ctx_t *ix;   /* NULL: no segments */
    unsigned long long start;    /* offset of the current <package> */
    const char *plain;
    size_t plen;
} rpm_px_t;

static const char *rpm_px_attr(const XML_Char **atts, const char *name)
{
    size_t i;

    for (i = 0; atts && atts[i]; i += 2) {
        if (!strcmp(atts[i], name)) {
            return atts[i + 1];
        }
    }
    return NULL;
}

static void rpm_px_fail(rpm_px_t *x, int rc)
{
    if (x->rc == REPOLIB_OK) {
        x->rc = rc;
    }
    XML_StopParser(x->xp, XML_FALSE);
}

static void rpm_px_set(rpm_px_t *x, const char *key, const char *value)
{
    if (value && packlib_package_attr_set(&x->pkg, key, value) != PACKLIB_OK) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
    }
}

static int rpm_px_relation_kind(const char *el, packlib_dep_kind_t *kind)
{
    if (!strcmp(el, "rpm:provides")) *kind = PACKLIB_DEP_PROVIDES;
    else if (!strcmp(el, "rpm:requires")) *kind = PACKLIB_DEP_REQUIRES;
    else if (!strcmp(el, "rpm:conflicts")) *kind = PACKLIB_DEP_CONFLICTS;
    else if (!strcmp(el, "rpm:obsoletes")) *kind = PACKLIB_DEP_OBSOLETES;
    else if (!strcmp(el, "rpm:recommends")) *kind = PACKLIB_DEP_RECOMMENDS;
    else if (!strcmp(el, "rpm:suggests")) *kind = PACKLIB_DEP_SUGGESTS;
    else if (!strcmp(el, "rpm:supplements")) *kind = PACKLIB_DEP_SUPPLEMENTS;
    else if (!strcmp(el, "rpm:enhances")) *kind = PACKLIB_DEP_ENHANCES;
    else return 0;
    return 1;
}

static void rpm_px_entry(rpm_px_t *x, const XML_Char **atts)
{
    const char *name = rpm_px_attr(atts, "name");
    const char *flags = rpm_px_attr(atts, "flags");
    const char *epoch = rpm_px_attr(atts, "epoch");
    const char *ver = rpm_px_attr(atts, "ver");
    const char *rel = rpm_px_attr(atts, "rel");
    const char *pre = rpm_px_attr(atts, "pre");
    mc_buf_t b;
    char *range;
    unsigned dflags = 0;

    if (!name || !*name) {
        return;
    }
    mc_buf_init(&b);
    if (flags && ver) {
        const char *op = "=";
        if (!strcmp(flags, "GE")) op = ">=";
        else if (!strcmp(flags, "LE")) op = "<=";
        else if (!strcmp(flags, "GT")) op = ">";
        else if (!strcmp(flags, "LT")) op = "<";
        mc_buf_printf(&b, "%s ", op);
        if (epoch && *epoch && strcmp(epoch, "0")) {
            mc_buf_printf(&b, "%s:", epoch);
        }
        mc_buf_puts(&b, ver);
        if (rel && *rel) {
            mc_buf_printf(&b, "-%s", rel);
        }
    }
    range = mc_buf_take(&b, NULL);
    if (pre && !strcmp(pre, "1")) {
        dflags |= PACKLIB_DEP_FLAG_PRE;
    }
    if (!range || packlib_package_relation_add(&x->pkg, x->kind, name, range,
                                               PACKAGE_ARCH_UNKNOWN, dflags) != PACKLIB_OK) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
    }
    free(range);
}

static void XMLCALL rpm_px_start(void *ud, const XML_Char *el, const XML_Char **atts)
{
    rpm_px_t *x = (rpm_px_t *)ud;

    x->text.len = 0;
    if (x->text.data) {
        x->text.data[0] = '\0';
    }
    if (!strcmp(el, "package")) {
        packlib_package_destroy(&x->pkg);
        x->pkg = packlib_package_create(x->parser);
        x->in_package = 1;
        x->start = (unsigned long long)XML_GetCurrentByteIndex(x->xp);
        return;
    }
    if (!x->in_package) {
        return;
    }
    if (!strcmp(el, "version")) {
        const char *e = rpm_px_attr(atts, "epoch");
        free(x->pkg.version.version);
        free(x->pkg.version.release);
        x->pkg.version.epoch = e ? strtoull(e, NULL, 10) : 0;
        x->pkg.version.version = strdup(rpm_px_attr(atts, "ver") ? rpm_px_attr(atts, "ver") : "");
        x->pkg.version.release = strdup(rpm_px_attr(atts, "rel") ? rpm_px_attr(atts, "rel") : "");
        if (!x->pkg.version.version || !x->pkg.version.release) {
            rpm_px_fail(x, REPOLIB_ERR_NOMEM);
        }
    } else if (!strcmp(el, "time")) {
        rpm_px_set(x, "file.mtime", rpm_px_attr(atts, "file"));
        rpm_px_set(x, "build.time", rpm_px_attr(atts, "build"));
    } else if (!strcmp(el, "size")) {
        rpm_px_set(x, "file.size", rpm_px_attr(atts, "package"));
        rpm_px_set(x, "installed.size", rpm_px_attr(atts, "installed"));
        rpm_px_set(x, "rpm.archive.size", rpm_px_attr(atts, "archive"));
    } else if (!strcmp(el, "location")) {
        const char *href = rpm_px_attr(atts, "href");
        rpm_px_set(x, "location", href);
        rpm_px_set(x, "file.name", href ? mc_basename(href) : NULL);
    } else if (!strcmp(el, "rpm:header-range")) {
        rpm_px_set(x, "rpm.header.start", rpm_px_attr(atts, "start"));
        rpm_px_set(x, "rpm.header.end", rpm_px_attr(atts, "end"));
    } else if (rpm_px_relation_kind(el, &x->kind)) {
        x->in_relations = 1;
    } else if (!strcmp(el, "rpm:entry") && x->in_relations) {
        rpm_px_entry(x, atts);
    } else if (!strcmp(el, "file")) {
        const char *t = rpm_px_attr(atts, "type");
        free(x->file_type);
        x->file_type = strdup(t ? t : "file");
    }
}

static char *rpm_px_take_text(rpm_px_t *x)
{
    return strdup(x->text.data ? x->text.data : "");
}

static void rpm_px_set_field(rpm_px_t *x, char **slot)
{
    char *v = rpm_px_take_text(x);
    if (!v) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
        return;
    }
    free(*slot);
    *slot = v;
}

static void rpm_px_file(rpm_px_t *x)
{
    packlib_stat_t st;
    const char *path = x->text.data ? x->text.data : "";
    int ghost = x->file_type && !strcmp(x->file_type, "ghost");

    if (!*path || !strcmp(path, "/")) {
        return;
    }
    memset(&st, 0, sizeof(st));
    if (x->file_type && !strcmp(x->file_type, "dir")) {
        st.type = PACKLIB_CONTENT_TYPE_DIR;
        st.mode = S_IFDIR | 0755;
    } else {
        st.type = PACKLIB_CONTENT_TYPE_FILE;
        st.mode = S_IFREG | 0644;
    }
    (void)packlib_package_content_import(&x->pkg, path, &st, NULL, 0);
    if (ghost && packlib_package_attr_add(&x->pkg, "rpm.ghost", path) != PACKLIB_OK) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
    }
}

/* Beacons of the package that just ended: its own primary fragment plus the
 * filelists/other fragments with the same pkgid. */
static void rpm_px_segments(rpm_px_t *x)
{
    unsigned long long end = (unsigned long long)XML_GetCurrentByteIndex(x->xp) +
                             (unsigned long long)XML_GetCurrentByteCount(x->xp);
    const char *pkgid = packlib_package_attr_get(&x->pkg, "file.sha256");
    int i;

    if (end < x->plen && x->plain[end] == '\n') {
        end++;
    }
    if (x->ix->part[RPM_PART_PRIMARY] &&
        repolib_segment_add(&x->pkg, x->ix->part[RPM_PART_PRIMARY], x->start,
                            end - x->start) != REPOLIB_OK) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
        return;
    }
    for (i = RPM_PART_FILELISTS; i < RPM_PARTS && pkgid; i++) {
        const rpm_seg_entry_t *e;

        if (!x->ix->part[i] || !x->ix->table[i]) {
            continue;
        }
        e = rpm_seg_table_find(x->ix->table[i], pkgid);
        if (e && repolib_segment_add(&x->pkg, x->ix->part[i], e->offset, e->length) !=
                     REPOLIB_OK) {
            rpm_px_fail(x, REPOLIB_ERR_NOMEM);
            return;
        }
    }
}

static void XMLCALL rpm_px_end(void *ud, const XML_Char *el)
{
    rpm_px_t *x = (rpm_px_t *)ud;
    const char *text = x->text.data ? x->text.data : "";

    if (!x->in_package) {
        return;
    }
    if (!strcmp(el, "package")) {
        x->in_package = 0;
        if (x->ix && x->pkg.name && *x->pkg.name) {
            rpm_px_segments(x);
        }
        if (x->pkg.name && *x->pkg.name) {
            char *canon = rpm_canonical_name(&x->pkg);
            if (canon) {
                rpm_px_set(x, "canonical.filename", canon);
                free(canon);
            }
            if (mc_repo_add_package(x->repo, &x->pkg) != REPOLIB_OK) {
                rpm_px_fail(x, REPOLIB_ERR_NOMEM);
            }
        }
        packlib_package_destroy(&x->pkg);
        x->pkg = packlib_package_create(x->parser);
    } else if (!strcmp(el, "name")) {
        rpm_px_set_field(x, &x->pkg.name);
    } else if (!strcmp(el, "arch")) {
        rpm_px_set(x, "rpm.arch", text);
        x->pkg.arch = !strcmp(text, "src") ? PACKAGE_ARCH_GENERIC : packlib_arch_parse(text);
    } else if (!strcmp(el, "checksum")) {
        rpm_px_set(x, "file.sha256", text);
    } else if (!strcmp(el, "summary")) {
        rpm_px_set_field(x, &x->pkg.summary);
    } else if (!strcmp(el, "description")) {
        rpm_px_set(x, "description", text);
    } else if (!strcmp(el, "packager")) {
        rpm_px_set(x, "packager", text);
    } else if (!strcmp(el, "url")) {
        rpm_px_set(x, "url", text);
    } else if (!strcmp(el, "rpm:license")) {
        rpm_px_set_field(x, &x->pkg.license);
    } else if (!strcmp(el, "rpm:vendor")) {
        rpm_px_set_field(x, &x->pkg.vendor);
    } else if (!strcmp(el, "rpm:group")) {
        rpm_px_set(x, "group", text);
    } else if (!strcmp(el, "rpm:buildhost")) {
        rpm_px_set(x, "rpm.buildhost", text);
    } else if (!strcmp(el, "rpm:sourcerpm")) {
        rpm_px_set(x, "rpm.sourcerpm", text);
    } else if (!strncmp(el, "rpm:", 4) && x->in_relations) {
        packlib_dep_kind_t k;
        if (rpm_px_relation_kind(el, &k)) {
            x->in_relations = 0;
        }
    } else if (!strcmp(el, "file")) {
        rpm_px_file(x);
    }
    x->text.len = 0;
    if (x->text.data) {
        x->text.data[0] = '\0';
    }
}

static void XMLCALL rpm_px_chars(void *ud, const XML_Char *s, int len)
{
    rpm_px_t *x = (rpm_px_t *)ud;

    if (x->in_package && len > 0 && mc_buf_put(&x->text, s, (size_t)len) != 0) {
        rpm_px_fail(x, REPOLIB_ERR_NOMEM);
    }
}

int rpm_primary_parse(const package_parser_t *parser, const char *plain, size_t plen,
                      const rpm_index_ctx_t *ix, repolib_repository_t *repo)
{
    rpm_px_t x;
    size_t off = 0;
    int rc;

    memset(&x, 0, sizeof(x));
    x.parser = parser;
    x.repo = repo;
    x.ix = ix;
    x.plain = plain;
    x.plen = plen;
    x.pkg = packlib_package_create(parser);
    mc_buf_init(&x.text);
    x.xp = XML_ParserCreate("UTF-8");
    if (!x.xp) {
        rc = REPOLIB_ERR_NOMEM;
    } else {
        XML_SetUserData(x.xp, &x);
        XML_SetElementHandler(x.xp, rpm_px_start, rpm_px_end);
        XML_SetCharacterDataHandler(x.xp, rpm_px_chars);
        do {
            size_t chunk = plen - off > (size_t)INT_MAX / 2 ? (size_t)INT_MAX / 2 : plen - off;
            int last = off + chunk == plen;

            if (XML_Parse(x.xp, plain + off, (int)chunk, last) == XML_STATUS_ERROR) {
                if (x.rc == REPOLIB_OK) {
                    x.rc = REPOLIB_ERR_PARSE;
                }
                break;
            }
            off += chunk;
        } while (off < plen);
        rc = x.rc;
        XML_ParserFree(x.xp);
    }
    free(x.file_type);
    mc_buf_free(&x.text);
    packlib_package_destroy(&x.pkg);
    return rc;
}

int rpm_primary_load(const package_parser_t *parser, const char *data, size_t size,
                     repolib_repository_t **out)
{
    repolib_repository_t *repo = NULL;
    char *plain = NULL;
    size_t plen = 0;
    int rc;

    *out = NULL;
    if (mc_decompress(data, size, &plain, &plen) != PACKLIB_OK) {
        return REPOLIB_ERR_PARSE;
    }
    rc = repolib_repository_create("rpm", &repo);
    if (rc == REPOLIB_OK) {
        repolib_repository_set_parser(repo, parser);
        rc = rpm_primary_parse(parser, plain, plen, NULL, repo);
    }
    free(plain);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}
