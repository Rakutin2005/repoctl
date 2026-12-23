#define _GNU_SOURCE
#include "pm.h"
#include "pacman.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/content/tree.h"
#include "packlib/dependency.h"
#include "packlib/metadata/arch.h"
#include "packlib/metadata/version.h"
#include "packlib/package.h"

#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <stdint.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int pm_set_text(char **slot, const char *value)
{
    char *copy = strdup(value ? value : "");

    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    free(*slot);
    *slot = copy;
    return PACKLIB_OK;
}

const char *pm_arch(const package_t *pkg)
{
    const char *a = packlib_package_attr_get(pkg, "pacman.arch");

    if (a && *a) {
        return a;
    }
    if (pkg->arch == PACKAGE_ARCH_GENERIC) {
        return "any";
    }
    /* attribute dropped by a caller: Arch Linux / Arch Linux ARM names */
    switch (pkg->arch) {
    case PACKAGE_ARCH_UNKNOWN: return "any";
    case PACKAGE_ARCH_X86: return "i686";
    case PACKAGE_ARCH_X86_64: return "x86_64";
    case PACKAGE_ARCH_ARM: return "armv7h";
    case PACKAGE_ARCH_ARM64: return "aarch64";
    case PACKAGE_ARCH_PPC64: return "powerpc64";
    case PACKAGE_ARCH_PPC64LE: return "powerpc64le";
    case PACKAGE_ARCH_RISCV64: return "riscv64";
    default: return packlib_arch_str(pkg->arch);
    }
}

int pm_relation_add(package_t *pkg, int kind, const char *text)
{
    const char *p;
    char *name;
    char *range = NULL;
    size_t nlen;
    int rc;

    if (!text) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    while (*text == ' ' || *text == '\t') {
        text++;
    }
    if (!*text) {
        return PACKLIB_OK;
    }
    p = text + strcspn(text, "<>=");
    nlen = (size_t)(p - text);
    while (nlen && (text[nlen - 1] == ' ' || text[nlen - 1] == '\t')) {
        nlen--;
    }
    if (!nlen) {
        return PACKLIB_ERR_PARSE;
    }
    name = strndup(text, nlen);
    if (!name) {
        return PACKLIB_ERR_NOMEM;
    }
    if (*p) {
        size_t oplen = (p[1] == '=') ? 2 : 1;
        const char *ver = p + oplen;
        size_t vlen;

        while (*ver == ' ') {
            ver++;
        }
        vlen = strcspn(ver, " \t");
        range = (char *)malloc(oplen + 1 + vlen + 1);
        if (!range) {
            free(name);
            return PACKLIB_ERR_NOMEM;
        }
        memcpy(range, p, oplen);
        range[oplen] = ' ';
        memcpy(range + oplen + 1, ver, vlen);
        range[oplen + 1 + vlen] = '\0';
    }
    rc = packlib_package_relation_add(pkg, (packlib_dep_kind_t)kind, name,
                                      range ? range : "", PACKAGE_ARCH_UNKNOWN, 0);
    free(name);
    free(range);
    return rc;
}

char *pm_relation_text(const package_dependency_t *dep)
{
    mc_buf_t b;
    int op = 0;
    const char *ver = "";
    const char *ops[] = { "", "=", ">=", "<=", ">", "<" };

    mc_buf_init(&b);
    mc_buf_puts(&b, dep->name ? dep->name : "");
    packlib_dependency_range_split(dep->version_range, &op, &ver);
    if (op > 0 && op <= 5 && ver && *ver) {
        mc_buf_printf(&b, "%s%s", ops[op], ver);
    }
    return mc_buf_take(&b, NULL);
}

int pm_read_member(struct archive *a, char **data, size_t *size)
{
    mc_buf_t b;
    char *chunk = (char *)malloc(65536);

    *data = NULL;
    *size = 0;
    if (!chunk) {
        return PACKLIB_ERR_NOMEM;
    }
    mc_buf_init(&b);
    for (;;) {
        la_ssize_t n = archive_read_data(a, chunk, 65536);
        if (n < 0) {
            free(chunk);
            mc_buf_free(&b);
            return PACKLIB_ERR_PARSE;
        }
        if (n == 0) {
            break;
        }
        if (b.len + (size_t)n > PM_META_MAX) {
            free(chunk);
            mc_buf_free(&b);
            return PACKLIB_ERR_PARSE;
        }
        if (mc_buf_put(&b, chunk, (size_t)n)) {
            free(chunk);
            mc_buf_free(&b);
            return PACKLIB_ERR_NOMEM;
        }
    }
    free(chunk);
    *data = mc_buf_take(&b, size);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

/* Strip the ": description" part of an optdepend. */
static char *pm_optdep_name(const char *value)
{
    const char *colon = strstr(value, ": ");
    size_t len = colon ? (size_t)(colon - value) : strlen(value);

    if (!colon && len && value[len - 1] == ':') {
        len--;
    }
    return strndup(value, len);
}

int pm_pkginfo_apply(package_t *pkg, const char *key, const char *value)
{
    int rc = PACKLIB_OK;

    if (!strcmp(key, "pkgname")) {
        rc = pm_set_text(&pkg->name, value);
    } else if (!strcmp(key, "pkgbase")) {
        rc = packlib_package_attr_set(pkg, "pacman.base", value);
    } else if (!strcmp(key, "pkgver")) {
        rc = packlib_meta_ver_parse(value, &pkg->version);
    } else if (!strcmp(key, "pkgdesc")) {
        rc = pm_set_text(&pkg->summary, value);
        if (rc == PACKLIB_OK) {
            rc = packlib_package_attr_set(pkg, "description", value);
        }
    } else if (!strcmp(key, "url")) {
        rc = packlib_package_attr_set(pkg, "url", value);
    } else if (!strcmp(key, "builddate")) {
        rc = packlib_package_attr_set(pkg, "build.time", value);
    } else if (!strcmp(key, "packager")) {
        rc = packlib_package_attr_set(pkg, "packager", value);
        if (rc == PACKLIB_OK) {
            rc = pm_set_text(&pkg->vendor, value);
        }
    } else if (!strcmp(key, "size")) {
        rc = packlib_package_attr_set(pkg, "installed.size", value);
    } else if (!strcmp(key, "arch")) {
        pkg->arch = packlib_arch_parse(value);
        if (pkg->arch == PACKAGE_ARCH_UNKNOWN && !strcmp(value, "any")) {
            pkg->arch = PACKAGE_ARCH_GENERIC;
        }
        rc = packlib_package_attr_set(pkg, "pacman.arch", value);
    } else if (!strcmp(key, "license")) {
        if (!pkg->license || !*pkg->license) {
            rc = pm_set_text(&pkg->license, value);
        } else {
            mc_buf_t b;
            char *joined;

            mc_buf_init(&b);
            mc_buf_printf(&b, "%s AND %s", pkg->license, value);
            joined = mc_buf_take(&b, NULL);
            if (!joined) {
                return PACKLIB_ERR_NOMEM;
            }
            free(pkg->license);
            pkg->license = joined;
        }
        if (rc == PACKLIB_OK) {
            rc = packlib_package_attr_add(pkg, "pacman.license", value);
        }
    } else if (!strcmp(key, "group")) {
        rc = packlib_package_attr_add(pkg, "pacman.group", value);
    } else if (!strcmp(key, "depend")) {
        rc = pm_relation_add(pkg, PACKLIB_DEP_REQUIRES, value);
    } else if (!strcmp(key, "optdepend")) {
        char *name = pm_optdep_name(value);
        if (!name) {
            return PACKLIB_ERR_NOMEM;
        }
        rc = pm_relation_add(pkg, PACKLIB_DEP_OPTIONAL, name);
        free(name);
        if (rc == PACKLIB_OK) {
            rc = packlib_package_attr_add(pkg, "pacman.optdepend", value);
        }
    } else if (!strcmp(key, "makedepend") || !strcmp(key, "checkdepend")) {
        rc = pm_relation_add(pkg, PACKLIB_DEP_BUILD_REQUIRES, value);
        if (rc == PACKLIB_OK) {
            rc = packlib_package_attr_add(pkg, !strcmp(key, "makedepend")
                                                   ? "pacman.makedepend"
                                                   : "pacman.checkdepend",
                                          value);
        }
    } else if (!strcmp(key, "conflict")) {
        rc = pm_relation_add(pkg, PACKLIB_DEP_CONFLICTS, value);
    } else if (!strcmp(key, "provides")) {
        rc = pm_relation_add(pkg, PACKLIB_DEP_PROVIDES, value);
    } else if (!strcmp(key, "replaces")) {
        rc = pm_relation_add(pkg, PACKLIB_DEP_REPLACES, value);
    } else if (!strcmp(key, "backup")) {
        rc = packlib_package_attr_add(pkg, "pacman.backup", value);
    } else if (!strcmp(key, "xdata")) {
        rc = packlib_package_attr_add(pkg, "pacman.xdata", value);
    }
    /* unknown keys are ignored, as makepkg/libalpm do */
    return rc == PACKLIB_ERR_PARSE ? PACKLIB_OK : rc;
}

int pm_pkginfo_parse(package_t *pkg, const char *text, size_t size)
{
    const char *p = text;
    const char *end = text + size;
    int rc = PACKLIB_OK;

    while (p < end && rc == PACKLIB_OK) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *eq;
        char *key;
        char *value;
        size_t klen;
        const char *v;
        size_t vlen;

        if (le > p && *p != '#' && (eq = memchr(p, '=', (size_t)(le - p))) != NULL) {
            klen = (size_t)(eq - p);
            while (klen && (p[klen - 1] == ' ' || p[klen - 1] == '\t')) {
                klen--;
            }
            v = eq + 1;
            while (v < le && (*v == ' ' || *v == '\t')) {
                v++;
            }
            vlen = (size_t)(le - v);
            while (vlen && (v[vlen - 1] == '\r' || v[vlen - 1] == ' ')) {
                vlen--;
            }
            key = strndup(p, klen);
            value = strndup(v, vlen);
            if (!key || !value) {
                rc = PACKLIB_ERR_NOMEM;
            } else if (klen && memchr(value, '\0', vlen) == NULL) {
                rc = pm_pkginfo_apply(pkg, key, value);
            }
            free(key);
            free(value);
        }
        p = nl ? nl + 1 : end;
    }
    return rc;
}

/* Import one archive entry into the content tree (metadata only). */
static int pm_import_entry(package_t *pkg, struct archive_entry *e)
{
    const char *raw = archive_entry_pathname(e);
    packlib_stat_t st;
    mc_buf_t b;
    char *path;
    size_t len;
    int rc;
    mode_t ft = archive_entry_filetype(e);

    if (!raw) {
        return PACKLIB_OK;
    }
    while (raw[0] == '.' && raw[1] == '/') {
        raw += 2;
    }
    while (*raw == '/') {
        raw++;
    }
    if (!*raw || raw[0] == '.') {
        return PACKLIB_OK; /* .PKGINFO, .MTREE, .BUILDINFO, .INSTALL, ... */
    }
    memset(&st, 0, sizeof(st));
    if (ft == AE_IFDIR) {
        st.type = PACKLIB_CONTENT_TYPE_DIR;
    } else if (ft == AE_IFLNK) {
        st.type = PACKLIB_CONTENT_TYPE_SYMLINK;
        st.symlink_target = (char *)(uintptr_t)archive_entry_symlink(e);
    } else if (ft == AE_IFREG) {
        st.type = archive_entry_hardlink(e) ? PACKLIB_CONTENT_TYPE_FILE
                                            : PACKLIB_CONTENT_TYPE_FILE;
    } else if (ft == AE_IFIFO) {
        st.type = PACKLIB_CONTENT_TYPE_FIFO;
    } else if (ft == AE_IFCHR || ft == AE_IFBLK) {
        st.type = PACKLIB_CONTENT_TYPE_DEVICE;
    } else if (archive_entry_hardlink(e)) {
        st.type = PACKLIB_CONTENT_TYPE_FILE;
    } else {
        return PACKLIB_OK;
    }
    st.mode = (unsigned)(archive_entry_perm(e) & 07777);
    st.uid = (unsigned long long)archive_entry_uid(e);
    st.gid = (unsigned long long)archive_entry_gid(e);
    st.mtime = (long long)archive_entry_mtime(e);
    mc_buf_init(&b);
    mc_buf_puts(&b, "/");
    mc_buf_puts(&b, raw);
    path = mc_buf_take(&b, &len);
    if (!path) {
        return PACKLIB_ERR_NOMEM;
    }
    while (len > 1 && path[len - 1] == '/') {
        path[--len] = '\0';
    }
    rc = packlib_package_content_import(pkg, path, &st, NULL, 0);
    free(path);
    /* conflicting/odd entries do not invalidate the package metadata */
    return rc == PACKLIB_ERR_NOMEM ? rc : PACKLIB_OK;
}

static int pm_parse_archive(struct archive *a, package_t *pkg)
{
    struct archive_entry *e;
    int have_info = 0;
    int r;
    int rc = PACKLIB_OK;

    while (rc == PACKLIB_OK && (r = archive_read_next_header(a, &e)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(e);

        if (name && (!strcmp(name, ".PKGINFO") || !strcmp(name, "./.PKGINFO"))) {
            char *text = NULL;
            size_t size = 0;

            rc = pm_read_member(a, &text, &size);
            if (rc == PACKLIB_OK) {
                rc = pm_pkginfo_parse(pkg, text, size);
                have_info = 1;
            }
            free(text);
        } else if (name && (!strcmp(name, ".INSTALL") || !strcmp(name, "./.INSTALL"))) {
            rc = packlib_package_attr_set(pkg, "pacman.install", "1");
        } else {
            rc = pm_import_entry(pkg, e);
        }
    }
    if (rc == PACKLIB_OK && r != ARCHIVE_EOF) {
        rc = PACKLIB_ERR_PARSE;
    }
    if (rc == PACKLIB_OK && (!have_info || !pkg->name || !*pkg->name ||
                             !pkg->version.version || !*pkg->version.version)) {
        rc = PACKLIB_ERR_PARSE;
    }
    return rc;
}

static struct archive *pm_reader(void)
{
    struct archive *a = archive_read_new();

    if (a) {
        archive_read_support_filter_all(a);
        archive_read_support_format_tar(a);
    }
    return a;
}

/* "<name>-<evr>-<arch>.pkg.tar<ext>" keeping the original compression suffix. */
static int pm_set_canonical(package_t *pkg, const char *filename)
{
    const char *ext = filename ? strstr(filename, ".pkg.tar") : NULL;
    char *evr = mc_evr(&pkg->version);
    mc_buf_t b;
    char *out;
    int rc;

    if (!evr) {
        return PACKLIB_ERR_NOMEM;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "%s-%s-%s%s", pkg->name, evr, pm_arch(pkg),
                  ext ? ext : ".pkg.tar.zst");
    free(evr);
    out = mc_buf_take(&b, NULL);
    if (!out) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_set(pkg, "canonical.filename", out);
    free(out);
    return rc;
}

static int pm_set_sig(package_t *pkg, const char *path)
{
    mc_buf_t b;
    char *sigpath;
    char *raw = NULL;
    size_t rawlen = 0;
    unsigned char *enc;
    int rc;

    mc_buf_init(&b);
    mc_buf_printf(&b, "%s.sig", path);
    sigpath = mc_buf_take(&b, NULL);
    if (!sigpath) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = mc_read_file(sigpath, &raw, &rawlen);
    free(sigpath);
    if (rc != PACKLIB_OK) {
        return PACKLIB_OK; /* no detached signature */
    }
    if (rawlen > (1u << 20) || rawlen > (size_t)INT32_MAX / 2) {
        free(raw);
        return PACKLIB_OK;
    }
    enc = (unsigned char *)malloc(4 * ((rawlen + 2) / 3) + 1);
    if (!enc) {
        free(raw);
        return PACKLIB_ERR_NOMEM;
    }
    EVP_EncodeBlock(enc, (const unsigned char *)raw, (int)rawlen);
    rc = packlib_package_attr_set(pkg, "pacman.pgpsig", (const char *)enc);
    free(enc);
    free(raw);
    return rc;
}

int pm_parse_file(const package_parser_t *parser, const char *path, package_t *out)
{
    struct archive *a;
    char *md5;
    int rc;

    (void)parser;
    if (!path || !out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    a = pm_reader();
    if (!a) {
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open_filename(a, path, 65536) != ARCHIVE_OK) {
        archive_read_free(a);
        return access(path, R_OK) == 0 ? PACKLIB_ERR_PARSE : PACKLIB_ERR_NOT_FOUND;
    }
    rc = pm_parse_archive(a, out);
    archive_read_free(a);
    if (rc == PACKLIB_OK) {
        rc = mc_pkg_set_file_attrs(out, path);
    }
    if (rc == PACKLIB_OK) {
        md5 = mc_file_digest_hex("md5", path, NULL);
        rc = md5 ? packlib_package_attr_set(out, "file.md5", md5) : PACKLIB_ERR_IO;
        free(md5);
    }
    if (rc == PACKLIB_OK) {
        rc = pm_set_canonical(out, mc_basename(path));
    }
    if (rc == PACKLIB_OK) {
        rc = pm_set_sig(out, path);
    }
    return rc;
}

int pm_parse_memory(const package_parser_t *parser, const void *data, size_t size,
                    package_t *out)
{
    struct archive *a;
    char *digest;
    mc_buf_t b;
    char *num;
    int rc;

    (void)parser;
    if (!data || !out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    a = pm_reader();
    if (!a) {
        return PACKLIB_ERR_NOMEM;
    }
    if (archive_read_open_memory(a, data, size) != ARCHIVE_OK) {
        archive_read_free(a);
        return PACKLIB_ERR_PARSE;
    }
    rc = pm_parse_archive(a, out);
    archive_read_free(a);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "%zu", size);
    num = mc_buf_take(&b, NULL);
    rc = num ? packlib_package_attr_set(out, "file.size", num) : PACKLIB_ERR_NOMEM;
    free(num);
    digest = rc == PACKLIB_OK ? mc_digest_hex("sha256", data, size) : NULL;
    if (rc == PACKLIB_OK) {
        rc = digest ? packlib_package_attr_set(out, "file.sha256", digest) : PACKLIB_ERR_NOMEM;
    }
    free(digest);
    digest = rc == PACKLIB_OK ? mc_digest_hex("md5", data, size) : NULL;
    if (rc == PACKLIB_OK) {
        rc = digest ? packlib_package_attr_set(out, "file.md5", digest) : PACKLIB_ERR_NOMEM;
    }
    free(digest);
    if (rc == PACKLIB_OK) {
        rc = pm_set_canonical(out, NULL);
    }
    return rc;
}
