#define _POSIX_C_SOURCE 200809L

#include "model.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

char *pk_strdup(const char *s)
{
    char *p;
    size_t n;

    if (!s) {
        return NULL;
    }
    n = strlen(s) + 1;
    p = (char *)malloc(n);
    if (p) {
        memcpy(p, s, n);
    }
    return p;
}

void *pk_grow(void *arr, size_t *cap, size_t need, size_t elem)
{
    size_t nc;
    void *p;

    if (!cap || need <= *cap) {
        return arr;
    }
    nc = *cap ? *cap : 8;
    while (nc < need) {
        if (nc > SIZE_MAX / 2) {
            return NULL;
        }
        nc *= 2;
    }
    if (nc > SIZE_MAX / elem) {
        return NULL;
    }
    p = realloc(arr, nc * elem);
    if (p) {
        *cap = nc;
    }
    return p;
}

/* ------------------------------------------------------------------ */
/* versions                                                            */
/* ------------------------------------------------------------------ */

void pk_ver_free(package_meta_ver_t *v)
{
    if (!v) {
        return;
    }
    free(v->version);
    free(v->release);
    v->version = NULL;
    v->release = NULL;
    v->epoch = 0;
}

int pk_ver_copy(const package_meta_ver_t *src, package_meta_ver_t *dst)
{
    if (!dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    pk_ver_free(dst);
    dst->epoch = src ? src->epoch : 0;
    dst->version = pk_strdup(src && src->version ? src->version : "");
    dst->release = pk_strdup(src && src->release ? src->release : "");
    if (!dst->version || !dst->release) {
        pk_ver_free(dst);
        return PACKLIB_ERR_NOMEM;
    }
    return PACKLIB_OK;
}

int pk_ver_parse(const char *text, package_meta_ver_t *v)
{
    char *buf;
    char *colon;
    char *dash;
    char *end;

    if (!v) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    pk_ver_free(v);
    v->version = pk_strdup("");
    v->release = pk_strdup("");
    if (!v->version || !v->release) {
        pk_ver_free(v);
        return PACKLIB_ERR_NOMEM;
    }
    if (!text || !*text) {
        return PACKLIB_OK;
    }

    buf = pk_strdup(text);
    if (!buf) {
        pk_ver_free(v);
        return PACKLIB_ERR_NOMEM;
    }

    colon = strchr(buf, ':');
    if (colon) {
        *colon = '\0';
        errno = 0;
        v->epoch = strtoull(buf, &end, 10);
        if (errno || *end) {
            v->epoch = 0;
        }
        free(v->version);
        v->version = pk_strdup(colon + 1);
    } else {
        free(v->version);
        v->version = pk_strdup(buf);
    }
    if (!v->version) {
        free(buf);
        pk_ver_free(v);
        return PACKLIB_ERR_NOMEM;
    }

    dash = strrchr(v->version, '-');
    if (dash) {
        *dash = '\0';
        free(v->release);
        v->release = pk_strdup(dash + 1);
        if (!v->release) {
            free(buf);
            pk_ver_free(v);
            return PACKLIB_ERR_NOMEM;
        }
    }

    free(buf);
    return PACKLIB_OK;
}

static int pk_cmp_run(const char **a, const char **b)
{
    const char *pa = *a;
    const char *pb = *b;

    if (isdigit((unsigned char)*pa) && isdigit((unsigned char)*pb)) {
        while (*pa == '0' && pa[1] == '0') {
            pa++;
        }
        while (*pb == '0' && pb[1] == '0') {
            pb++;
        }
        while (isdigit((unsigned char)*pa) && isdigit((unsigned char)*pb)) {
            if (*pa != *pb) {
                return *pa < *pb ? -1 : 1;
            }
            pa++;
            pb++;
        }
        if (isdigit((unsigned char)*pa)) {
            return 1;
        }
        if (isdigit((unsigned char)*pb)) {
            return -1;
        }
        *a = pa;
        *b = pb;
        return 0;
    }
    if (isdigit((unsigned char)*pa)) {
        return 1;
    }
    if (isdigit((unsigned char)*pb)) {
        return -1;
    }
    if (isalpha((unsigned char)*pa) && isalpha((unsigned char)*pb)) {
        if (*pa != *pb) {
            return *pa < *pb ? -1 : 1;
        }
        (*a)++;
        (*b)++;
        return 0;
    }
    if (isalpha((unsigned char)*pa)) {
        return -1;
    }
    if (isalpha((unsigned char)*pb)) {
        return 1;
    }
    if (*pa != *pb) {
        return *pa < *pb ? -1 : 1;
    }
    if (*pa) {
        (*a)++;
        (*b)++;
    }
    return 0;
}

static int pk_cmp_segment(const char *a, const char *b)
{
    int r;

    while (*a || *b) {
        r = pk_cmp_run(&a, &b);
        if (r) {
            return r;
        }
    }
    return 0;
}

int pk_ver_cmp(const package_meta_ver_t *a, const package_meta_ver_t *b)
{
    unsigned long long ea;
    unsigned long long eb;
    int r;

    if (!a || !b) {
        return a == b ? 0 : (a ? 1 : -1);
    }
    ea = a->epoch;
    eb = b->epoch;
    if (ea != eb) {
        return ea < eb ? -1 : 1;
    }
    r = pk_cmp_segment(a->version ? a->version : "", b->version ? b->version : "");
    if (r) {
        return r;
    }
    return pk_cmp_segment(a->release ? a->release : "", b->release ? b->release : "");
}

char *pk_ver_format(const package_meta_ver_t *v)
{
    const char *ver;
    const char *rel;
    int n;
    char *out;

    if (!v) {
        return NULL;
    }
    ver = v->version ? v->version : "";
    rel = v->release ? v->release : "";
    n = snprintf(NULL, 0, "%llu:%s-%s", v->epoch, ver, rel);
    if (n < 0) {
        return NULL;
    }
    out = (char *)malloc((size_t)n + 1);
    if (out) {
        snprintf(out, (size_t)n + 1, "%llu:%s-%s", v->epoch, ver, rel);
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* architectures                                                       */
/* ------------------------------------------------------------------ */

typedef struct pk_arch_entry {
    package_architecture_t value;
    const char *name;
} pk_arch_entry_t;

static const pk_arch_entry_t pk_arches[] = {
    { PACKAGE_ARCH_GENERIC,  "generic" },
    { PACKAGE_ARCH_GENERIC,  "noarch" },
    { PACKAGE_ARCH_GENERIC,  "all" },
    { PACKAGE_ARCH_GENERIC,  "any" },
    { PACKAGE_ARCH_X86,      "x86" },
    { PACKAGE_ARCH_X86,      "i386" },
    { PACKAGE_ARCH_X86,      "i486" },
    { PACKAGE_ARCH_X86,      "i586" },
    { PACKAGE_ARCH_X86,      "i686" },
    { PACKAGE_ARCH_X86_64,   "x86_64" },
    { PACKAGE_ARCH_X86_64,   "amd64" },
    { PACKAGE_ARCH_ARM,      "arm" },
    { PACKAGE_ARCH_ARM,      "armv7" },
    { PACKAGE_ARCH_ARM,      "armv7hl" },
    { PACKAGE_ARCH_ARM64,    "arm64" },
    { PACKAGE_ARCH_ARM64,    "aarch64" },
    { PACKAGE_ARCH_PPC64,    "ppc64" },
    { PACKAGE_ARCH_PPC64LE,  "ppc64le" },
    { PACKAGE_ARCH_RISCV64,  "riscv64" },
    { PACKAGE_ARCH_S390X,    "s390x" },
    { PACKAGE_ARCH_MIPS,     "mips" },
    { PACKAGE_ARCH_MIPS64,   "mips64" },
    { PACKAGE_ARCH_UNKNOWN,  "unknown" }
};

const char *pk_arch_name(package_architecture_t a)
{
    size_t i;

    for (i = 0; i < sizeof(pk_arches) / sizeof(pk_arches[0]); i++) {
        if (pk_arches[i].value == a) {
            return pk_arches[i].name;
        }
    }
    return "unknown";
}

package_architecture_t pk_arch_value(const char *s)
{
    size_t i;

    if (!s || !*s) {
        return PACKAGE_ARCH_UNKNOWN;
    }
    for (i = 0; i < sizeof(pk_arches) / sizeof(pk_arches[0]); i++) {
        if (!strcasecmp(s, pk_arches[i].name)) {
            return pk_arches[i].value;
        }
    }
    return PACKAGE_ARCH_UNKNOWN;
}

/* ------------------------------------------------------------------ */
/* scripts / diffs                                                     */
/* ------------------------------------------------------------------ */

void pk_script_free(packlib_script_t *script)
{
    size_t i;

    if (!script) {
        return;
    }
    free(script->interpreter);
    free(script->script);
    for (i = 0; i < script->argc; i++) {
        free(script->argv[i]);
    }
    free(script->argv);
    free(script->cwd);
    memset(script, 0, sizeof(*script));
}

int pk_script_copy(const packlib_script_t *src, packlib_script_t *dst)
{
    size_t i;

    if (!dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(dst, 0, sizeof(*dst));
    if (!src) {
        return PACKLIB_OK;
    }

    dst->stage = src->stage;
    dst->flags = src->flags;
    dst->size = src->size;
    dst->interpreter = pk_strdup(src->interpreter ? src->interpreter : "");
    dst->cwd = pk_strdup(src->cwd ? src->cwd : "");
    if ((src->interpreter && !dst->interpreter) ||
        (src->cwd && !dst->cwd)) {
        pk_script_free(dst);
        return PACKLIB_ERR_NOMEM;
    }

    if (src->size) {
        dst->script = (char *)malloc(src->size);
        if (!dst->script) {
            pk_script_free(dst);
            return PACKLIB_ERR_NOMEM;
        }
        memcpy(dst->script, src->script, src->size);
    }

    if (src->argc) {
        dst->argv = (char **)calloc(src->argc, sizeof(*dst->argv));
        if (!dst->argv) {
            pk_script_free(dst);
            return PACKLIB_ERR_NOMEM;
        }
        for (i = 0; i < src->argc; i++) {
            dst->argv[i] = pk_strdup(src->argv[i] ? src->argv[i] : "");
            if (!dst->argv[i]) {
                pk_script_free(dst);
                return PACKLIB_ERR_NOMEM;
            }
            dst->argc++;
        }
    }
    return PACKLIB_OK;
}

void pk_diff_free(packlib_diff_t *diff)
{
    if (!diff) {
        return;
    }
    free(diff->from);
    free(diff->to);
    free(diff->target);
    free(diff->data);
    free(diff->checksum);
    memset(diff, 0, sizeof(*diff));
}

int pk_diff_copy(const packlib_diff_t *src, packlib_diff_t *dst)
{
    if (!dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(dst, 0, sizeof(*dst));
    if (!src) {
        return PACKLIB_OK;
    }

    dst->format = src->format;
    dst->size = src->size;
    dst->from = pk_strdup(src->from ? src->from : "");
    dst->to = pk_strdup(src->to ? src->to : "");
    dst->target = pk_strdup(src->target ? src->target : "");
    dst->checksum = pk_strdup(src->checksum ? src->checksum : "");
    if ((src->from && !dst->from) || (src->to && !dst->to) ||
        (src->target && !dst->target) ||
        (src->checksum && !dst->checksum)) {
        pk_diff_free(dst);
        return PACKLIB_ERR_NOMEM;
    }

    if (src->size) {
        dst->data = (unsigned char *)malloc(src->size);
        if (!dst->data) {
            pk_diff_free(dst);
            return PACKLIB_ERR_NOMEM;
        }
        memcpy(dst->data, src->data, src->size);
    }
    return PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* package                                                             */
/* ------------------------------------------------------------------ */

package_t *pk_pkg_new(void)
{
    package_t *pkg;

    pkg = (package_t *)calloc(1, sizeof(*pkg));
    if (!pkg) {
        return NULL;
    }
    pkg->root = pk_node_new(PACKLIB_CONTENT_TYPE_DIR, "");
    pkg->version.version = pk_strdup("");
    pkg->version.release = pk_strdup("");
    if (!pkg->root || !pkg->version.version || !pkg->version.release) {
        pk_pkg_free(pkg);
        return NULL;
    }
    pkg->arch = PACKAGE_ARCH_UNKNOWN;
    return pkg;
}

void pk_pkg_clear(package_t *pkg)
{
    if (!pkg) {
        return;
    }
    free(pkg->name);
    pk_ver_free(&pkg->version);
    free(pkg->summary);
    free(pkg->license);
    free(pkg->vendor);
    pk_dep_clear(pkg);
    free(pkg->deps);
    {
        size_t i;
        for (i = 0; i < pkg->nscripts; i++) {
            pk_script_free(&pkg->scripts[i]);
        }
        for (i = 0; i < pkg->ndiffs; i++) {
            pk_diff_free(&pkg->diffs[i]);
        }
    }
    free(pkg->scripts);
    free(pkg->diffs);
    pk_attr_clear(pkg);
    free(pkg->attrs);
    pk_node_free(pkg->root);
    memset(pkg, 0, sizeof(*pkg));
}

void pk_pkg_free(package_t *pkg)
{
    if (!pkg) {
        return;
    }
    pk_pkg_clear(pkg);
    free(pkg);
}

package_t pk_pkg_clone(const package_t *src)
{
    package_t out;
    package_t *dst;
    size_t i;

    memset(&out, 0, sizeof(out));
    if (!src) {
        return out;
    }
    dst = pk_pkg_new();
    if (!dst) {
        return out;
    }
    dst->name = pk_strdup(src->name ? src->name : "");
    if (pk_ver_copy(&src->version, &dst->version) != PACKLIB_OK) {
        pk_pkg_free(dst);
        return out;
    }
    dst->arch = src->arch;
    dst->summary = pk_strdup(src->summary ? src->summary : "");
    dst->license = pk_strdup(src->license ? src->license : "");
    dst->vendor = pk_strdup(src->vendor ? src->vendor : "");
    if (!dst->name || !dst->summary || !dst->license || !dst->vendor) {
        pk_pkg_free(dst);
        return out;
    }
    for (i = 0; i < src->ndeps; i++) {
        if (pk_dep_add_ex(dst, src->deps[i].kind, src->deps[i].name,
                          src->deps[i].version_range, src->deps[i].arch,
                          src->deps[i].flags) != PACKLIB_OK) {
            pk_pkg_free(dst);
            return out;
        }
    }
    for (i = 0; i < src->nscripts; i++) {
        void *p = pk_grow(dst->scripts, &dst->cap_scripts,
                          dst->nscripts + 1, sizeof(*dst->scripts));
        if (!p) {
            pk_pkg_free(dst);
            return out;
        }
        dst->scripts = (packlib_script_t *)p;
        if (pk_script_copy(&src->scripts[i],
                           &dst->scripts[dst->nscripts]) != PACKLIB_OK) {
            pk_pkg_free(dst);
            return out;
        }
        dst->nscripts++;
    }
    for (i = 0; i < src->ndiffs; i++) {
        void *p = pk_grow(dst->diffs, &dst->cap_diffs,
                          dst->ndiffs + 1, sizeof(*dst->diffs));
        if (!p) {
            pk_pkg_free(dst);
            return out;
        }
        dst->diffs = (packlib_diff_t *)p;
        if (pk_diff_copy(&src->diffs[i], &dst->diffs[dst->ndiffs]) != PACKLIB_OK) {
            pk_pkg_free(dst);
            return out;
        }
        dst->ndiffs++;
    }
    for (i = 0; i < src->nattrs; i++) {
        if (pk_attr_add(dst, src->attrs[i].key, src->attrs[i].value) != PACKLIB_OK) {
            pk_pkg_free(dst);
            return out;
        }
    }
    {
        pk_node_t *root = pk_node_clone(src->root);
        if (!root) {
            pk_pkg_free(dst);
            return out;
        }
        pk_node_free(dst->root);
        dst->root = root;
    }
    out = *dst;
    free(dst);
    return out;
}

void pk_pkg_stamp(package_t *pkg, const package_parser_t *parser)
{
    if (pkg) {
        pkg->_parser = parser;
    }
}

/* ------------------------------------------------------------------ */
/* content tree                                                        */
/* ------------------------------------------------------------------ */

pk_node_t *pk_node_new(packlib_content_type_t type, const char *name)
{
    pk_node_t *n;

    n = (pk_node_t *)calloc(1, sizeof(*n));
    if (!n) {
        return NULL;
    }
    n->name = pk_strdup(name ? name : "");
    if (!n->name) {
        free(n);
        return NULL;
    }
    n->type = type;
    n->mode = type == PACKLIB_CONTENT_TYPE_FILE ? 0644u :
              (type == PACKLIB_CONTENT_TYPE_DIR ? 0755u : 0777u);
    return n;
}

void pk_node_free(pk_node_t *n)
{
    size_t i;

    if (!n) {
        return;
    }
    for (i = 0; i < n->nchildren; i++) {
        pk_node_free(n->children[i]);
    }
    free(n->children);
    free(n->name);
    free(n->data);
    free(n->target);
    free(n);
}

pk_node_t *pk_node_find(const pk_node_t *dir, const char *name)
{
    size_t i;

    if (!dir || dir->type != PACKLIB_CONTENT_TYPE_DIR || !name) {
        return NULL;
    }
    for (i = 0; i < dir->nchildren; i++) {
        if (!strcmp(dir->children[i]->name, name)) {
            return dir->children[i];
        }
    }
    return NULL;
}

int pk_node_add(pk_node_t *dir, pk_node_t *child)
{
    void *p;

    if (!dir || dir->type != PACKLIB_CONTENT_TYPE_DIR || !child || !*child->name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (pk_node_find(dir, child->name)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow(dir->children, &dir->cap_children, dir->nchildren + 1,
                sizeof(*dir->children));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    dir->children = (pk_node_t **)p;
    child->parent = dir;
    dir->children[dir->nchildren++] = child;
    return PACKLIB_OK;
}

int pk_node_remove(pk_node_t *dir, const char *name, pk_node_t **out)
{
    size_t i;

    if (!dir || dir->type != PACKLIB_CONTENT_TYPE_DIR || !name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < dir->nchildren; i++) {
        if (!strcmp(dir->children[i]->name, name)) {
            pk_node_t *n = dir->children[i];
            memmove(&dir->children[i], &dir->children[i + 1],
                    (dir->nchildren - i - 1) * sizeof(*dir->children));
            dir->nchildren--;
            n->parent = NULL;
            if (out) {
                *out = n;
            } else {
                pk_node_free(n);
            }
            return PACKLIB_OK;
        }
    }
    return PACKLIB_ERR_NOT_FOUND;
}

pk_node_t *pk_node_clone(const pk_node_t *src)
{
    pk_node_t *dst;
    size_t i;

    if (!src) {
        return NULL;
    }
    dst = pk_node_new(src->type, src->name);
    if (!dst) {
        return NULL;
    }
    dst->mode = src->mode;
    dst->uid = src->uid;
    dst->gid = src->gid;
    dst->mtime = src->mtime;
    if (src->data && src->size) {
        dst->data = (unsigned char *)malloc(src->size);
        if (!dst->data) {
            pk_node_free(dst);
            return NULL;
        }
        memcpy(dst->data, src->data, src->size);
        dst->size = src->size;
    }
    if (src->target) {
        dst->target = pk_strdup(src->target);
        if (!dst->target) {
            pk_node_free(dst);
            return NULL;
        }
    }
    for (i = 0; i < src->nchildren; i++) {
        pk_node_t *c = pk_node_clone(src->children[i]);
        if (!c || pk_node_add(dst, c) != PACKLIB_OK) {
            pk_node_free(c);
            pk_node_free(dst);
            return NULL;
        }
    }
    return dst;
}

static size_t pk_write_path(char *buf, const pk_node_t *n)
{
    size_t k;
    size_t l;

    if (!n->parent) {
        buf[0] = '/';
        return 1;
    }
    k = pk_write_path(buf, n->parent);
    if (k > 1) {
        buf[k++] = '/';
    }
    l = strlen(n->name);
    memcpy(buf + k, n->name, l);
    return k + l;
}

char *pk_node_path(const pk_node_t *n)
{
    const pk_node_t *cur;
    size_t len = 1;
    char *buf;

    if (!n) {
        return NULL;
    }
    for (cur = n; cur && cur->parent; cur = cur->parent) {
        len += strlen(cur->name) + 1;
    }
    buf = (char *)malloc(len + 1);
    if (!buf) {
        return NULL;
    }
    len = pk_write_path(buf, n);
    buf[len] = '\0';
    return buf;
}

pk_node_t *pk_node_mkdirs(pk_node_t *root, const char *path)
{
    pk_node_t *cur;
    const char *p;
    char *name;

    if (!root || root->type != PACKLIB_CONTENT_TYPE_DIR || !path) {
        return NULL;
    }
    name = (char *)malloc(strlen(path) + 1);
    if (!name) {
        return NULL;
    }
    cur = root;
    p = path;
    while (*p) {
        size_t n = 0;
        pk_node_t *next;

        while (*p == '/') {
            p++;
        }
        while (*p && *p != '/') {
            name[n++] = *p++;
        }
        if (!n) {
            break;
        }
        name[n] = '\0';
        if (!strcmp(name, ".")) {
            continue;
        }
        if (!strcmp(name, "..") || cur->type != PACKLIB_CONTENT_TYPE_DIR) {
            free(name);
            return NULL;
        }
        next = pk_node_find(cur, name);
        if (!next) {
            next = pk_node_new(PACKLIB_CONTENT_TYPE_DIR, name);
            if (!next || pk_node_add(cur, next) != PACKLIB_OK) {
                pk_node_free(next);
                free(name);
                return NULL;
            }
        }
        if (next->type != PACKLIB_CONTENT_TYPE_DIR) {
            free(name);
            return NULL;
        }
        cur = next;
    }
    free(name);
    return cur;
}

int pk_node_import(pk_node_t *root, packlib_content_type_t type, const char *path,
                   unsigned mode, unsigned long long uid, unsigned long long gid,
                   long long mtime, const unsigned char *data, size_t size,
                   const char *target)
{
    char *copy;
    char *slash;
    char *parent_path;
    pk_node_t *parent;
    pk_node_t *node;
    char *base;
    const char *base_ptr;
    int rc;

    if (!root || !path || !*path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    copy = pk_strdup(path);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    slash = strrchr(copy, '/');
    base_ptr = slash ? slash + 1 : copy;
    if (!*base_ptr || !strcmp(base_ptr, ".") || !strcmp(base_ptr, "..")) {
        free(copy);
        return PACKLIB_ERR_INVALID_ARG;
    }
    base = pk_strdup(base_ptr);
    if (!base) {
        free(copy);
        return PACKLIB_ERR_NOMEM;
    }
    if (slash) {
        *slash = '\0';
        parent_path = slash == copy ? pk_strdup("/") : pk_strdup(copy);
    } else {
        parent_path = pk_strdup("/");
    }
    free(copy);
    if (!parent_path) {
        free(base);
        return PACKLIB_ERR_NOMEM;
    }

    parent = pk_node_mkdirs(root, parent_path);
    free(parent_path);
    if (!parent) {
        free(base);
        return PACKLIB_ERR_INVALID_ARG;
    }

    node = pk_node_find(parent, base);
    if (!node) {
        node = pk_node_new(type, base);
        if (!node) {
            free(base);
            return PACKLIB_ERR_NOMEM;
        }
        rc = pk_node_add(parent, node);
        if (rc != PACKLIB_OK) {
            pk_node_free(node);
            free(base);
            return rc;
        }
    } else if (node->type != type) {
        free(base);
        return PACKLIB_ERR_INVALID_ARG;
    }
    free(base);

    node->mode = mode;
    node->uid = uid;
    node->gid = gid;
    node->mtime = mtime;
    if (type == PACKLIB_CONTENT_TYPE_FILE) {
        free(node->data);
        node->data = NULL;
        node->size = 0;
        if (size) {
            node->data = (unsigned char *)malloc(size);
            if (!node->data) {
                return PACKLIB_ERR_NOMEM;
            }
            memcpy(node->data, data, size);
            node->size = size;
        }
    } else if (type == PACKLIB_CONTENT_TYPE_SYMLINK) {
        free(node->target);
        node->target = pk_strdup(target ? target : "");
        if (!node->target) {
            return PACKLIB_ERR_NOMEM;
        }
    }
    return PACKLIB_OK;
}

package_content_dir_t *pk_dir_handle(package_t *pkg, pk_node_t *node)
{
    package_content_dir_t *d;

    if (!pkg || !node || node->type != PACKLIB_CONTENT_TYPE_DIR) {
        return NULL;
    }
    d = (package_content_dir_t *)calloc(1, sizeof(*d));
    if (!d) {
        return NULL;
    }
    d->node = node;
    d->_parser = pkg->_parser;
    return d;
}

package_content_file_t *pk_file_handle(package_t *pkg, pk_node_t *node)
{
    package_content_file_t *f;

    if (!pkg || !node || node->type == PACKLIB_CONTENT_TYPE_DIR) {
        return NULL;
    }
    f = (package_content_file_t *)calloc(1, sizeof(*f));
    if (!f) {
        return NULL;
    }
    f->node = node;
    f->_parser = pkg->_parser;
    return f;
}

/* ------------------------------------------------------------------ */
/* dependencies                                                        */
/* ------------------------------------------------------------------ */

int pk_dep_add_ex(package_t *pkg, packlib_dep_kind_t kind, const char *name,
                  const char *range, package_architecture_t arch, unsigned flags)
{
    package_dependency_t *d;
    void *p;

    if (!pkg || !name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow(pkg->deps, &pkg->cap_deps, pkg->ndeps + 1, sizeof(*pkg->deps));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    pkg->deps = (package_dependency_t *)p;
    d = &pkg->deps[pkg->ndeps];
    d->name = pk_strdup(name);
    d->version_range = pk_strdup(range ? range : "");
    if (!d->name || !d->version_range) {
        free(d->name);
        free(d->version_range);
        d->name = NULL;
        d->version_range = NULL;
        return PACKLIB_ERR_NOMEM;
    }
    d->arch = arch;
    d->kind = kind;
    d->flags = flags;
    pkg->ndeps++;
    return PACKLIB_OK;
}

int pk_dep_add(package_t *pkg, const char *name, const char *range,
               package_architecture_t arch)
{
    return pk_dep_add_ex(pkg, PACKLIB_DEP_REQUIRES, name, range, arch, 0);
}

void pk_dep_clear(package_t *pkg)
{
    size_t i;

    if (!pkg) {
        return;
    }
    for (i = 0; i < pkg->ndeps; i++) {
        free(pkg->deps[i].name);
        free(pkg->deps[i].version_range);
    }
    pkg->ndeps = 0;
}

/*
 * Split "<op> <version>" into an operator code and the version text.
 * op: 0 none, 1 '=', 2 '>=', 3 '<=', 4 '>', 5 '<'.
 */
int pk_range_split(const char *range, int *op, const char **version)
{
    const char *r = range ? range : "";

    while (*r == ' ' || *r == '\t') {
        r++;
    }
    *op = 0;
    if (!*r) {
        *version = r;
        return 0;
    }
    if (r[0] == '>' && r[1] == '=') {
        *op = 2;
        r += 2;
    } else if (r[0] == '<' && r[1] == '=') {
        *op = 3;
        r += 2;
    } else if (r[0] == '>' && r[1] == '>') {
        *op = 4;
        r += 2;
    } else if (r[0] == '<' && r[1] == '<') {
        *op = 5;
        r += 2;
    } else if (r[0] == '=') {
        *op = 1;
        r += (r[1] == '=') ? 2 : 1;
    } else if (r[0] == '>') {
        *op = 4;
        r++;
    } else if (r[0] == '<') {
        *op = 5;
        r++;
    } else {
        *op = 1;
    }
    while (*r == ' ' || *r == '\t') {
        r++;
    }
    *version = r;
    return 1;
}

static int pk_range_match(const package_meta_ver_t *have, const char *range)
{
    int op;
    int cmp;
    const char *text;
    package_meta_ver_t want;

    if (!pk_range_split(range, &op, &text) || !*text) {
        return 1;
    }
    memset(&want, 0, sizeof(want));
    if (pk_ver_parse(text, &want) != PACKLIB_OK) {
        return 0;
    }
    if (want.release && !*want.release && have->release && *have->release) {
        /* "1.0" matches every release of 1.0 */
        package_meta_ver_t base;
        base.epoch = have->epoch;
        base.version = have->version;
        base.release = want.release;
        cmp = pk_ver_cmp(&base, &want);
    } else {
        cmp = pk_ver_cmp(have, &want);
    }
    pk_ver_free(&want);

    switch (op) {
    case 1: return cmp == 0;
    case 2: return cmp >= 0;
    case 3: return cmp <= 0;
    case 4: return cmp > 0;
    case 5: return cmp < 0;
    default: return 1;
    }
}

static int pk_arch_compatible(package_architecture_t want, package_architecture_t have)
{
    return want == PACKAGE_ARCH_UNKNOWN || want == PACKAGE_ARCH_GENERIC ||
           have == PACKAGE_ARCH_GENERIC || have == PACKAGE_ARCH_UNKNOWN ||
           want == have;
}

int pk_dep_satisfied(const package_t *pkg, const package_dependency_t *dep)
{
    size_t i;

    if (!pkg || !dep || !dep->name) {
        return 0;
    }
    if (!pk_arch_compatible(dep->arch, pkg->arch)) {
        return 0;
    }
    if (!strcmp(dep->name, pkg->name ? pkg->name : "") &&
        pk_range_match(&pkg->version, dep->version_range)) {
        return 1;
    }
    /* virtual names: the package's own PROVIDES entries */
    for (i = 0; i < pkg->ndeps; i++) {
        const package_dependency_t *p = &pkg->deps[i];
        int op;
        const char *text;
        package_meta_ver_t pv;
        int ok;

        if (p->kind != PACKLIB_DEP_PROVIDES || !p->name || strcmp(p->name, dep->name)) {
            continue;
        }
        if (!pk_range_split(p->version_range, &op, &text) || !*text) {
            return 1; /* unversioned provide satisfies any requirement */
        }
        memset(&pv, 0, sizeof(pv));
        if (pk_ver_parse(text, &pv) != PACKLIB_OK) {
            continue;
        }
        ok = pk_range_match(&pv, dep->version_range);
        pk_ver_free(&pv);
        if (ok) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* paths / install                                                     */
/* ------------------------------------------------------------------ */

int pk_path_join(const char *root, const char *rel, char **out)
{
    const char *p;
    size_t len;
    char *buf;
    char *dst;

    if (!root || !*root || !rel || !out) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    len = strlen(root) + 1;
    p = rel;
    while (*p == '/') {
        p++;
    }
    len += strlen(p) + 2;
    buf = (char *)malloc(len);
    if (!buf) {
        return PACKLIB_ERR_NOMEM;
    }
    dst = buf;
    strcpy(dst, root);
    dst += strlen(root);
    while (*p) {
        const char *seg = p;
        size_t n = 0;

        while (*p && *p != '/') {
            p++;
            n++;
        }
        if (n == 2 && seg[0] == '.' && seg[1] == '.') {
            free(buf);
            return PACKLIB_ERR_INVALID_ARG;
        }
        if (n == 1 && seg[0] == '.') {
            while (*p == '/') {
                p++;
            }
            continue;
        }
        *dst++ = '/';
        memcpy(dst, seg, n);
        dst += n;
        while (*p == '/') {
            p++;
        }
    }
    *dst = '\0';
    *out = buf;
    return PACKLIB_OK;
}

static int pk_mkdir_parent(const char *path)
{
    char *copy;
    char *slash;
    int rc = PACKLIB_OK;

    copy = pk_strdup(path);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    slash = strrchr(copy, '/');
    if (slash && slash != copy) {
        *slash = '\0';
        if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
            rc = PACKLIB_ERR_IO;
        }
    }
    free(copy);
    return rc;
}

static int pk_install_node(const pk_node_t *n, const package_install_dst_t *dst, int dry)
{
    char *rel;
    char *full;
    int rc;

    rel = pk_node_path(n);
    if (!rel) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = pk_path_join(dst->root, rel, &full);
    free(rel);
    if (rc != PACKLIB_OK) {
        return rc;
    }

    if (n->type == PACKLIB_CONTENT_TYPE_DIR) {
        if (!dry && mkdir(full, n->mode ? n->mode : 0755) != 0 && errno != EEXIST) {
            rc = PACKLIB_ERR_IO;
        }
    } else if (n->type == PACKLIB_CONTENT_TYPE_FILE) {
        struct stat st;
        FILE *f;

        if (stat(full, &st) == 0 && !(dst->flags & PACKLIB_INSTALL_FLAG_OVERWRITE)) {
            free(full);
            return PACKLIB_ERR_IO;
        }
        if (!dry) {
            rc = pk_mkdir_parent(full);
            if (rc == PACKLIB_OK) {
                f = fopen(full, "wb");
                if (!f) {
                    rc = PACKLIB_ERR_IO;
                } else {
                    if (n->size && fwrite(n->data, 1, n->size, f) != n->size) {
                        rc = PACKLIB_ERR_IO;
                    }
                    if (fclose(f) != 0) {
                        rc = PACKLIB_ERR_IO;
                    }
                }
            }
            if (rc == PACKLIB_OK && chmod(full, n->mode) != 0) {
                rc = PACKLIB_ERR_IO;
            }
        }
    } else if (n->type == PACKLIB_CONTENT_TYPE_SYMLINK) {
        if (!dry) {
            (void)unlink(full);
            rc = pk_mkdir_parent(full);
            if (rc == PACKLIB_OK &&
                symlink(n->target ? n->target : "", full) != 0) {
                rc = PACKLIB_ERR_IO;
            }
        }
    }
    free(full);
    return rc;
}

static int pk_install_walk(const pk_node_t *n, const package_install_dst_t *dst, int dry)
{
    size_t i;
    int rc;

    for (i = 0; i < n->nchildren; i++) {
        rc = pk_install_node(n->children[i], dst, dry);
        if (rc != PACKLIB_OK) {
            return rc;
        }
        rc = pk_install_walk(n->children[i], dst, dry);
        if (rc != PACKLIB_OK) {
            return rc;
        }
    }
    return PACKLIB_OK;
}

int pk_install_files(const package_t *pkg, const package_install_dst_t *dst, int check_only)
{
    int dry;

    if (!pkg || !dst || !dst->root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dry = check_only || (dst->flags & PACKLIB_INSTALL_FLAG_DRY_RUN) != 0;
    return pk_install_walk(pkg->root, dst, dry);
}

static int pk_remove_walk(const pk_node_t *n, const package_install_dst_t *dst)
{
    size_t i;
    int rc;

    for (i = 0; i < n->nchildren; i++) {
        const pk_node_t *c = n->children[i];
        char *rel;
        char *full = NULL;

        rc = pk_remove_walk(c, dst);
        if (rc != PACKLIB_OK) {
            return rc;
        }
        rel = pk_node_path(c);
        if (!rel) {
            return PACKLIB_ERR_NOMEM;
        }
        rc = pk_path_join(dst->root, rel, &full);
        free(rel);
        if (rc != PACKLIB_OK) {
            return rc;
        }
        if (c->type == PACKLIB_CONTENT_TYPE_DIR) {
            if (rmdir(full) != 0 && errno != ENOENT && errno != ENOTEMPTY) {
                rc = PACKLIB_ERR_IO;
            }
        } else if (unlink(full) != 0 && errno != ENOENT) {
            rc = PACKLIB_ERR_IO;
        }
        free(full);
        if (rc != PACKLIB_OK) {
            return rc;
        }
    }
    return PACKLIB_OK;
}

int pk_remove_files(const package_t *pkg, const package_install_dst_t *dst)
{
    if (!pkg || !dst || !dst->root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (dst->flags & PACKLIB_INSTALL_FLAG_DRY_RUN) {
        return PACKLIB_OK;
    }
    return pk_remove_walk(pkg->root, dst);
}

static int pk_verify_node(const pk_node_t *n, const package_install_dst_t *dst)
{
    char *rel;
    char *full;
    struct stat st;
    int rc = PACKLIB_OK;

    rel = pk_node_path(n);
    if (!rel) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = pk_path_join(dst->root, rel, &full);
    free(rel);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    if (lstat(full, &st) != 0) {
        free(full);
        return PACKLIB_ERR_NOT_FOUND;
    }
    if (n->type == PACKLIB_CONTENT_TYPE_DIR && !S_ISDIR(st.st_mode)) {
        free(full);
        return PACKLIB_ERR_NOT_FOUND;
    }
    if (n->type == PACKLIB_CONTENT_TYPE_FILE) {
        FILE *f;

        if (!S_ISREG(st.st_mode) || st.st_size != (off_t)n->size) {
            free(full);
            return PACKLIB_ERR_NOT_FOUND;
        }
        f = fopen(full, "rb");
        if (!f) {
            free(full);
            return PACKLIB_ERR_NOT_FOUND;
        }
        if (n->size) {
            unsigned char *buf = (unsigned char *)malloc(n->size);
            if (!buf) {
                fclose(f);
                free(full);
                return PACKLIB_ERR_NOMEM;
            }
            if (fread(buf, 1, n->size, f) != n->size ||
                memcmp(buf, n->data, n->size) != 0) {
                rc = PACKLIB_ERR_NOT_FOUND;
            }
            free(buf);
        }
        fclose(f);
    } else if (n->type == PACKLIB_CONTENT_TYPE_SYMLINK) {
        const char *want = n->target ? n->target : "";
        size_t cap = strlen(want) + 2;
        char *target = (char *)malloc(cap);
        ssize_t k = target ? readlink(full, target, cap) : -1;

        /* one spare byte detects a longer actual target */
        if (k < 0 || (size_t)k != cap - 2 || memcmp(target, want, cap - 2)) {
            rc = target ? PACKLIB_ERR_NOT_FOUND : PACKLIB_ERR_NOMEM;
        }
        free(target);
    }
    free(full);
    return rc;
}

static int pk_verify_walk(const pk_node_t *n, const package_install_dst_t *dst)
{
    size_t i;
    int rc;

    for (i = 0; i < n->nchildren; i++) {
        rc = pk_verify_node(n->children[i], dst);
        if (rc != PACKLIB_OK) {
            return rc;
        }
        rc = pk_verify_walk(n->children[i], dst);
        if (rc != PACKLIB_OK) {
            return rc;
        }
    }
    return PACKLIB_OK;
}

int pk_verify_files(const package_t *pkg, const package_install_dst_t *dst)
{
    if (!pkg || !dst || !dst->root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    return pk_verify_walk(pkg->root, dst);
}

/* ------------------------------------------------------------------ */
/* attributes                                                          */
/* ------------------------------------------------------------------ */

int pk_attr_add(package_t *pkg, const char *key, const char *value)
{
    void *p;
    packlib_attr_t *a;

    if (!pkg || !key || !*key) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow(pkg->attrs, &pkg->cap_attrs, pkg->nattrs + 1, sizeof(*pkg->attrs));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    pkg->attrs = (packlib_attr_t *)p;
    a = &pkg->attrs[pkg->nattrs];
    a->key = pk_strdup(key);
    a->value = pk_strdup(value ? value : "");
    if (!a->key || !a->value) {
        free(a->key);
        free(a->value);
        a->key = NULL;
        a->value = NULL;
        return PACKLIB_ERR_NOMEM;
    }
    pkg->nattrs++;
    return PACKLIB_OK;
}

size_t pk_attr_remove(package_t *pkg, const char *key)
{
    size_t i = 0;
    size_t removed = 0;

    if (!pkg || !key) {
        return 0;
    }
    while (i < pkg->nattrs) {
        if (!strcmp(pkg->attrs[i].key, key)) {
            free(pkg->attrs[i].key);
            free(pkg->attrs[i].value);
            memmove(&pkg->attrs[i], &pkg->attrs[i + 1],
                    (pkg->nattrs - i - 1) * sizeof(*pkg->attrs));
            pkg->nattrs--;
            removed++;
        } else {
            i++;
        }
    }
    return removed;
}

void pk_attr_clear(package_t *pkg)
{
    size_t i;

    if (!pkg) {
        return;
    }
    for (i = 0; i < pkg->nattrs; i++) {
        free(pkg->attrs[i].key);
        free(pkg->attrs[i].value);
    }
    pkg->nattrs = 0;
}
