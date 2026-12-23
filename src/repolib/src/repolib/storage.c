#define _GNU_SOURCE
#include "repolib/storage.h"

#include "internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int rp_charset_ok(const char *s, const char *extra)
{
    const char *p;

    for (p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || strchr("._+~-", c) ||
            (extra && strchr(extra, c))) {
            continue;
        }
        return 0;
    }
    return 1;
}

static int rp_suffix(const char *s, const char *suffix)
{
    size_t ls = strlen(s);
    size_t lx = strlen(suffix);

    return ls >= lx && !strcmp(s + ls - lx, suffix);
}

int repolib_storage_version_valid(const char *version)
{
    return version && *version && *version != '.' && *version != '-' &&
           strlen(version) <= 200 && rp_charset_ok(version, ":") &&
           !rp_suffix(version, REPOLIB_STORAGE_DISABLED_SUFFIX) &&
           strcmp(version, "..") != 0;
}

int repolib_storage_file_valid(const char *file)
{
    return file && *file && *file != '.' && *file != '-' && strlen(file) <= 255 &&
           rp_charset_ok(file, ":@,=");
}

int repolib_storage_name_valid(const char *name)
{
    const char *p = name;
    size_t depth = 0;

    if (!name || !*name || strlen(name) > 512 || !rp_charset_ok(name, "/@")) {
        return 0;
    }
    while (*p) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);

        if (!len || p[0] == '.' || p[0] == '-' || len > 255) {
            return 0;
        }
        if (++depth > 16) {
            return 0;
        }
        p += len;
        if (*p == '/') {
            p++;
            if (!*p) {
                return 0;
            }
        }
    }
    return 1;
}

static char *rp_concat(const char *a, const char *sep, const char *b)
{
    size_t la = strlen(a);
    size_t ls = strlen(sep);
    size_t lb = strlen(b);
    char *out = (char *)malloc(la + ls + lb + 1);

    if (out) {
        memcpy(out, a, la);
        memcpy(out + la, sep, ls);
        memcpy(out + la + ls, b, lb + 1);
    }
    return out;
}

int repolib_storage_path(const char *repo_dir, const char *name, const char *version,
                         int disabled, const char *file, char **out)
{
    char *cur;
    char *next;

    if (!repo_dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if ((name && !repolib_storage_name_valid(name)) ||
        (version && (!name || !repolib_storage_version_valid(version))) ||
        (file && (!version || !repolib_storage_file_valid(file)))) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    cur = rp_concat(repo_dir, "/", REPOLIB_STORAGE_POOL);
    if (cur && name) {
        next = rp_concat(cur, "/", name);
        free(cur);
        cur = next;
    }
    if (cur && version) {
        next = rp_concat(cur, "/", version);
        free(cur);
        cur = next;
        if (cur && disabled) {
            next = rp_concat(cur, "", REPOLIB_STORAGE_DISABLED_SUFFIX);
            free(cur);
            cur = next;
        }
    }
    if (cur && file) {
        next = rp_concat(cur, "/", file);
        free(cur);
        cur = next;
    }
    if (!cur) {
        return REPOLIB_ERR_NOMEM;
    }
    *out = cur;
    return REPOLIB_OK;
}

static int rp_visible(const struct dirent *ent)
{
    return ent->d_name[0] != '.';
}

typedef struct rp_scan {
    const char *repo_dir;
    repolib_storage_visit_fn visit;
    repolib_storage_alias_fn alias;
    void *ctx;
} rp_scan_t;

static int rp_scan_dir(rp_scan_t *scan, const char *rel);

/* `rel` is "pool/<name>/<version>[.disabled]" and holds regular files. */
static int rp_scan_version(rp_scan_t *scan, const char *rel, struct dirent **list, int n)
{
    char *name;
    char *version;
    const char *slash;
    const char *pool_end;
    int disabled;
    int i;
    int rc = 0;

    if (!scan->visit) {
        return 0;
    }
    pool_end = rel + strlen(REPOLIB_STORAGE_POOL) + 1;
    slash = strrchr(rel, '/');
    if (!slash || slash < pool_end) {
        return 0; /* files directly below pool/ or pool/<name>/ are ignored */
    }
    name = (char *)malloc((size_t)(slash - pool_end) + 1);
    version = rp_strdup(slash + 1);
    if (!name || !version) {
        free(name);
        free(version);
        return REPOLIB_ERR_NOMEM;
    }
    memcpy(name, pool_end, (size_t)(slash - pool_end));
    name[slash - pool_end] = '\0';
    disabled = rp_suffix(version, REPOLIB_STORAGE_DISABLED_SUFFIX);
    if (disabled) {
        version[strlen(version) - strlen(REPOLIB_STORAGE_DISABLED_SUFFIX)] = '\0';
    }
    for (i = 0; i < n && !rc; i++) {
        repolib_storage_item_t item;
        struct stat st;
        char *relpath = rp_concat(rel, "/", list[i]->d_name);
        char *abspath = relpath ? rp_concat(scan->repo_dir, "/", relpath) : NULL;

        if (!relpath || !abspath) {
            free(relpath);
            free(abspath);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        if (lstat(abspath, &st) == 0 && S_ISREG(st.st_mode)) {
            memset(&item, 0, sizeof(item));
            item.name = name;
            item.version = version;
            item.file = list[i]->d_name;
            item.relpath = relpath;
            item.abspath = abspath;
            item.disabled = disabled;
            item.size = (unsigned long long)st.st_size;
            item.mtime = (long long)st.st_mtime;
            item.inode = (unsigned long long)st.st_ino;
            item.device = (unsigned long long)st.st_dev;
            rc = scan->visit(scan->ctx, &item);
        }
        free(relpath);
        free(abspath);
    }
    free(name);
    free(version);
    return rc;
}

static int rp_scan_dir(rp_scan_t *scan, const char *rel)
{
    char *abs = rp_concat(scan->repo_dir, "/", rel);
    struct dirent **list = NULL;
    int n;
    int i;
    int has_files = 0;
    int rc = 0;

    if (!abs) {
        return REPOLIB_ERR_NOMEM;
    }
    n = scandir(abs, &list, rp_visible, alphasort);
    if (n < 0) {
        free(abs);
        return errno == ENOENT ? 0 : REPOLIB_ERR_IO;
    }
    for (i = 0; i < n; i++) {
        struct stat st;
        char *child = rp_concat(abs, "/", list[i]->d_name);

        if (child && lstat(child, &st) == 0 && S_ISREG(st.st_mode)) {
            has_files = 1;
        }
        free(child);
    }
    if (has_files) {
        rc = rp_scan_version(scan, rel, list, n);
    } else {
        for (i = 0; i < n && !rc; i++) {
            struct stat st;
            char *child_rel = rp_concat(rel, "/", list[i]->d_name);
            char *child_abs = child_rel ? rp_concat(scan->repo_dir, "/", child_rel) : NULL;

            if (!child_rel || !child_abs) {
                free(child_rel);
                free(child_abs);
                rc = REPOLIB_ERR_NOMEM;
                break;
            }
            if (lstat(child_abs, &st) == 0) {
                if (S_ISDIR(st.st_mode)) {
                    rc = rp_scan_dir(scan, child_rel);
                } else if (S_ISLNK(st.st_mode) && scan->alias &&
                           strlen(rel) > strlen(REPOLIB_STORAGE_POOL) + 1) {
                    size_t cap = (size_t)st.st_size + 1;
                    char *target = (char *)malloc(cap ? cap : 1);
                    ssize_t len = target ? readlink(child_abs, target, cap) : -1;

                    if (len > 0 && (size_t)len < cap) {
                        target[len] = '\0';
                        if (!strchr(target, '/')) {
                            rc = scan->alias(scan->ctx,
                                             rel + strlen(REPOLIB_STORAGE_POOL) + 1,
                                             list[i]->d_name, target);
                        }
                    }
                    free(target);
                }
            }
            free(child_rel);
            free(child_abs);
        }
    }
    for (i = 0; i < n; i++) {
        free(list[i]);
    }
    free(list);
    free(abs);
    return rc;
}

int repolib_storage_scan(const char *repo_dir, repolib_storage_visit_fn visit, void *ctx)
{
    rp_scan_t scan;

    if (!repo_dir || !visit) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    scan.repo_dir = repo_dir;
    scan.visit = visit;
    scan.alias = NULL;
    scan.ctx = ctx;
    return rp_scan_dir(&scan, REPOLIB_STORAGE_POOL);
}

int repolib_storage_aliases(const char *repo_dir, repolib_storage_alias_fn visit,
                            void *ctx)
{
    rp_scan_t scan;

    if (!repo_dir || !visit) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    scan.repo_dir = repo_dir;
    scan.visit = NULL;
    scan.alias = visit;
    scan.ctx = ctx;
    return rp_scan_dir(&scan, REPOLIB_STORAGE_POOL);
}
