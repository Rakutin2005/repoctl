#define _GNU_SOURCE
#include "rpm_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/metadata/arch.h"
#include "packlib/package.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

char *rpm_range_from_flags(uint32_t flags, const char *evr)
{
    const char *op;
    mc_buf_t b;

    if (!evr || !*evr) {
        return strdup("");
    }
    switch (flags & (RPMSENSE_LESS | RPMSENSE_GREATER | RPMSENSE_EQUAL)) {
    case RPMSENSE_EQUAL: op = "="; break;
    case RPMSENSE_GREATER | RPMSENSE_EQUAL: op = ">="; break;
    case RPMSENSE_LESS | RPMSENSE_EQUAL: op = "<="; break;
    case RPMSENSE_GREATER: op = ">"; break;
    case RPMSENSE_LESS: op = "<"; break;
    default: op = "="; break;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s %s", op, evr);
    return mc_buf_take(&b, NULL);
}

uint32_t rpm_flags_from_range(const char *range, const char **evr)
{
    int op = 0;
    const char *v = "";

    packlib_dependency_range_split(range, &op, &v);
    if (evr) {
        *evr = v;
    }
    if (!v || !*v) {
        return 0;
    }
    switch (op) {
    case 1: return RPMSENSE_EQUAL;
    case 2: return RPMSENSE_GREATER | RPMSENSE_EQUAL;
    case 3: return RPMSENSE_LESS | RPMSENSE_EQUAL;
    case 4: return RPMSENSE_GREATER;
    case 5: return RPMSENSE_LESS;
    default: return RPMSENSE_EQUAL;
    }
}

const char *rpm_pkg_arch(const package_t *pkg)
{
    const char *a = packlib_package_attr_get(pkg, "rpm.arch");

    if (a && *a) {
        return a;
    }
    if (pkg->arch == PACKAGE_ARCH_GENERIC) {
        return "noarch";
    }
    if (pkg->arch == PACKAGE_ARCH_X86) {
        return "i686";
    }
    if (pkg->arch == PACKAGE_ARCH_ARM64) {
        return "aarch64";
    }
    return packlib_arch_str(pkg->arch);
}

char *rpm_canonical_name(const package_t *pkg)
{
    mc_buf_t b;

    if (!pkg || !pkg->name || !*pkg->name) {
        return NULL;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s-%s-%s.%s.rpm", pkg->name,
                  pkg->version.version ? pkg->version.version : "",
                  pkg->version.release ? pkg->version.release : "", rpm_pkg_arch(pkg));
    return mc_buf_take(&b, NULL);
}

static int rpm_attr_num(package_t *pkg, const char *key, unsigned long long v)
{
    mc_buf_t b;
    char *t;
    int rc;

    mc_buf_init(&b);
    mc_buf_printf(&b, "%llu", v);
    t = mc_buf_take(&b, NULL);
    if (!t) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_set(pkg, key, t);
    free(t);
    return rc;
}

static int rpm_attr_str(package_t *pkg, const rpm_hdr_t *h, uint32_t tag, const char *key)
{
    char *v = rpm_hdr_string(h, tag);
    int rc = PACKLIB_OK;

    if (v) {
        rc = packlib_package_attr_set(pkg, key, v);
        free(v);
    }
    return rc;
}

static void rpm_set_text(char **slot, char *value)
{
    free(*slot);
    *slot = value ? value : strdup("");
}

/* Load one relation kind (names + flags + versions) into the package. */
static int rpm_relations(package_t *pkg, const rpm_hdr_t *h, packlib_dep_kind_t kind,
                         uint32_t tname, uint32_t tflags, uint32_t tver)
{
    char **names = NULL;
    char **vers = NULL;
    uint64_t *flags = NULL;
    size_t nn = 0;
    size_t nv = 0;
    size_t nf = 0;
    size_t i;
    int rc = PACKLIB_OK;

    if (rpm_hdr_strings(h, tname, &names, &nn) != PACKLIB_OK) {
        return PACKLIB_OK;
    }
    rpm_hdr_strings(h, tver, &vers, &nv);
    rpm_hdr_ints(h, tflags, &flags, &nf);
    for (i = 0; i < nn && rc == PACKLIB_OK; i++) {
        uint32_t f = i < nf ? (uint32_t)flags[i] : 0;
        const char *v = i < nv ? vers[i] : "";
        char *range = rpm_range_from_flags(f, v);
        unsigned dflags = 0;

        if (!range) {
            rc = PACKLIB_ERR_NOMEM;
            break;
        }
        if (kind == PACKLIB_DEP_REQUIRES && (f & RPMSENSE_PRE_MASK)) {
            dflags |= PACKLIB_DEP_FLAG_PRE;
        }
        if (*names[i]) {
            rc = packlib_package_relation_add(pkg, kind, names[i], range,
                                              PACKAGE_ARCH_UNKNOWN, dflags);
        }
        free(range);
    }
    rpm_strings_free(names, nn);
    rpm_strings_free(vers, nv);
    free(flags);
    return rc;
}

static packlib_content_type_t rpm_mode_type(uint64_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFDIR: return PACKLIB_CONTENT_TYPE_DIR;
    case S_IFLNK: return PACKLIB_CONTENT_TYPE_SYMLINK;
    case S_IFIFO: return PACKLIB_CONTENT_TYPE_FIFO;
    case S_IFCHR:
    case S_IFBLK: return PACKLIB_CONTENT_TYPE_DEVICE;
    default: return PACKLIB_CONTENT_TYPE_FILE;
    }
}

static int rpm_files(package_t *pkg, const rpm_hdr_t *h)
{
    char **base = NULL;
    char **dirs = NULL;
    char **old = NULL;
    char **links = NULL;
    uint64_t *idx = NULL;
    uint64_t *modes = NULL;
    uint64_t *fflags = NULL;
    uint64_t *mtimes = NULL;
    size_t nb = 0, nd = 0, no = 0, nl = 0, ni = 0, nm = 0, nf = 0, nt = 0;
    size_t count;
    size_t i;
    int rc = PACKLIB_OK;

    rpm_hdr_strings(h, RPMTAG_BASENAMES, &base, &nb);
    rpm_hdr_strings(h, RPMTAG_DIRNAMES, &dirs, &nd);
    rpm_hdr_ints(h, RPMTAG_DIRINDEXES, &idx, &ni);
    if (!nb) {
        rpm_hdr_strings(h, RPMTAG_OLDFILENAMES, &old, &no);
    }
    rpm_hdr_strings(h, RPMTAG_FILELINKTOS, &links, &nl);
    rpm_hdr_ints(h, RPMTAG_FILEMODES, &modes, &nm);
    rpm_hdr_ints(h, RPMTAG_FILEFLAGS, &fflags, &nf);
    rpm_hdr_ints(h, RPMTAG_FILEMTIMES, &mtimes, &nt);
    count = nb ? nb : no;
    for (i = 0; i < count && rc == PACKLIB_OK; i++) {
        mc_buf_t b;
        char *path;
        packlib_stat_t st;
        uint64_t mode = i < nm ? modes[i] : (S_IFREG | 0644);

        mc_buf_init(&b);
        if (nb) {
            if (i >= ni || idx[i] >= nd) {
                continue;
            }
            mc_buf_printf(&b, "%s%s", dirs[idx[i]], base[i]);
        } else {
            mc_buf_puts(&b, old[i]);
        }
        path = mc_buf_take(&b, NULL);
        if (!path) {
            rc = PACKLIB_ERR_NOMEM;
            break;
        }
        memset(&st, 0, sizeof(st));
        st.type = rpm_mode_type(mode);
        /* keep the full st_mode: explicit (owned) dirs have S_IFDIR set */
        st.mode = (unsigned)(mode & 0xffff);
        if (!st.mode && st.type == PACKLIB_CONTENT_TYPE_DIR) {
            st.mode = S_IFDIR | 0755;
        }
        st.mtime = i < nt ? (long long)mtimes[i] : 0;
        st.symlink_target = (i < nl && links[i][0]) ? links[i] : NULL;
        if (st.type == PACKLIB_CONTENT_TYPE_SYMLINK && !st.symlink_target) {
            st.symlink_target = (char *)"";
        }
        if (*path && strcmp(path, "/")) {
            /* invalid paths ("..", "//") are skipped, not fatal */
            (void)packlib_package_content_import(pkg, path, &st, NULL, 0);
        }
        if (i < nf && (fflags[i] & RPMFILE_GHOST)) {
            rc = packlib_package_attr_add(pkg, "rpm.ghost", path);
        }
        free(path);
    }
    rpm_strings_free(base, nb);
    rpm_strings_free(dirs, nd);
    rpm_strings_free(old, no);
    rpm_strings_free(links, nl);
    free(idx);
    free(modes);
    free(fflags);
    free(mtimes);
    return rc;
}

static int rpm_changelog(package_t *pkg, const rpm_hdr_t *h)
{
    uint64_t *times = NULL;
    char **names = NULL;
    char **texts = NULL;
    size_t nt = 0, nn = 0, nx = 0;
    size_t i;
    int rc = PACKLIB_OK;

    rpm_hdr_ints(h, RPMTAG_CHANGELOGTIME, &times, &nt);
    rpm_hdr_strings(h, RPMTAG_CHANGELOGNAME, &names, &nn);
    rpm_hdr_strings(h, RPMTAG_CHANGELOGTEXT, &texts, &nx);
    /* stored newest first, like the header: "time\nauthor\ntext" */
    for (i = 0; i < nt && i < nn && i < nx && rc == PACKLIB_OK; i++) {
        mc_buf_t b;
        char *v;

        mc_buf_init(&b);
        mc_buf_printf(&b, "%llu\n%s\n%s", (unsigned long long)times[i], names[i], texts[i]);
        v = mc_buf_take(&b, NULL);
        rc = v ? packlib_package_attr_add(pkg, "rpm.changelog", v) : PACKLIB_ERR_NOMEM;
        free(v);
    }
    free(times);
    rpm_strings_free(names, nn);
    rpm_strings_free(texts, nx);
    return rc;
}

int rpm_fill_package(const rpm_layout_t *layout, package_t *pkg)
{
    const rpm_hdr_t *h = &layout->hdr;
    char *name;
    char *arch;
    char *srpm;
    uint64_t size;
    uint64_t archive;
    int source;
    int rc = PACKLIB_OK;

    name = rpm_hdr_string(h, RPMTAG_NAME);
    if (!name || !*name) {
        free(name);
        return PACKLIB_ERR_PARSE;
    }
    rpm_set_text(&pkg->name, name);
    rpm_set_text(&pkg->version.version, rpm_hdr_string(h, RPMTAG_VERSION));
    rpm_set_text(&pkg->version.release, rpm_hdr_string(h, RPMTAG_RELEASE));
    pkg->version.epoch = rpm_hdr_int(h, RPMTAG_EPOCH, 0);
    rpm_set_text(&pkg->summary, rpm_hdr_string(h, RPMTAG_SUMMARY));
    rpm_set_text(&pkg->license, rpm_hdr_string(h, RPMTAG_LICENSE));
    rpm_set_text(&pkg->vendor, rpm_hdr_string(h, RPMTAG_VENDOR));
    if (!pkg->name || !pkg->version.version || !pkg->version.release || !pkg->summary ||
        !pkg->license || !pkg->vendor) {
        return PACKLIB_ERR_NOMEM;
    }

    srpm = rpm_hdr_string(h, RPMTAG_SOURCERPM);
    source = !srpm || rpm_hdr_has(h, RPMTAG_SOURCEPACKAGE) || layout->source;
    arch = rpm_hdr_string(h, RPMTAG_ARCH);
    if (source) {
        rc = packlib_package_attr_set(pkg, "rpm.arch", "src");
        pkg->arch = PACKAGE_ARCH_GENERIC;
    } else {
        rc = packlib_package_attr_set(pkg, "rpm.arch", arch ? arch : "noarch");
        pkg->arch = packlib_arch_parse(arch ? arch : "noarch");
    }
    if (rc == PACKLIB_OK && srpm) {
        rc = packlib_package_attr_set(pkg, "rpm.sourcerpm", srpm);
    }
    free(srpm);
    free(arch);

    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_DESCRIPTION, "description");
    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_URL, "url");
    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_PACKAGER, "packager");
    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_GROUP, "group");
    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_BUILDHOST, "rpm.buildhost");
    if (rc == PACKLIB_OK) rc = rpm_attr_str(pkg, h, RPMTAG_PAYLOADFORMAT, "rpm.payload.format");
    if (rc == PACKLIB_OK) {
        rc = rpm_attr_str(pkg, h, RPMTAG_PAYLOADCOMPRESSOR, "rpm.payload.compressor");
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_attr_num(pkg, "build.time", rpm_hdr_int(h, RPMTAG_BUILDTIME, 0));
    }
    size = rpm_hdr_int(h, RPMTAG_LONGSIZE, rpm_hdr_int(h, RPMTAG_SIZE, 0));
    if (rc == PACKLIB_OK) rc = rpm_attr_num(pkg, "installed.size", size);
    archive = rpm_hdr_int(&layout->sig, RPMSIGTAG_LONGARCHIVESIZE,
                          rpm_hdr_int(&layout->sig, RPMSIGTAG_PAYLOADSIZE,
                                      rpm_hdr_int(h, RPMTAG_ARCHIVESIZE, 0)));
    if (rc == PACKLIB_OK) rc = rpm_attr_num(pkg, "rpm.archive.size", archive);
    if (rc == PACKLIB_OK) rc = rpm_attr_num(pkg, "rpm.header.start", layout->hdr_start);
    if (rc == PACKLIB_OK) rc = rpm_attr_num(pkg, "rpm.header.end", layout->hdr_end);

    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_PROVIDES, RPMTAG_PROVIDENAME,
                           RPMTAG_PROVIDEFLAGS, RPMTAG_PROVIDEVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_REQUIRES, RPMTAG_REQUIRENAME,
                           RPMTAG_REQUIREFLAGS, RPMTAG_REQUIREVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_CONFLICTS, RPMTAG_CONFLICTNAME,
                           RPMTAG_CONFLICTFLAGS, RPMTAG_CONFLICTVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_OBSOLETES, RPMTAG_OBSOLETENAME,
                           RPMTAG_OBSOLETEFLAGS, RPMTAG_OBSOLETEVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_RECOMMENDS, RPMTAG_RECOMMENDNAME,
                           RPMTAG_RECOMMENDFLAGS, RPMTAG_RECOMMENDVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_SUGGESTS, RPMTAG_SUGGESTNAME,
                           RPMTAG_SUGGESTFLAGS, RPMTAG_SUGGESTVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_SUPPLEMENTS, RPMTAG_SUPPLEMENTNAME,
                           RPMTAG_SUPPLEMENTFLAGS, RPMTAG_SUPPLEMENTVERSION);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_relations(pkg, h, PACKLIB_DEP_ENHANCES, RPMTAG_ENHANCENAME,
                           RPMTAG_ENHANCEFLAGS, RPMTAG_ENHANCEVERSION);
    }
    if (rc == PACKLIB_OK) rc = rpm_files(pkg, h);
    if (rc == PACKLIB_OK) rc = rpm_changelog(pkg, h);
    if (rc == PACKLIB_OK) {
        char *canon = rpm_canonical_name(pkg);
        rc = canon ? packlib_package_attr_set(pkg, "canonical.filename", canon)
                   : PACKLIB_ERR_NOMEM;
        free(canon);
    }
    return rc;
}

int rpm_parse_file(const package_parser_t *parser, const char *path, package_t *pkg)
{
    unsigned char *buf = NULL;
    size_t len = 0;
    rpm_layout_t layout;
    int rc;

    (void)parser;
    rc = rpm_read_headers(path, &buf, &len);
    if (rc == PACKLIB_OK) {
        rc = rpm_layout_parse(buf, len, &layout);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_fill_package(&layout, pkg);
    }
    free(buf);
    if (rc == PACKLIB_OK) {
        rc = mc_pkg_set_file_attrs(pkg, path);
    }
    return rc;
}
