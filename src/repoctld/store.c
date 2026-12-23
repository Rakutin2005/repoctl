#define _GNU_SOURCE
#include "repoctld.h"

#include <packlib/metadata/version.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* logging                                                             */
/* ------------------------------------------------------------------ */

/* process-wide log threshold of the executable (not library state) */
static volatile int rd_log_level = RD_LOG_INFO;

void rd_log_set_level(int level)
{
    rd_log_level = level;
}

void rd_log(int level, const char *fmt, ...)
{
    const char *const names[] = { "error", "warn", "info", "debug" };
    va_list ap;
    struct timespec ts;
    struct tm tm;
    char stamp[32];
    char *msg = NULL;

    if (level > rd_log_level) {
        return;
    }
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    va_start(ap, fmt);
    if (vasprintf(&msg, fmt, ap) < 0) {
        msg = NULL;
    }
    va_end(ap);
    /* one fprintf per line: lines of concurrent threads do not interleave */
    fprintf(stderr, "%s repoctld[%ld] %s: %s\n", stamp, (long)getpid(),
            names[level < 0 ? 0 : level > 3 ? 3 : level], msg ? msg : fmt);
    free(msg);
}

long long rd_now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long long rd_mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* filesystem helpers                                                  */
/* ------------------------------------------------------------------ */

int rd_mkdirs(const char *path, mode_t mode)
{
    char *tmp = strdup(path);
    char *p;
    int rc = 0;

    if (!tmp) {
        return -1;
    }
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
                rc = -1;
            }
            *p = '/';
        }
    }
    if (rc == 0 && mkdir(tmp, mode) != 0 && errno != EEXIST) {
        rc = -1;
    }
    free(tmp);
    return rc;
}

static int rd_rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)ftw;
    if (flag == FTW_DP || flag == FTW_D) {
        return rmdir(path) == 0 ? 0 : -1;
    }
    return unlink(path) == 0 ? 0 : -1;
}

int rd_remove_tree(const char *path)
{
    struct stat st;

    if (lstat(path, &st) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    /* FTW_PHYS: never follow symlinks out of the tree */
    return nftw(path, rd_rm_cb, 32, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
}

char *rd_version_key(const package_t *pkg)
{
    char *out = NULL;
    const char *v = pkg->version.version ? pkg->version.version : "";
    const char *r = pkg->version.release ? pkg->version.release : "";
    int n;

    if (pkg->version.epoch) {
        n = asprintf(&out, "%llu:%s%s%s", pkg->version.epoch, v, *r ? "-" : "", r);
    } else {
        n = asprintf(&out, "%s%s%s", v, *r ? "-" : "", r);
    }
    return n < 0 ? NULL : out;
}

static char *rd_join(const char *a, const char *b)
{
    char *out = NULL;

    if (asprintf(&out, "%s/%s", a, b) < 0) {
        return NULL;
    }
    return out;
}

/*
 * Remove leftovers of interrupted work: stale uploads in .incoming (older
 * than this daemon) and *.rndr-progress files of interrupted renders.
 */
static void rd_clean_dir(const char *repo_dir, long long started_ms)
{
    char *incoming = rd_join(repo_dir, ".incoming");
    DIR *dir;
    struct dirent *ent;
    char **stack = NULL;
    size_t nstack = 0;

    if (incoming && (dir = opendir(incoming)) != NULL) {
        while ((ent = readdir(dir)) != NULL) {
            struct stat st;
            char *p;

            if (ent->d_name[0] == '.') {
                continue;
            }
            p = rd_join(incoming, ent->d_name);
            if (p && lstat(p, &st) == 0 &&
                (long long)st.st_mtime * 1000 < started_ms - 1000) {
                rd_remove_tree(p);
            }
            free(p);
        }
        closedir(dir);
    }
    free(incoming);
    /* metadata directories: everything except pool/ and .incoming/ */
    stack = (char **)malloc(sizeof(char *));
    if (!stack || !(stack[0] = strdup(repo_dir))) {
        free(stack);
        return;
    }
    nstack = 1;
    while (nstack) {
        char *cur = stack[--nstack];
        int top = !strcmp(cur, repo_dir);

        dir = opendir(cur);
        while (dir && (ent = readdir(dir)) != NULL) {
            struct stat st;
            char *p;
            size_t len = strlen(ent->d_name);
            size_t sl = strlen(REPOLIB_BUNDLE_PROGRESS_SUFFIX);

            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") ||
                (top && (!strcmp(ent->d_name, REPOLIB_STORAGE_POOL) ||
                         !strcmp(ent->d_name, ".incoming")))) {
                continue;
            }
            p = rd_join(cur, ent->d_name);
            if (!p || lstat(p, &st) != 0) {
                free(p);
                continue;
            }
            if (S_ISDIR(st.st_mode)) {
                char **grown = (char **)realloc(stack, (nstack + 1) * sizeof(char *));
                if (grown) {
                    stack = grown;
                    stack[nstack++] = p;
                    continue;
                }
            } else if (len > sl &&
                       !strcmp(ent->d_name + len - sl, REPOLIB_BUNDLE_PROGRESS_SUFFIX)) {
                rd_log(RD_LOG_WARN, "removing interrupted write %s", p);
                unlink(p);
            }
            free(p);
        }
        if (dir) {
            closedir(dir);
        }
        free(cur);
    }
    free(stack);
}

/* ------------------------------------------------------------------ */
/* entries                                                             */
/* ------------------------------------------------------------------ */

static void rd_entry_free(rd_entry_t *e)
{
    free(e->relpath);
    free(e->dir_name);
    free(e->dir_version);
    free(e->file);
    packlib_package_destroy(&e->pkg);
    memset(e, 0, sizeof(*e));
}

static void rd_entries_free(rd_entry_t *entries, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (!entries[i].moved) {
            rd_entry_free(&entries[i]);
        }
    }
    free(entries);
}

static void rd_aliases_free(rd_alias_t *aliases, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        free(aliases[i].name);
        free(aliases[i].alias);
        free(aliases[i].version);
    }
    free(aliases);
}

static int rd_entry_cmp(const void *a, const void *b)
{
    return strcmp(((const rd_entry_t *)a)->relpath, ((const rd_entry_t *)b)->relpath);
}

/*
 * Compact copy of a package: identity, summary, relations and attributes.
 * The content tree, scripts and diffs (the bulk of a parsed package) are
 * dropped; they are re-read from the file when a client asks for them.
 */
static int rd_pkg_slim(const package_t *src, package_t *dst)
{
    package_metadata_t meta;
    size_t i;
    int rc;

    *dst = packlib_package_create(src->_parser);
    memset(&meta, 0, sizeof(meta));
    meta.name = src->name;
    meta.version = src->version;
    meta.arch = src->arch;
    meta.summary = src->summary ? src->summary : (char *)"";
    meta.license = src->license ? src->license : (char *)"";
    meta.vendor = src->vendor ? src->vendor : (char *)"";
    rc = packlib_package_meta_set(dst, &meta);
    for (i = 0; rc == PACKLIB_OK && i < src->ndeps; i++) {
        const package_dependency_t *dep = &src->deps[i];
        rc = packlib_package_relation_add(dst, dep->kind, dep->name,
                                          dep->version_range ? dep->version_range : "",
                                          dep->arch, dep->flags);
    }
    for (i = 0; rc == PACKLIB_OK && i < src->nattrs; i++) {
        rc = packlib_package_attr_add(dst, src->attrs[i].key, src->attrs[i].value);
    }
    if (rc != PACKLIB_OK) {
        packlib_package_destroy(dst);
        return -1;
    }
    return 0;
}

static int rd_entry_from_item(rd_entry_t *e, const repolib_storage_item_t *item)
{
    memset(e, 0, sizeof(*e));
    e->relpath = strdup(item->relpath);
    e->dir_name = strdup(item->name);
    e->dir_version = strdup(item->version);
    e->file = strdup(item->file);
    e->disabled = item->disabled;
    e->size = item->size;
    e->mtime = item->mtime;
    e->inode = item->inode;
    e->device = item->device;
    if (!e->relpath || !e->dir_name || !e->dir_version || !e->file) {
        rd_entry_free(e);
        return -1;
    }
    return 0;
}

/* Parse the file behind an entry: complete model, or invalid. */
static void rd_entry_parse(rd_repo_t *repo, rd_entry_t *e, const char *abspath)
{
    char size[32];

    e->pkg = packlib_package_fload(repo->module->parser, abspath);
    e->valid = e->pkg.name && *e->pkg.name;
    e->full = e->valid;
    if (!e->valid) {
        rd_log(RD_LOG_WARN, "%s: %s is not a valid %s package, ignored", repo->cfg.name,
               e->relpath, repo->cfg.format);
        return;
    }
    snprintf(size, sizeof(size), "%llu", e->size);
    packlib_package_attr_set(&e->pkg, REPOLIB_ATTR_LOCATION, e->relpath);
    packlib_package_attr_set(&e->pkg, REPOLIB_ATTR_FILE_SIZE, size);
    packlib_package_attr_remove(&e->pkg, REPOLIB_ATTR_SEGMENT);
}

/* Disabled versions are never rendered: keep only their compact record. */
static void rd_entry_compact(rd_entry_t *e)
{
    package_t slim;

    if (!e->valid || !e->full) {
        return;
    }
    if (rd_pkg_slim(&e->pkg, &slim) == 0) {
        packlib_package_destroy(&e->pkg);
        e->pkg = slim;
        e->full = 0;
    }
}

/*
 * Record of a file that was not parsed (start_from metadata, disabled
 * versions): name and version come from the pool path. Parsed when it is
 * needed: before a render (enabled files) or by SHOW/FILES.
 */
static int rd_entry_stub(rd_repo_t *repo, rd_entry_t *e)
{
    package_metadata_t meta;
    char size[32];

    int rc;

    memset(&meta, 0, sizeof(meta));
    e->pkg = packlib_package_create(repo->module->parser);
    meta.name = e->dir_name;
    meta.arch = PACKAGE_ARCH_UNKNOWN;
    meta.summary = (char *)"";
    meta.license = (char *)"";
    meta.vendor = (char *)"";
    rc = packlib_meta_ver_parse(e->dir_version, &meta.version);
    if (rc == PACKLIB_OK) {
        rc = packlib_package_meta_set(&e->pkg, &meta);
    }
    free(meta.version.version);
    free(meta.version.release);
    if (rc != PACKLIB_OK) {
        packlib_package_destroy(&e->pkg);
        return -1;
    }
    snprintf(size, sizeof(size), "%llu", e->size);
    packlib_package_attr_set(&e->pkg, REPOLIB_ATTR_LOCATION, e->relpath);
    packlib_package_attr_set(&e->pkg, REPOLIB_ATTR_FILE_SIZE, size);
    e->valid = 1;
    e->full = 0;
    e->pending = 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* index lookup: location -> package of a repolib_repository_index()   */
/* ------------------------------------------------------------------ */

typedef struct rd_known {
    const char *location;
    const package_t *package;
    int used;
} rd_known_t;

static int rd_known_cmp(const void *a, const void *b)
{
    return strcmp(((const rd_known_t *)a)->location, ((const rd_known_t *)b)->location);
}

static int rd_known_collect(const repolib_repository_t *index, rd_known_t **out, size_t *n)
{
    repolib_package_record_t **records = NULL;
    size_t count = 0;
    size_t i;
    rd_known_t *known = NULL;
    size_t cap = 0;

    *out = NULL;
    *n = 0;
    if (repolib_repository_records(index, &records, &count) != REPOLIB_OK) {
        return -1;
    }
    for (i = 0; i < count; i++) {
        const repolib_version_node_t *v;
        for (v = records[i]->head; v; v = v->next) {
            const char *loc =
                v->package ? packlib_package_attr_get(v->package, REPOLIB_ATTR_LOCATION) : NULL;
            if (!loc) {
                continue;
            }
            if (*n == cap) {
                size_t ncap = cap ? cap * 2 : 64;
                rd_known_t *grown = (rd_known_t *)realloc(known, ncap * sizeof(*known));
                if (!grown) {
                    free(known);
                    repolib_repository_records_free(records);
                    *n = 0;
                    return -1;
                }
                known = grown;
                cap = ncap;
            }
            known[*n].location = loc;
            known[*n].package = v->package;
            known[*n].used = 0;
            (*n)++;
        }
    }
    repolib_repository_records_free(records);
    if (*n) {
        qsort(known, *n, sizeof(*known), rd_known_cmp);
    }
    *out = known;
    return 0;
}

static rd_known_t *rd_known_find(rd_known_t *known, size_t n, const char *location)
{
    rd_known_t key;

    if (!n) {
        return NULL;
    }
    key.location = location;
    key.package = NULL;
    key.used = 0;
    return (rd_known_t *)bsearch(&key, known, n, sizeof(*known), rd_known_cmp);
}

/* ------------------------------------------------------------------ */
/* scanning                                                            */
/* ------------------------------------------------------------------ */

typedef struct rd_scan {
    rd_repo_t *repo;
    rd_entry_t *old;            /* previous records (moved from) */
    size_t nold;
    rd_known_t *known;          /* rendered metadata (load only) */
    size_t nknown;
    rd_entry_t *fresh;
    size_t nfresh;
    size_t cap;
    size_t indexed;
    size_t parsed;          /* enabled files parsed */
    size_t pending;         /* files left unparsed (stubs) */
    size_t pending_enabled;
    int lazy;               /* start_from metadata: do not parse enabled files */
    int parse_disabled;     /* start_from pool: verify disabled files too */
    int changed;
    int failed;
} rd_scan_t;

static int rd_scan_visit(void *ctx, const repolib_storage_item_t *item)
{
    rd_scan_t *s = (rd_scan_t *)ctx;
    rd_entry_t key;
    rd_entry_t *hit = NULL;
    rd_entry_t e;
    rd_known_t *k;

    if (s->nfresh == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 64;
        rd_entry_t *grown = (rd_entry_t *)realloc(s->fresh, cap * sizeof(*grown));
        if (!grown) {
            s->failed = 1;
            return 1;
        }
        s->fresh = grown;
        s->cap = cap;
    }
    if (s->nold) {
        memset(&key, 0, sizeof(key));
        key.relpath = (char *)(uintptr_t)item->relpath;
        hit = (rd_entry_t *)bsearch(&key, s->old, s->nold, sizeof(*s->old), rd_entry_cmp);
    }
    if (hit && !hit->moved && hit->size == item->size && hit->mtime == item->mtime &&
        hit->inode == item->inode && hit->device == item->device &&
        hit->disabled == item->disabled) {
        /* unchanged: the record moves over (readers still see the old slot) */
        s->fresh[s->nfresh++] = *hit;
        hit->moved = 1;
        k = rd_known_find(s->known, s->nknown, item->relpath);
        if (k) {
            k->used = 1; /* described by the metadata: not stale */
        }
        return 0;
    }
    if (rd_entry_from_item(&e, item) != 0) {
        s->failed = 1;
        return 1;
    }
    if (!item->disabled) {
        s->changed = 1;
    } else if (hit && !hit->disabled) {
        s->changed = 1;     /* an enabled version was disabled */
    }
    k = rd_known_find(s->known, s->nknown, item->relpath);
    if (k && !k->used && !item->disabled) {
        const char *isize = packlib_package_attr_get(k->package, REPOLIB_ATTR_FILE_SIZE);
        char size[32];

        snprintf(size, sizeof(size), "%llu", item->size);
        if (isize && !strcmp(isize, size)) {
            k->used = 1;
            e.pkg = packlib_package_clone(k->package);
            e.valid = e.pkg.name && *e.pkg.name;
            e.full = 0;
            s->indexed++;
            s->changed = 0 || s->changed;
            if (e.valid) {
                /* described by the rendered metadata: not a change */
                s->fresh[s->nfresh++] = e;
                return 0;
            }
            packlib_package_destroy(&e.pkg);
        }
    }
    if ((item->disabled && !s->parse_disabled) || (!item->disabled && s->lazy)) {
        /* disabled versions are never rendered: parsing them is wasted work */
        if (rd_entry_stub(s->repo, &e) != 0) {
            rd_entry_free(&e);
            s->failed = 1;
            return 1;
        }
        s->fresh[s->nfresh++] = e;
        return 0;
    }
    rd_entry_parse(s->repo, &e, item->abspath);
    if (e.valid && !item->disabled) {
        s->parsed++;
    }
    if (item->disabled) {
        rd_entry_compact(&e);
    }
    s->fresh[s->nfresh++] = e;
    return 0;
}

static int rd_alias_cmp(const void *a, const void *b)
{
    const rd_alias_t *x = (const rd_alias_t *)a;
    const rd_alias_t *y = (const rd_alias_t *)b;
    int c = strcmp(x->name, y->name);
    return c ? c : strcmp(x->alias, y->alias);
}

typedef struct rd_alias_list {
    rd_alias_t *items;
    size_t n;
    int failed;
} rd_alias_list_t;

static int rd_alias_visit(void *ctx, const char *name, const char *alias, const char *version)
{
    rd_alias_list_t *l = (rd_alias_list_t *)ctx;
    rd_alias_t *grown = (rd_alias_t *)realloc(l->items, (l->n + 1) * sizeof(*grown));

    if (!grown) {
        l->failed = 1;
        return 1;
    }
    l->items = grown;
    grown[l->n].name = strdup(name);
    grown[l->n].alias = strdup(alias);
    grown[l->n].version = strdup(version);
    l->n++;
    return 0;
}

static int rd_aliases_equal(const rd_alias_t *a, size_t na, const rd_alias_t *b, size_t nb)
{
    size_t i;

    if (na != nb) {
        return 0;
    }
    for (i = 0; i < na; i++) {
        if (strcmp(a[i].name, b[i].name) || strcmp(a[i].alias, b[i].alias) ||
            strcmp(a[i].version, b[i].version)) {
            return 0;
        }
    }
    return 1;
}

/* Refresh the counters shown by STATUS (repository lock held). */
static void rd_repo_count(rd_repo_t *repo)
{
    size_t names = 0;
    size_t files = 0;
    size_t disabled = 0;
    size_t i;

    for (i = 0; i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        if (!e->valid) {
            continue;
        }
        files++;
        disabled += e->disabled != 0;
        /* entries are sorted by relpath: one name is a contiguous run */
        if (i == 0 || strcmp(repo->entries[i - 1].dir_name, e->dir_name)) {
            names++;
        }
    }
    /* read by the main thread without locks (STATUS) */
    __atomic_store_n(&repo->count_names, names, __ATOMIC_RELAXED);
    __atomic_store_n(&repo->count_files, files, __ATOMIC_RELAXED);
    __atomic_store_n(&repo->count_disabled, disabled, __ATOMIC_RELAXED);
}

/*
 * Walk the pool and build a new record array. Runs on the repository's
 * runner without the lock (only the runner changes records); the result is
 * swapped in under the write lock.
 */
static int rd_scan_run(rd_repo_t *repo, int mode, rd_known_t *known, size_t nknown,
                       int *changed, size_t *indexed, size_t *parsed, size_t *pending,
                       size_t *pending_enabled)
{
    rd_scan_t s;
    rd_alias_list_t al;
    size_t i;
    int rc;

    memset(&s, 0, sizeof(s));
    memset(&al, 0, sizeof(al));
    s.repo = repo;
    /* pool: every file is parsed again, nothing is taken over */
    s.old = mode == RD_START_POOL ? NULL : repo->entries;
    s.nold = mode == RD_START_POOL ? 0 : repo->nentries;
    s.known = known;
    s.nknown = nknown;
    s.lazy = mode == RD_START_METADATA;
    s.parse_disabled = mode == RD_START_POOL;
    rc = repolib_storage_scan(repo->cfg.path, rd_scan_visit, &s);
    if (rc != 0 || s.failed) {
        /* give moved records back to the current array */
        for (i = 0; i < s.nold; i++) {
            s.old[i].moved = 0;
        }
        for (i = 0; i < s.nfresh; i++) {
            size_t k;
            int borrowed = 0;
            for (k = 0; k < s.nold; k++) {
                if (s.old[k].relpath == s.fresh[i].relpath) {
                    borrowed = 1;
                    break;
                }
            }
            if (!borrowed) {
                rd_entry_free(&s.fresh[i]);
            }
        }
        free(s.fresh);
        return -1;
    }
    for (i = 0; i < s.nold; i++) {
        if (!s.old[i].moved && !s.old[i].disabled && s.old[i].valid) {
            s.changed = 1; /* an enabled version disappeared */
        }
    }
    for (i = 0; i < s.nfresh; i++) {
        /* new stubs and the ones taken over from the previous records */
        if (s.fresh[i].pending) {
            s.pending++;
            s.pending_enabled += !s.fresh[i].disabled;
        }
    }
    if (s.nfresh) {
        qsort(s.fresh, s.nfresh, sizeof(*s.fresh), rd_entry_cmp);
    }
    repolib_storage_aliases(repo->cfg.path, rd_alias_visit, &al);
    if (al.n) {
        qsort(al.items, al.n, sizeof(*al.items), rd_alias_cmp);
    }
    if (!rd_aliases_equal(al.items, al.n, repo->aliases, repo->naliases)) {
        s.changed = 1;
    }
    pthread_rwlock_wrlock(&repo->lock);
    {
        rd_entry_t *old = repo->entries;
        size_t nold = repo->nentries;
        rd_alias_t *oa = repo->aliases;
        size_t noa = repo->naliases;

        repo->entries = s.fresh;
        repo->nentries = s.nfresh;
        repo->aliases = al.items;
        repo->naliases = al.n;
        rd_repo_count(repo);
        pthread_rwlock_unlock(&repo->lock);
        rd_entries_free(old, nold);
        rd_aliases_free(oa, noa);
    }
    if (changed) {
        *changed = s.changed;
    }
    if (indexed) {
        *indexed = s.indexed;
    }
    if (parsed) {
        *parsed = s.parsed;
    }
    if (pending) {
        *pending = s.pending;
    }
    if (pending_enabled) {
        *pending_enabled = s.pending_enabled;
    }
    return 0;
}

int rd_repo_sync(rd_daemon_t *d, rd_repo_t *repo, int *changed, char **error)
{
    size_t parsed = 0;

    (void)d;
    if (rd_scan_run(repo, RD_START_AUTO, NULL, 0, changed, NULL, &parsed, NULL, NULL) != 0) {
        if (error) {
            *error = strdup("cannot scan repository storage");
        }
        return -1;
    }
    if (parsed) {
        rd_log(RD_LOG_DEBUG, "%s: %zu new package files parsed", repo->cfg.name, parsed);
    }
    return 0;
}

int rd_repo_load(rd_daemon_t *d, rd_repo_t *repo, int mode, int explicit_load,
                 int *needs_render, char **error)
{
    repolib_repository_t *index = NULL;
    rd_known_t *known = NULL;
    size_t nknown = 0;
    size_t indexed = 0;
    size_t parsed = 0;
    size_t pending = 0;
    size_t pending_enabled = 0;
    size_t stale = 0;
    size_t i;
    int changed = 0;
    int has_index = 0;
    int render_mode;
    long long t0 = rd_mono_ms();
    rd_config_t *cfg;

    *needs_render = 0;
    cfg = rd_cfg_get(d);
    render_mode = cfg ? cfg->render_on_start : RD_RENDER_AUTO;
    if (mode < 0) {
        mode = repo->cfg.start_from >= 0 ? repo->cfg.start_from
                                         : cfg ? cfg->start_from : RD_START_AUTO;
    }
    rd_cfg_put(d, cfg);
    if (rd_mkdirs(repo->cfg.path, 0755) != 0) {
        if (error && asprintf(error, "cannot create %s: %s", repo->cfg.path,
                              strerror(errno)) < 0) {
            *error = NULL;
        }
        return -1;
    }
    rd_clean_dir(repo->cfg.path, d->started);
    if (repo->module->has_index && mode != RD_START_POOL) {
        int rc = repolib_repository_index(repo->module->parser, repo->cfg.path, &index);
        if (rc == REPOLIB_OK) {
            has_index = 1;
            if (rd_known_collect(index, &known, &nknown) != 0) {
                repolib_repository_destroy(index);
                if (error) {
                    *error = strdup("out of memory");
                }
                return -1;
            }
        } else if (rc != REPOLIB_ERR_NOT_FOUND) {
            rd_log(RD_LOG_WARN, "%s: rendered metadata unreadable (%s)%s", repo->cfg.name,
                   repolib_strerror(rc),
                   mode == RD_START_METADATA ? "" : ", parsing package files");
        }
    }
    if (rd_scan_run(repo, mode, known, nknown, &changed, &indexed, &parsed, &pending,
                    &pending_enabled) != 0) {
        free(known);
        repolib_repository_destroy(index);
        if (error) {
            *error = strdup("cannot scan repository storage");
        }
        return -1;
    }
    for (i = 0; i < nknown; i++) {
        stale += !known[i].used;
    }
    free(known);
    repolib_repository_destroy(index);
    /*
     * What makes the rendered metadata out of date:
     *   auto      parsed enabled files (not described), stale records, no metadata;
     *   metadata  stale records only (unparsed files wait for the next render),
     *             or no metadata at all;
     *   pool      unknown: render (unchanged files are not rewritten).
     */
    switch (mode) {
    case RD_START_METADATA:
        changed = stale > 0 || (!has_index && pending_enabled > 0);
        break;
    case RD_START_POOL:
        changed = 1;
        break;
    default:
        changed = parsed > 0 || stale > 0 || !has_index;
        break;
    }
    if (explicit_load) {
        *needs_render = changed;
    } else if (render_mode == RD_RENDER_ALWAYS) {
        *needs_render = 1;
    } else if (render_mode == RD_RENDER_AUTO) {
        *needs_render = changed;
    }
    pthread_mutex_lock(&d->mu);
    repo->render_reused = indexed;
    repo->render_parsed = parsed;
    repo->load_mode = mode;
    repo->load_ms = rd_mono_ms() - t0;
    pthread_mutex_unlock(&d->mu);
    rd_log(RD_LOG_INFO,
           "%s: loaded (start_from %s) in %lld ms: %zu records from metadata, %zu parsed, "
           "%zu unparsed (%zu enabled), %zu stale%s",
           repo->cfg.name, rd_start_str(mode), rd_mono_ms() - t0, indexed, parsed, pending,
           pending_enabled, stale, !has_index && mode != RD_START_POOL ? " (no rendered metadata)" : "");
    return 0;
}

/*
 * Parse the enabled records left unparsed by a metadata-only load: the
 * renderer needs their complete model. Runner context (only the runner
 * changes records); each record is swapped under the write lock.
 */
static void rd_repo_resolve_pending(rd_repo_t *repo)
{
    size_t i;
    size_t done = 0;

    for (i = 0; i < repo->nentries; i++) {
        rd_entry_t *e = &repo->entries[i];
        rd_entry_t tmp;
        char *abspath;
        package_t stub;

        if (!e->pending || e->disabled) {
            continue;
        }
        abspath = rd_join(repo->cfg.path, e->relpath);
        if (!abspath) {
            continue;
        }
        tmp = *e;
        memset(&tmp.pkg, 0, sizeof(tmp.pkg));
        rd_entry_parse(repo, &tmp, abspath);
        free(abspath);
        pthread_rwlock_wrlock(&repo->lock);
        stub = e->pkg;
        e->pkg = tmp.pkg;
        e->valid = tmp.valid;
        e->full = tmp.full;
        e->pending = 0;
        if (!e->valid) {
            packlib_package_destroy(&e->pkg);
        }
        pthread_rwlock_unlock(&repo->lock);
        packlib_package_destroy(&stub);
        done++;
    }
    if (done) {
        pthread_rwlock_wrlock(&repo->lock);
        rd_repo_count(repo);
        pthread_rwlock_unlock(&repo->lock);
        rd_log(RD_LOG_INFO, "%s: %zu unparsed package files parsed for the render",
               repo->cfg.name, done);
    }
}

rd_entry_t *rd_repo_entry_put(rd_repo_t *repo, const char *relpath, package_t *pkg)
{
    rd_entry_t e;
    char *abspath = rd_join(repo->cfg.path, relpath);
    struct stat st;
    repolib_storage_item_t item;
    char *copy = strdup(relpath);
    char *slash1;
    char *slash2;
    rd_entry_t *slot = NULL;
    size_t i;

    if (!abspath || !copy || stat(abspath, &st) != 0) {
        free(abspath);
        free(copy);
        return NULL;
    }
    /* pool/<name>/<version>/<file> -- <name> may contain '/' */
    slash2 = strrchr(copy, '/');
    if (!slash2 || strncmp(copy, REPOLIB_STORAGE_POOL "/", strlen(REPOLIB_STORAGE_POOL) + 1)) {
        free(abspath);
        free(copy);
        return NULL;
    }
    *slash2 = '\0';
    slash1 = strrchr(copy, '/');
    if (!slash1) {
        free(abspath);
        free(copy);
        return NULL;
    }
    *slash1 = '\0';
    memset(&item, 0, sizeof(item));
    item.relpath = relpath;
    item.abspath = abspath;
    item.name = copy + strlen(REPOLIB_STORAGE_POOL) + 1;
    item.version = slash1 + 1;
    item.file = slash2 + 1;
    item.size = (unsigned long long)st.st_size;
    item.mtime = (long long)st.st_mtime;
    item.inode = (unsigned long long)st.st_ino;
    item.device = (unsigned long long)st.st_dev;
    if (rd_entry_from_item(&e, &item) != 0) {
        free(abspath);
        free(copy);
        return NULL;
    }
    free(abspath);
    free(copy);
    {
        char size[32];
        snprintf(size, sizeof(size), "%llu", e.size);
        e.pkg = *pkg;
        memset(pkg, 0, sizeof(*pkg));
        e.valid = 1;
        e.full = 1;
        packlib_package_attr_set(&e.pkg, REPOLIB_ATTR_LOCATION, e.relpath);
        packlib_package_attr_set(&e.pkg, REPOLIB_ATTR_FILE_SIZE, size);
    }
    pthread_rwlock_wrlock(&repo->lock);
    for (i = 0; i < repo->nentries; i++) {
        if (!strcmp(repo->entries[i].relpath, e.relpath)) {
            slot = &repo->entries[i];
            break;
        }
    }
    if (slot) {
        rd_entry_t old = *slot;
        *slot = e;
        pthread_rwlock_unlock(&repo->lock);
        rd_entry_free(&old);
        return slot;
    }
    __atomic_add_fetch(&repo->count_files, 1, __ATOMIC_RELAXED);
    {
        rd_entry_t *grown =
            (rd_entry_t *)realloc(repo->entries, (repo->nentries + 1) * sizeof(*grown));
        if (!grown) {
            pthread_rwlock_unlock(&repo->lock);
            rd_entry_free(&e);
            return NULL;
        }
        repo->entries = grown;
        repo->entries[repo->nentries++] = e;
        qsort(repo->entries, repo->nentries, sizeof(*repo->entries), rd_entry_cmp);
        for (i = 0; i < repo->nentries; i++) {
            if (!strcmp(repo->entries[i].relpath, relpath)) {
                slot = &repo->entries[i];
                break;
            }
        }
    }
    pthread_rwlock_unlock(&repo->lock);
    return slot;
}

/* ------------------------------------------------------------------ */
/* register over records                                               */
/* ------------------------------------------------------------------ */

static int rd_register_add(repolib_repository_t *r, const package_t *pkg, unsigned flags)
{
    repolib_package_record_t *record = NULL;
    repolib_version_node_t *node = NULL;
    int rc;

    if (repolib_repository_record_find(r, pkg->name, &record) != REPOLIB_OK || !record) {
        rc = repolib_repository_record_add(r, pkg->name, &record);
        if (rc != REPOLIB_OK) {
            return rc;
        }
    }
    rc = repolib_version_node_create(pkg, flags, &node);
    if (rc == REPOLIB_OK) {
        rc = repolib_version_line_insert_sorted(record, node);
        if (rc != REPOLIB_OK) {
            repolib_version_node_free(node);
        }
    }
    return rc;
}

static int rd_group_attr_cb(void *ctx, const char *key, const char *value)
{
    return repolib_repository_attr_set((repolib_repository_t *)ctx, key, value) == REPOLIB_OK
               ? 0
               : -1;
}

static int rd_register_new(rd_repo_t *repo, repolib_repository_t **out)
{
    repolib_repository_t *r = NULL;
    size_t i;
    int rc = repolib_repository_create(repo->cfg.name, &r);

    *out = NULL;
    if (rc != REPOLIB_OK) {
        return rc;
    }
    repolib_repository_set_parser(r, repo->module->parser);
    repolib_repository_attr_set(r, "name", repo->cfg.name);
    for (i = 0; i < repo->cfg.nattrs; i++) {
        repolib_repository_attr_add(r, repo->cfg.keys[i], repo->cfg.values[i]);
    }
    /* meta groups -> groups / group.<id>.* attributes (see repoctld.h) */
    (void)rd_group_attrs(&repo->cfg, rd_group_attr_cb, r);
    *out = r;
    return REPOLIB_OK;
}

/* Caller holds the read lock (or is the repository's runner). */
int rd_repo_build(rd_repo_t *repo, int include_disabled, repolib_repository_t **out)
{
    repolib_repository_t *r = NULL;
    size_t i;
    int rc = rd_register_new(repo, &r);

    *out = NULL;
    if (rc != REPOLIB_OK) {
        return rc;
    }
    for (i = 0; i < repo->nentries && rc == REPOLIB_OK; i++) {
        rd_entry_t *e = &repo->entries[i];

        if (!e->valid || (e->disabled && !include_disabled)) {
            continue;
        }
        /* the records own the packages; the register only borrows them */
        rc = rd_register_add(r, &e->pkg, REPOLIB_ENTRY_BORROW_PACKAGE);
    }
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(r);
        return rc;
    }
    *out = r;
    return REPOLIB_OK;
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */
/* ------------------------------------------------------------------ */

typedef struct rd_temp {
    package_t *items;
    size_t n;
} rd_temp_t;

static package_t *rd_temp_add(rd_temp_t *t, package_t pkg)
{
    package_t *grown = (package_t *)realloc(t->items, (t->n + 1) * sizeof(*grown));

    if (!grown) {
        packlib_package_destroy(&pkg);
        return NULL;
    }
    t->items = grown;
    t->items[t->n] = pkg;
    return &t->items[t->n++];
}

static void rd_temp_free(rd_temp_t *t)
{
    size_t i;

    for (i = 0; i < t->n; i++) {
        packlib_package_destroy(&t->items[i]);
    }
    free(t->items);
    memset(t, 0, sizeof(*t));
}

/*
 * Package handed to the module for one record:
 *   - the record itself when it is complete or carries segments;
 *   - otherwise the file is parsed again just for this render;
 *   - aliases are attached to a temporary copy (docker: extra tags).
 * Temporary packages are kept in `t` (pointers stay valid: index based).
 */
static int rd_render_package(rd_repo_t *repo, const rd_entry_t *e, int full, rd_temp_t *t,
                             size_t *slot, int *temp)
{
    size_t k;
    int has_alias = packlib_package_attr_count(&e->pkg, REPOLIB_ATTR_ALIAS) > 0;
    package_t pkg;

    *temp = 0;
    for (k = 0; !has_alias && k < repo->naliases; k++) {
        has_alias = !strcmp(repo->aliases[k].name, e->dir_name) &&
                    !strcmp(repo->aliases[k].version, e->dir_version);
    }
    if (!e->full && (full || packlib_package_attr_count(&e->pkg, REPOLIB_ATTR_SEGMENT) == 0)) {
        char *abspath = rd_join(repo->cfg.path, e->relpath);
        char size[32];

        if (!abspath) {
            return -1;
        }
        pkg = packlib_package_fload(repo->module->parser, abspath);
        free(abspath);
        if (!pkg.name || !*pkg.name) {
            packlib_package_destroy(&pkg);
            pkg = packlib_package_clone(&e->pkg);
        } else {
            snprintf(size, sizeof(size), "%llu", e->size);
            packlib_package_attr_set(&pkg, REPOLIB_ATTR_LOCATION, e->relpath);
            packlib_package_attr_set(&pkg, REPOLIB_ATTR_FILE_SIZE, size);
        }
    } else if (has_alias) {
        pkg = packlib_package_clone(&e->pkg);
    } else {
        return 0;
    }
    packlib_package_attr_remove(&pkg, REPOLIB_ATTR_ALIAS);
    for (k = 0; k < repo->naliases; k++) {
        if (!strcmp(repo->aliases[k].name, e->dir_name) &&
            !strcmp(repo->aliases[k].version, e->dir_version)) {
            packlib_package_attr_add(&pkg, REPOLIB_ATTR_ALIAS, repo->aliases[k].alias);
        }
    }
    if (!rd_temp_add(t, pkg)) {
        return -1;
    }
    *slot = t->n - 1;
    *temp = 1;
    return 0;
}

/*
 * After a render the records are replaced by what the new metadata says
 * (compact, with fresh segments): the in-memory state is exactly what can
 * be re-derived from the final artifacts.
 */
static void rd_records_refresh(rd_repo_t *repo)
{
    repolib_repository_t *index = NULL;
    rd_known_t *known = NULL;
    size_t nknown = 0;
    package_t *fresh;
    size_t i;

    if (repo->module->has_index &&
        repolib_repository_index(repo->module->parser, repo->cfg.path, &index) == REPOLIB_OK) {
        rd_known_collect(index, &known, &nknown);
    }
    fresh = (package_t *)calloc(repo->nentries ? repo->nentries : 1, sizeof(*fresh));
    if (!fresh) {
        free(known);
        repolib_repository_destroy(index);
        return;
    }
    for (i = 0; i < repo->nentries; i++) {
        rd_entry_t *e = &repo->entries[i];
        rd_known_t *k;

        if (!e->valid) {
            continue;
        }
        k = e->disabled ? NULL : rd_known_find(known, nknown, e->relpath);
        if (k) {
            fresh[i] = packlib_package_clone(k->package);
            if (!fresh[i].name) {
                packlib_package_destroy(&fresh[i]);
            }
        } else if (e->full) {
            rd_pkg_slim(&e->pkg, &fresh[i]);
        }
    }
    pthread_rwlock_wrlock(&repo->lock);
    for (i = 0; i < repo->nentries; i++) {
        if (fresh[i].name) {
            package_t old = repo->entries[i].pkg;
            repo->entries[i].pkg = fresh[i];
            repo->entries[i].full = 0;
            fresh[i] = old;      /* destroyed below, outside the lock */
        } else {
            memset(&fresh[i], 0, sizeof(fresh[i]));
        }
    }
    pthread_rwlock_unlock(&repo->lock);
    for (i = 0; i < repo->nentries; i++) {
        packlib_package_destroy(&fresh[i]);
    }
    free(fresh);
    free(known);
    repolib_repository_destroy(index);
}

int rd_repo_render(rd_daemon_t *d, rd_repo_t *repo, int full, char **error)
{
    repolib_repository_t *r = NULL;
    repolib_bundle_t *bundle = NULL;
    rd_temp_t temp;
    size_t *slots = NULL;
    int *is_temp = NULL;
    char *data = NULL;
    size_t size = 0;
    size_t written = 0;
    size_t i;
    size_t count = 0;
    long long t0 = rd_mono_ms();
    int rc;

    memset(&temp, 0, sizeof(temp));
    /* runner context: records are stable (only this thread changes them) */
    rd_repo_resolve_pending(repo);
    rc = rd_register_new(repo, &r);
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_attr_set(r, REPOLIB_ATTR_RENDER_BASE, full ? "" : repo->cfg.path);
    }
    slots = (size_t *)calloc(repo->nentries ? repo->nentries : 1, sizeof(*slots));
    is_temp = (int *)calloc(repo->nentries ? repo->nentries : 1, sizeof(*is_temp));
    if (!slots || !is_temp) {
        rc = REPOLIB_ERR_NOMEM;
    }
    /* temporaries first (realloc moves them), then register them */
    for (i = 0; rc == REPOLIB_OK && i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        if (!e->valid || e->disabled) {
            continue;
        }
        if (rd_render_package(repo, e, full, &temp, &slots[i], &is_temp[i]) != 0) {
            rc = REPOLIB_ERR_NOMEM;
        }
    }
    for (i = 0; rc == REPOLIB_OK && i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        if (!e->valid || e->disabled) {
            continue;
        }
        rc = rd_register_add(r, is_temp[i] ? &temp.items[slots[i]] : &e->pkg,
                             REPOLIB_ENTRY_BORROW_PACKAGE);
        count++;
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_render(repo->module->parser, r, NULL, &size, &data);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_mload(data, size, &bundle);
    }
    repolib_render_free(data);
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_fflush(bundle, repo->cfg.path, 0, &written);
    }
    repolib_bundle_destroy(bundle);
    repolib_repository_destroy(r);
    rd_temp_free(&temp);
    free(slots);
    free(is_temp);
    pthread_mutex_lock(&d->mu);
    if (rc == REPOLIB_OK) {
        repo->rendered_at = rd_now_ms();
        repo->render_ms = rd_mono_ms() - t0;
        repo->render_written = written;
        repo->renders++;
        free(repo->error);
        repo->error = NULL;
    } else {
        free(repo->error);
        if (asprintf(&repo->error, "render failed: %s", repolib_strerror(rc)) < 0) {
            repo->error = NULL;
        }
    }
    pthread_mutex_unlock(&d->mu);
    if (rc != REPOLIB_OK) {
        if (error && asprintf(error, "render failed: %s", repolib_strerror(rc)) < 0) {
            *error = NULL;
        }
        return -1;
    }
    rd_records_refresh(repo);
    rd_log(RD_LOG_INFO, "%s: metadata %srendered in %lld ms (%zu packages, %zu files changed)",
           repo->cfg.name, full ? "fully " : "", rd_mono_ms() - t0, count, written);
    return 0;
}

/* ------------------------------------------------------------------ */
/* modules, repositories, configuration                                */
/* ------------------------------------------------------------------ */

static rd_module_t *rd_module_open(const rd_module_cfg_t *mc, char **error)
{
    rd_module_t *m = (rd_module_t *)calloc(1, sizeof(*m));
    const char *name;

    if (!m) {
        return NULL;
    }
    m->name = strdup(mc->name);
    m->path = strdup(mc->path);
    m->parser = packlib_module_fload(mc->path);
    if (!m->parser || !m->name || !m->path) {
        const char *why = dlerror();
        if (error && asprintf(error, "cannot load module %s from %s: %s", mc->name, mc->path,
                              why ? why : "missing required symbols") < 0) {
            *error = NULL;
        }
        packlib_module_unload(m->parser);
        free(m->name);
        free(m->path);
        free(m);
        return NULL;
    }
    m->has_index = repolib_module_has_index(m->parser);
    m->has_import = repolib_module_has_import(m->parser);
    m->refs = 1;
    name = packlib_module_name(m->parser);
    rd_log(RD_LOG_INFO, "module %s loaded from %s (%s%s%s)", mc->name, mc->path,
           name ? name : "unnamed", m->has_index ? ", index" : "",
           m->has_import ? ", import" : "");
    return m;
}

/* d->mu held */
static void rd_module_unref(rd_module_t *m)
{
    if (m && --m->refs == 0) {
        packlib_module_unload(m->parser);
        free(m->name);
        free(m->path);
        free(m);
    }
}

static rd_repo_t *rd_repo_new(const rd_repo_cfg_t *cfg, rd_module_t *module)
{
    rd_repo_t *repo = (rd_repo_t *)calloc(1, sizeof(*repo));

    if (!repo) {
        return NULL;
    }
    if (rd_repo_cfg_copy(cfg, &repo->cfg) != 0) {
        free(repo);
        return NULL;
    }
    __atomic_store_n(&repo->count_groups, repo->cfg.ngroups, __ATOMIC_RELAXED);
    pthread_rwlock_init(&repo->lock, NULL);
    repo->module = module;
    module->refs++;
    repo->state = RD_REPO_LOADING;
    repo->refs = 1;
    return repo;
}

/* d->mu held */
void rd_repo_unref_locked(rd_repo_t *repo)
{
    if (!repo || --repo->refs) {
        return;
    }
    rd_entries_free(repo->entries, repo->nentries);
    rd_aliases_free(repo->aliases, repo->naliases);
    rd_module_unref(repo->module);
    rd_repo_cfg_free(&repo->cfg);
    pthread_rwlock_destroy(&repo->lock);
    free(repo->error);
    free(repo);
}

rd_repo_t *rd_repo_get(rd_daemon_t *d, const char *name)
{
    rd_repo_t *found = NULL;
    size_t i;

    if (!name) {
        return NULL;
    }
    pthread_mutex_lock(&d->mu);
    for (i = 0; i < d->nrepos; i++) {
        if (!strcmp(d->repos[i]->cfg.name, name)) {
            found = d->repos[i];
            found->refs++;
            break;
        }
    }
    pthread_mutex_unlock(&d->mu);
    return found;
}

void rd_repo_put(rd_daemon_t *d, rd_repo_t *repo)
{
    if (!repo) {
        return;
    }
    pthread_mutex_lock(&d->mu);
    rd_repo_unref_locked(repo);
    pthread_mutex_unlock(&d->mu);
}

rd_config_t *rd_cfg_get(rd_daemon_t *d)
{
    rd_config_t *cfg;

    pthread_mutex_lock(&d->mu);
    cfg = d->cfg;
    if (cfg) {
        cfg->refs++;
    }
    pthread_mutex_unlock(&d->mu);
    return cfg;
}

static void rd_cfg_destroy(rd_config_t *cfg)
{
    rd_config_free(cfg);
    free(cfg);
}

void rd_cfg_put(rd_daemon_t *d, rd_config_t *cfg)
{
    int destroy = 0;

    if (!cfg) {
        return;
    }
    pthread_mutex_lock(&d->mu);
    destroy = --cfg->refs == 0 && cfg != d->cfg;
    pthread_mutex_unlock(&d->mu);
    if (destroy) {
        rd_cfg_destroy(cfg);
    }
}

const char *rd_repo_state_str(rd_repo_state_t state)
{
    switch (state) {
    case RD_REPO_LOADING: return "loading";
    case RD_REPO_READY: return "ready";
    case RD_REPO_ERROR: return "error";
    }
    return "?";
}

int rd_repo_wait_ready(rd_daemon_t *d, rd_repo_t *repo, unsigned timeout_s)
{
    struct timespec deadline;
    int rc = 0;

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout_s ? (time_t)timeout_s : 3600;
    pthread_mutex_lock(&d->mu);
    while (repo->state == RD_REPO_LOADING && !repo->removed && !d->stopping) {
        if (pthread_cond_timedwait(&d->cv, &d->mu, &deadline) == ETIMEDOUT) {
            rc = -1;
            break;
        }
    }
    if (repo->removed || d->stopping) {
        rc = -1;
    }
    pthread_mutex_unlock(&d->mu);
    return rc;
}

static rd_config_t *rd_config_new(const char *path, char **error)
{
    rd_config_t *cfg = (rd_config_t *)calloc(1, sizeof(*cfg));

    if (!cfg) {
        return NULL;
    }
    if (rd_config_load(path, cfg, error) != 0) {
        free(cfg);
        return NULL;
    }
    cfg->refs = 0;
    return cfg;
}

int rd_daemon_open(rd_daemon_t *d, const char *config_path, char **error)
{
    rd_config_t *cfg;
    size_t i;

    memset(d, 0, sizeof(*d));
    d->lock_fd = -1;
    d->started = rd_now_ms();
    d->next_job = 1;
    cfg = rd_config_new(config_path, error);
    if (!cfg) {
        return -1;
    }
    d->config_path = strdup(cfg->file ? cfg->file : config_path);
    rd_log_set_level(cfg->log_level);
    if (rd_mkdirs(cfg->root, 0755) != 0) {
        if (error && asprintf(error, "cannot create root %s: %s", cfg->root,
                              strerror(errno)) < 0) {
            *error = NULL;
        }
        rd_cfg_destroy(cfg);
        free(d->config_path);
        return -1;
    }
    /* one writer per root: an advisory lock on the root directory itself */
    d->lock_fd = open(cfg->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d->lock_fd < 0 || flock(d->lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (error && asprintf(error, "root %s is locked by another repoctld", cfg->root) < 0) {
            *error = NULL;
        }
        if (d->lock_fd >= 0) {
            close(d->lock_fd);
        }
        rd_cfg_destroy(cfg);
        free(d->config_path);
        return -1;
    }
    pthread_mutex_init(&d->mu, NULL);
    pthread_cond_init(&d->cv, NULL);
    d->cfg = cfg;
    d->modules = (rd_module_t **)calloc(cfg->nmodules ? cfg->nmodules : 1, sizeof(rd_module_t *));
    d->repos = (rd_repo_t **)calloc(cfg->nrepos ? cfg->nrepos : 1, sizeof(rd_repo_t *));
    if (!d->modules || !d->repos) {
        rd_daemon_close(d);
        return -1;
    }
    for (i = 0; i < cfg->nmodules; i++) {
        rd_module_t *m = rd_module_open(&cfg->modules[i], error);
        if (!m) {
            rd_daemon_close(d);
            return -1;
        }
        d->modules[d->nmodules++] = m;
    }
    for (i = 0; i < cfg->nrepos; i++) {
        rd_module_t *m = NULL;
        size_t k;
        rd_repo_t *repo;

        for (k = 0; k < d->nmodules; k++) {
            if (!strcmp(d->modules[k]->name, cfg->repos[i].format)) {
                m = d->modules[k];
            }
        }
        if (!m) {
            if (error && asprintf(error, "repository %s: no module \"%s\"", cfg->repos[i].name,
                                  cfg->repos[i].format) < 0) {
                *error = NULL;
            }
            rd_daemon_close(d);
            return -1;
        }
        repo = rd_repo_new(&cfg->repos[i], m);
        if (!repo) {
            rd_daemon_close(d);
            return -1;
        }
        d->repos[d->nrepos++] = repo;
    }
    return 0;
}

void rd_daemon_close(rd_daemon_t *d)
{
    size_t i;
    rd_job_t *j;

    pthread_mutex_lock(&d->mu);
    for (i = 0; i < d->nrepos; i++) {
        d->repos[i]->removed = 1;
        rd_repo_unref_locked(d->repos[i]);
    }
    free(d->repos);
    d->repos = NULL;
    d->nrepos = 0;
    j = d->jobs;
    while (j) {
        rd_job_t *next = j->next;
        size_t k;
        rd_repo_unref_locked(j->repo);
        for (k = 0; k < j->nargs; k++) {
            free(j->args[k]);
        }
        free(j->args);
        free(j->repo_name);
        free(j->peer);
        free(j->code);
        free(j->message);
        free(j->body);
        free(j);
        j = next;
    }
    d->jobs = d->jobs_tail = NULL;
    for (i = 0; i < d->nmodules; i++) {
        rd_module_unref(d->modules[i]);
    }
    free(d->modules);
    d->modules = NULL;
    d->nmodules = 0;
    pthread_mutex_unlock(&d->mu);
    if (d->lock_fd >= 0) {
        close(d->lock_fd);
    }
    if (d->cfg) {
        rd_cfg_destroy(d->cfg);
    }
    free(d->config_path);
    pthread_cond_destroy(&d->cv);
    pthread_mutex_destroy(&d->mu);
    memset(d, 0, sizeof(*d));
}

int rd_daemon_reload(rd_daemon_t *d, const char *want, unsigned long long *load_job,
                     char **error)
{
    rd_config_t *cfg;
    rd_config_t *old_cfg;
    rd_module_t **mods = NULL;
    size_t nmods = 0;
    rd_repo_t **repos = NULL;
    size_t nrepos = 0;
    rd_repo_t **fresh = NULL;      /* new repositories that need a LOAD job */
    size_t nfresh = 0;
    rd_repo_t **rerender = NULL;   /* kept repositories whose attributes changed */
    size_t nrerender = 0;
    rd_module_t **old_mods;
    size_t old_nmods;
    rd_repo_t **old_repos;
    size_t old_nrepos;
    size_t i;
    size_t k;

    if (load_job) {
        *load_job = 0;
    }
    cfg = rd_config_new(d->config_path, error);
    if (!cfg) {
        return -1;
    }
    if (strcmp(cfg->root, d->cfg->root) || strcmp(cfg->socket, d->cfg->socket)) {
        rd_log(RD_LOG_WARN, "root/socket changes need a restart; keeping %s and %s",
               d->cfg->root, d->cfg->socket);
        free(cfg->root);
        free(cfg->socket);
        cfg->root = strdup(d->cfg->root);
        cfg->socket = strdup(d->cfg->socket);
    }
    mods = (rd_module_t **)calloc(cfg->nmodules ? cfg->nmodules : 1, sizeof(*mods));
    repos = (rd_repo_t **)calloc(cfg->nrepos ? cfg->nrepos : 1, sizeof(*repos));
    fresh = (rd_repo_t **)calloc(cfg->nrepos ? cfg->nrepos : 1, sizeof(*fresh));
    rerender = (rd_repo_t **)calloc(cfg->nrepos ? cfg->nrepos : 1, sizeof(*rerender));
    if (!mods || !repos || !fresh || !rerender) {
        goto fail;
    }
    /* modules: keep loaded instances when name and path are unchanged */
    for (i = 0; i < cfg->nmodules; i++) {
        rd_module_t *m = NULL;

        pthread_mutex_lock(&d->mu);
        for (k = 0; k < d->nmodules; k++) {
            if (!strcmp(d->modules[k]->name, cfg->modules[i].name) &&
                !strcmp(d->modules[k]->path, cfg->modules[i].path)) {
                m = d->modules[k];
                m->refs++;
            }
        }
        pthread_mutex_unlock(&d->mu);
        if (!m) {
            m = rd_module_open(&cfg->modules[i], error);
        }
        if (!m) {
            goto fail;
        }
        mods[nmods++] = m;
    }
    /* repositories: keep the runtime (records!) when name/format/path/module match */
    for (i = 0; i < cfg->nrepos; i++) {
        const rd_repo_cfg_t *rc = &cfg->repos[i];
        rd_module_t *m = NULL;
        rd_repo_t *keep = NULL;

        for (k = 0; k < nmods; k++) {
            if (!strcmp(mods[k]->name, rc->format)) {
                m = mods[k];
            }
        }
        if (!m) {
            if (error && asprintf(error, "repository %s: no module \"%s\"", rc->name,
                                  rc->format) < 0) {
                *error = NULL;
            }
            goto fail;
        }
        if (rd_mkdirs(rc->path, 0755) != 0) {
            if (error && asprintf(error, "cannot create %s: %s", rc->path, strerror(errno)) < 0) {
                *error = NULL;
            }
            goto fail;
        }
        pthread_mutex_lock(&d->mu);
        for (k = 0; k < d->nrepos; k++) {
            rd_repo_t *o = d->repos[k];
            if (!strcmp(o->cfg.name, rc->name) && !strcmp(o->cfg.format, rc->format) &&
                !strcmp(o->cfg.path, rc->path) && o->module == m) {
                keep = o;
                keep->refs++;
            }
        }
        pthread_mutex_unlock(&d->mu);
        if (keep) {
            if (!rd_repo_cfg_same(&keep->cfg, rc)) {
                rd_repo_cfg_t copy;
                if (rd_repo_cfg_copy(rc, &copy) == 0) {
                    int attrs_changed = !rd_repo_cfg_attrs_equal(&keep->cfg, rc);
                    pthread_rwlock_wrlock(&keep->lock);
                    {
                        rd_repo_cfg_t prev = keep->cfg;
                        keep->cfg = copy;
                        __atomic_store_n(&keep->count_groups, copy.ngroups, __ATOMIC_RELAXED);
                        pthread_rwlock_unlock(&keep->lock);
                        rd_repo_cfg_free(&prev);
                    }
                    if (attrs_changed) {
                        rerender[nrerender++] = keep;
                    }
                }
            }
            repos[nrepos++] = keep;
        } else {
            rd_repo_t *repo = rd_repo_new(rc, m);
            if (!repo) {
                goto fail;
            }
            repos[nrepos++] = repo;
            fresh[nfresh++] = repo;
        }
    }
    /* swap */
    pthread_mutex_lock(&d->mu);
    old_mods = d->modules;
    old_nmods = d->nmodules;
    old_repos = d->repos;
    old_nrepos = d->nrepos;
    d->modules = mods;
    d->nmodules = nmods;
    d->repos = repos;
    d->nrepos = nrepos;
    old_cfg = d->cfg;
    d->cfg = cfg;
    for (i = 0; i < old_nrepos; i++) {
        int kept = 0;
        for (k = 0; k < nrepos; k++) {
            kept |= repos[k] == old_repos[i];
        }
        if (!kept) {
            old_repos[i]->removed = 1;
            rd_log(RD_LOG_INFO, "repository %s removed from the configuration",
                   old_repos[i]->cfg.name);
        }
        rd_repo_unref_locked(old_repos[i]);
    }
    for (i = 0; i < old_nmods; i++) {
        rd_module_unref(old_mods[i]);
    }
    if (old_cfg->refs == 0) {
        rd_cfg_destroy(old_cfg);
    }
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
    free(old_repos);
    free(old_mods);
    rd_log_set_level(cfg->log_level);
    for (i = 0; i < nfresh; i++) {
        unsigned long long id = rd_job_submit(d, RD_JOB_LOAD, fresh[i], NULL, 0, "reload");
        if (want && load_job && !strcmp(fresh[i]->cfg.name, want)) {
            *load_job = id;
        }
    }
    for (i = 0; i < nrerender; i++) {
        /* attributes (incl. meta groups) changed: segments may not be reused */
        char **args = (char **)calloc(1, sizeof(char *));
        unsigned long long id;

        if (args && !(args[0] = strdup("full"))) {
            free(args);
            args = NULL;
        }
        id = rd_job_submit(d, RD_JOB_RENDER, rerender[i], args, args ? 1 : 0, "reload");
        if (want && load_job && !strcmp(rerender[i]->cfg.name, want)) {
            *load_job = id;
        }
    }
    free(fresh);
    free(rerender);
    return 0;

fail:
    pthread_mutex_lock(&d->mu);
    for (i = 0; i < nrepos; i++) {
        rd_repo_unref_locked(repos[i]);
    }
    for (i = 0; i < nmods; i++) {
        rd_module_unref(mods[i]);
    }
    pthread_mutex_unlock(&d->mu);
    free(mods);
    free(repos);
    free(fresh);
    free(rerender);
    rd_cfg_destroy(cfg);
    return -1;
}
