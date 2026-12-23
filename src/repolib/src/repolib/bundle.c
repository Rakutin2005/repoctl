#define _GNU_SOURCE
#include "repolib/bundle.h"

#include "internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

struct repolib_bundle {
    repolib_bundle_entry_t *entries;
    size_t count;
    size_t capacity;
};

static const char rp_bundle_magic[8] = { 'R', 'P', 'L', 'B', 'N', 'D', 'L', '1' };

/* ------------------------------------------------------------------ */
/* construction                                                        */
/* ------------------------------------------------------------------ */

int repolib_bundle_create(repolib_bundle_t **out)
{
    if (!out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = (repolib_bundle_t *)calloc(1, sizeof(**out));
    return *out ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

static void rp_entry_free(repolib_bundle_entry_t *e)
{
    free(e->path);
    free(e->data);
    free(e->target);
    memset(e, 0, sizeof(*e));
}

void repolib_bundle_destroy(repolib_bundle_t *bundle)
{
    size_t i;

    if (!bundle) {
        return;
    }
    for (i = 0; i < bundle->count; i++) {
        rp_entry_free(&bundle->entries[i]);
    }
    free(bundle->entries);
    free(bundle);
}

int repolib_bundle_path_valid(const char *path)
{
    const char *p = path;

    if (!path || !*path || *path == '/') {
        return 0;
    }
    while (*p) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);

        if (len == 0 || (len == 1 && p[0] == '.') ||
            (len == 2 && p[0] == '.' && p[1] == '.')) {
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
    return strchr(path, '\n') == NULL && strchr(path, '\r') == NULL;
}

static repolib_bundle_entry_t *rp_bundle_push(repolib_bundle_t *bundle,
                                              repolib_bundle_kind_t kind,
                                              const char *path)
{
    repolib_bundle_entry_t *e;
    void *grown;

    grown = rp_grow(bundle->entries, &bundle->capacity, bundle->count + 1,
                    sizeof(*bundle->entries));
    if (!grown) {
        return NULL;
    }
    bundle->entries = (repolib_bundle_entry_t *)grown;
    e = &bundle->entries[bundle->count];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->path = rp_strdup(path);
    if (!e->path) {
        return NULL;
    }
    bundle->count++;
    return e;
}

int repolib_bundle_add_file_take(repolib_bundle_t *bundle, const char *path,
                                 void *data, size_t size, unsigned mode)
{
    repolib_bundle_entry_t *e;

    if (!bundle || !repolib_bundle_path_valid(path) || (size && !data)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    e = rp_bundle_push(bundle, REPOLIB_BUNDLE_FILE, path);
    if (!e) {
        return REPOLIB_ERR_NOMEM;
    }
    e->data = (unsigned char *)data;
    e->size = size;
    e->mode = mode ? mode : 0644;
    return REPOLIB_OK;
}

int repolib_bundle_add_file(repolib_bundle_t *bundle, const char *path,
                            const void *data, size_t size, unsigned mode)
{
    unsigned char *copy;
    int rc;

    if (!bundle || !repolib_bundle_path_valid(path) || (size && !data)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    copy = (unsigned char *)malloc(size ? size : 1);
    if (!copy) {
        return REPOLIB_ERR_NOMEM;
    }
    if (size) {
        memcpy(copy, data, size);
    }
    rc = repolib_bundle_add_file_take(bundle, path, copy, size, mode);
    if (rc != REPOLIB_OK) {
        free(copy);
    }
    return rc;
}

/* A relative symlink target must not leave the root from the link's dir. */
static int rp_link_target_valid(const char *path, const char *target)
{
    long depth = 0;
    const char *p;

    if (!target || !*target || *target == '/' || strchr(target, '\n')) {
        return 0;
    }
    for (p = path; *p; p++) {
        if (*p == '/') {
            depth++;
        }
    }
    p = target;
    while (*p) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);

        if (len == 2 && p[0] == '.' && p[1] == '.') {
            depth--;
            if (depth < 0) {
                return 0;
            }
        } else if (len && !(len == 1 && p[0] == '.')) {
            depth++;
        }
        p += len;
        if (*p == '/') {
            p++;
        }
    }
    return 1;
}

int repolib_bundle_add_link(repolib_bundle_t *bundle, const char *path,
                            const char *target)
{
    repolib_bundle_entry_t *e;

    if (!bundle || !repolib_bundle_path_valid(path) ||
        !rp_link_target_valid(path, target)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    e = rp_bundle_push(bundle, REPOLIB_BUNDLE_LINK, path);
    if (!e) {
        return REPOLIB_ERR_NOMEM;
    }
    e->target = rp_strdup(target);
    if (!e->target) {
        bundle->count--;
        rp_entry_free(e);
        return REPOLIB_ERR_NOMEM;
    }
    return REPOLIB_OK;
}

int repolib_bundle_add_range(repolib_bundle_t *bundle, const char *path,
                             const char *source, unsigned long long offset,
                             unsigned long long length)
{
    repolib_bundle_entry_t *e;

    if (!bundle || !repolib_bundle_path_valid(path) ||
        !repolib_bundle_path_valid(source)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    e = rp_bundle_push(bundle, REPOLIB_BUNDLE_RANGE, path);
    if (!e) {
        return REPOLIB_ERR_NOMEM;
    }
    e->target = rp_strdup(source);
    if (!e->target) {
        bundle->count--;
        rp_entry_free(e);
        return REPOLIB_ERR_NOMEM;
    }
    e->offset = offset;
    e->length = length;
    return REPOLIB_OK;
}

int repolib_bundle_add_keep(repolib_bundle_t *bundle, const char *path)
{
    if (!bundle || !repolib_bundle_path_valid(path)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    return rp_bundle_push(bundle, REPOLIB_BUNDLE_KEEP, path) ? REPOLIB_OK
                                                             : REPOLIB_ERR_NOMEM;
}

int repolib_bundle_add_prune(repolib_bundle_t *bundle, const char *dir)
{
    if (!bundle || !repolib_bundle_path_valid(dir)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    return rp_bundle_push(bundle, REPOLIB_BUNDLE_PRUNE, dir) ? REPOLIB_OK
                                                             : REPOLIB_ERR_NOMEM;
}

size_t repolib_bundle_count(const repolib_bundle_t *bundle)
{
    return bundle ? bundle->count : 0;
}

const repolib_bundle_entry_t *repolib_bundle_entry(const repolib_bundle_t *bundle,
                                                   size_t index)
{
    return bundle && index < bundle->count ? &bundle->entries[index] : NULL;
}

long repolib_bundle_find(const repolib_bundle_t *bundle, const char *path)
{
    size_t i;

    if (!bundle || !path) {
        return -1;
    }
    for (i = 0; i < bundle->count; i++) {
        if (bundle->entries[i].kind != REPOLIB_BUNDLE_PRUNE &&
            !strcmp(bundle->entries[i].path, path)) {
            return (long)i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* serialization                                                       */
/* ------------------------------------------------------------------ */

typedef struct rp_buf {
    char *data;
    size_t used;
    size_t cap;
} rp_buf_t;

static int rp_buf_put(rp_buf_t *b, const void *data, size_t size)
{
    if (b->used + size < b->used) {
        return REPOLIB_ERR_NOMEM;
    }
    if (b->used + size > b->cap) {
        void *grown = rp_grow(b->data, &b->cap, b->used + size, 1);
        if (!grown) {
            return REPOLIB_ERR_NOMEM;
        }
        b->data = (char *)grown;
    }
    if (size) {
        memcpy(b->data + b->used, data, size);
    }
    b->used += size;
    return REPOLIB_OK;
}

static int rp_buf_u64(rp_buf_t *b, unsigned long long v)
{
    int i;

    for (i = 0; i < 8; i++) {
        unsigned char byte = (unsigned char)(v >> (8 * i));
        int rc = rp_buf_put(b, &byte, 1);
        if (rc != REPOLIB_OK) {
            return rc;
        }
    }
    return REPOLIB_OK;
}

static int rp_buf_str(rp_buf_t *b, const char *s, size_t len)
{
    int rc = rp_buf_u64(b, len);
    return rc == REPOLIB_OK ? rp_buf_put(b, s, len) : rc;
}

int repolib_bundle_mflush(const repolib_bundle_t *bundle, size_t *size, char **data)
{
    rp_buf_t b;
    size_t i;
    int rc;

    if (!bundle || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    memset(&b, 0, sizeof(b));
    rc = rp_buf_put(&b, rp_bundle_magic, sizeof(rp_bundle_magic));
    if (rc == REPOLIB_OK) {
        rc = rp_buf_u64(&b, bundle->count);
    }
    for (i = 0; rc == REPOLIB_OK && i < bundle->count; i++) {
        const repolib_bundle_entry_t *e = &bundle->entries[i];
        unsigned char kind = (unsigned char)e->kind;

        rc = rp_buf_put(&b, &kind, 1);
        if (rc == REPOLIB_OK) {
            rc = rp_buf_str(&b, e->path, strlen(e->path));
        }
        if (rc != REPOLIB_OK) {
            break;
        }
        switch (e->kind) {
        case REPOLIB_BUNDLE_FILE:
            rc = rp_buf_u64(&b, e->mode);
            if (rc == REPOLIB_OK) {
                rc = rp_buf_str(&b, (const char *)e->data, e->size);
            }
            break;
        case REPOLIB_BUNDLE_LINK:
            rc = rp_buf_str(&b, e->target, strlen(e->target));
            break;
        case REPOLIB_BUNDLE_RANGE:
            rc = rp_buf_str(&b, e->target, strlen(e->target));
            if (rc == REPOLIB_OK) {
                rc = rp_buf_u64(&b, e->offset);
            }
            if (rc == REPOLIB_OK) {
                rc = rp_buf_u64(&b, e->length);
            }
            break;
        case REPOLIB_BUNDLE_PRUNE:
        case REPOLIB_BUNDLE_KEEP:
            break;
        }
    }
    if (rc != REPOLIB_OK) {
        free(b.data);
        return rc;
    }
    *size = b.used;
    *data = b.data;
    return REPOLIB_OK;
}

void repolib_bundle_mflush_free(char *data)
{
    free(data);
}

typedef struct rp_reader {
    const unsigned char *p;
    size_t left;
} rp_reader_t;

static int rp_rd_u64(rp_reader_t *r, unsigned long long *v)
{
    int i;

    if (r->left < 8) {
        return REPOLIB_ERR_PARSE;
    }
    *v = 0;
    for (i = 0; i < 8; i++) {
        *v |= (unsigned long long)r->p[i] << (8 * i);
    }
    r->p += 8;
    r->left -= 8;
    return REPOLIB_OK;
}

static int rp_rd_bytes(rp_reader_t *r, char **out, size_t *len, int text)
{
    unsigned long long n;
    char *s;

    if (rp_rd_u64(r, &n) != REPOLIB_OK || n > r->left) {
        return REPOLIB_ERR_PARSE;
    }
    s = (char *)malloc((size_t)n + 1);
    if (!s) {
        return REPOLIB_ERR_NOMEM;
    }
    memcpy(s, r->p, (size_t)n);
    s[n] = '\0';
    if (text && memchr(s, '\0', (size_t)n)) {
        free(s);
        return REPOLIB_ERR_PARSE;
    }
    r->p += n;
    r->left -= (size_t)n;
    *out = s;
    if (len) {
        *len = (size_t)n;
    }
    return REPOLIB_OK;
}

int repolib_bundle_mload(const char *data, size_t size, repolib_bundle_t **out)
{
    rp_reader_t r;
    unsigned long long count;
    unsigned long long i;
    repolib_bundle_t *bundle;
    int rc;

    if (!data || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (size < sizeof(rp_bundle_magic) ||
        memcmp(data, rp_bundle_magic, sizeof(rp_bundle_magic))) {
        return REPOLIB_ERR_PARSE;
    }
    r.p = (const unsigned char *)data + sizeof(rp_bundle_magic);
    r.left = size - sizeof(rp_bundle_magic);
    if (rp_rd_u64(&r, &count) != REPOLIB_OK) {
        return REPOLIB_ERR_PARSE;
    }
    rc = repolib_bundle_create(&bundle);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    for (i = 0; i < count; i++) {
        unsigned char kind;
        char *path = NULL;
        char *blob = NULL;
        size_t blen = 0;
        unsigned long long a = 0;
        unsigned long long b = 0;

        if (r.left < 1) {
            rc = REPOLIB_ERR_PARSE;
            break;
        }
        kind = r.p[0];
        r.p++;
        r.left--;
        rc = rp_rd_bytes(&r, &path, NULL, 1);
        if (rc != REPOLIB_OK) {
            break;
        }
        switch (kind) {
        case REPOLIB_BUNDLE_FILE:
            rc = rp_rd_u64(&r, &a);
            if (rc == REPOLIB_OK) {
                rc = rp_rd_bytes(&r, &blob, &blen, 0);
            }
            if (rc == REPOLIB_OK) {
                rc = repolib_bundle_add_file_take(bundle, path, blob, blen, (unsigned)a);
                if (rc == REPOLIB_OK) {
                    blob = NULL;
                }
            }
            break;
        case REPOLIB_BUNDLE_LINK:
            rc = rp_rd_bytes(&r, &blob, NULL, 1);
            if (rc == REPOLIB_OK) {
                rc = repolib_bundle_add_link(bundle, path, blob);
            }
            break;
        case REPOLIB_BUNDLE_RANGE:
            rc = rp_rd_bytes(&r, &blob, NULL, 1);
            if (rc == REPOLIB_OK) {
                rc = rp_rd_u64(&r, &a);
            }
            if (rc == REPOLIB_OK) {
                rc = rp_rd_u64(&r, &b);
            }
            if (rc == REPOLIB_OK) {
                rc = repolib_bundle_add_range(bundle, path, blob, a, b);
            }
            break;
        case REPOLIB_BUNDLE_PRUNE:
            rc = repolib_bundle_add_prune(bundle, path);
            break;
        case REPOLIB_BUNDLE_KEEP:
            rc = repolib_bundle_add_keep(bundle, path);
            break;
        default:
            rc = REPOLIB_ERR_PARSE;
            break;
        }
        free(path);
        free(blob);
        if (rc != REPOLIB_OK) {
            break;
        }
    }
    if (rc != REPOLIB_OK) {
        repolib_bundle_destroy(bundle);
        return rc;
    }
    *out = bundle;
    return REPOLIB_OK;
}

/* ------------------------------------------------------------------ */
/* filesystem application                                              */
/* ------------------------------------------------------------------ */

static char *rp_join(const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    char *out = (char *)malloc(la + lb + 2);

    if (!out) {
        return NULL;
    }
    memcpy(out, a, la);
    out[la] = '/';
    memcpy(out + la + 1, b, lb + 1);
    return out;
}

static int rp_mkdir_parents(char *path)
{
    char *p;

    for (p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                *p = '/';
                return REPOLIB_ERR_IO;
            }
            *p = '/';
        }
    }
    return REPOLIB_OK;
}

static char *rp_temp_name(const char *dest)
{
    size_t len = strlen(dest) + sizeof(REPOLIB_BUNDLE_PROGRESS_SUFFIX);
    char *tmp = (char *)malloc(len);

    if (!tmp) {
        return NULL;
    }
    snprintf(tmp, len, "%s%s", dest, REPOLIB_BUNDLE_PROGRESS_SUFFIX);
    return tmp;
}

static int rp_sync_dir_of(const char *path, unsigned flags)
{
    const char *slash = strrchr(path, '/');
    char *dir;
    int fd;

    if ((flags & REPOLIB_BUNDLE_FLAG_NO_SYNC) || !slash) {
        return REPOLIB_OK;
    }
    dir = (char *)malloc((size_t)(slash - path) + 1);
    if (!dir) {
        return REPOLIB_ERR_NOMEM;
    }
    memcpy(dir, path, (size_t)(slash - path));
    dir[slash - path] = '\0';
    fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(dir);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
    return REPOLIB_OK;
}

static int rp_write_all(int fd, const unsigned char *data, size_t size)
{
    while (size) {
        ssize_t n = write(fd, data, size);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return REPOLIB_ERR_IO;
        }
        data += n;
        size -= (size_t)n;
    }
    return REPOLIB_OK;
}

/* 1 when `dest` is a regular file whose content equals data/size. */
static int rp_same_content(const char *dest, const unsigned char *data, size_t size)
{
    struct stat st;
    int fd;
    unsigned char *chunk;
    size_t off = 0;
    int same = 1;

    if (lstat(dest, &st) != 0 || !S_ISREG(st.st_mode) || (size_t)st.st_size != size) {
        return 0;
    }
    fd = open(dest, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    chunk = (unsigned char *)malloc(65536);
    if (!chunk) {
        close(fd);
        return 0;
    }
    while (off < size) {
        ssize_t n = read(fd, chunk, size - off < 65536 ? size - off : 65536);
        if (n <= 0) {
            same = 0;
            break;
        }
        if (memcmp(chunk, data + off, (size_t)n)) {
            same = 0;
            break;
        }
        off += (size_t)n;
    }
    free(chunk);
    close(fd);
    return same;
}

static int rp_apply_file(const char *dest, const repolib_bundle_entry_t *e,
                         unsigned flags, int *changed)
{
    char *tmp;
    int fd;
    int rc;

    if (rp_same_content(dest, e->data, e->size)) {
        return REPOLIB_OK;
    }
    *changed = 1;
    if (flags & REPOLIB_BUNDLE_FLAG_DRY_RUN) {
        return REPOLIB_OK;
    }
    tmp = rp_temp_name(dest);
    if (!tmp) {
        return REPOLIB_ERR_NOMEM;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
              (mode_t)(e->mode & 07777));
    if (fd < 0) {
        free(tmp);
        return REPOLIB_ERR_IO;
    }
    rc = rp_write_all(fd, e->data, e->size);
    if (rc == REPOLIB_OK && fchmod(fd, (mode_t)(e->mode & 07777)) != 0) {
        rc = REPOLIB_ERR_IO;
    }
    if (rc == REPOLIB_OK && !(flags & REPOLIB_BUNDLE_FLAG_NO_SYNC) && fsync(fd) != 0) {
        rc = REPOLIB_ERR_IO;
    }
    if (close(fd) != 0 && rc == REPOLIB_OK) {
        rc = REPOLIB_ERR_IO;
    }
    if (rc == REPOLIB_OK && rename(tmp, dest) != 0) {
        rc = REPOLIB_ERR_IO;
    }
    if (rc != REPOLIB_OK) {
        unlink(tmp);
    }
    free(tmp);
    if (rc == REPOLIB_OK) {
        rc = rp_sync_dir_of(dest, flags);
    }
    return rc;
}

static int rp_apply_link(const char *dest, const repolib_bundle_entry_t *e,
                         unsigned flags, int *changed)
{
    struct stat st;
    char *tmp;
    char *current;
    ssize_t n;
    size_t cap = strlen(e->target) + 2;

    if (lstat(dest, &st) == 0 && S_ISLNK(st.st_mode)) {
        current = (char *)malloc(cap);
        if (!current) {
            return REPOLIB_ERR_NOMEM;
        }
        n = readlink(dest, current, cap);
        if (n >= 0 && (size_t)n == cap - 2 && !memcmp(current, e->target, (size_t)n)) {
            free(current);
            return REPOLIB_OK;
        }
        free(current);
    } else if (lstat(dest, &st) == 0 && S_ISDIR(st.st_mode)) {
        return REPOLIB_ERR_CONFLICT;
    }
    *changed = 1;
    if (flags & REPOLIB_BUNDLE_FLAG_DRY_RUN) {
        return REPOLIB_OK;
    }
    tmp = rp_temp_name(dest);
    if (!tmp) {
        return REPOLIB_ERR_NOMEM;
    }
    unlink(tmp);
    if (symlink(e->target, tmp) != 0 || rename(tmp, dest) != 0) {
        unlink(tmp);
        free(tmp);
        return REPOLIB_ERR_IO;
    }
    free(tmp);
    return rp_sync_dir_of(dest, flags);
}

static int rp_apply_range(const char *root, const char *dest,
                          const repolib_bundle_entry_t *e, unsigned flags,
                          int *changed)
{
    struct stat st;
    char *src;
    char *tmp;
    unsigned char *chunk;
    int in;
    int out;
    unsigned long long left;
    int rc = REPOLIB_OK;

    if (lstat(dest, &st) == 0 && S_ISREG(st.st_mode) &&
        (unsigned long long)st.st_size == e->length) {
        return REPOLIB_OK;
    }
    *changed = 1;
    if (flags & REPOLIB_BUNDLE_FLAG_DRY_RUN) {
        return REPOLIB_OK;
    }
    src = rp_join(root, e->target);
    tmp = rp_temp_name(dest);
    chunk = (unsigned char *)malloc(1u << 20);
    if (!src || !tmp || !chunk) {
        free(src);
        free(tmp);
        free(chunk);
        return REPOLIB_ERR_NOMEM;
    }
    in = open(src, O_RDONLY | O_CLOEXEC);
    out = in >= 0 ? open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644)
                  : -1;
    if (in < 0 || out < 0 || lseek(in, (off_t)e->offset, SEEK_SET) < 0) {
        rc = REPOLIB_ERR_IO;
    }
    left = e->length;
    while (rc == REPOLIB_OK && left) {
        size_t want = left < (1u << 20) ? (size_t)left : (1u << 20);
        ssize_t n = read(in, chunk, want);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            rc = REPOLIB_ERR_IO;
            break;
        }
        rc = rp_write_all(out, chunk, (size_t)n);
        left -= (unsigned long long)n;
    }
    if (rc == REPOLIB_OK && !(flags & REPOLIB_BUNDLE_FLAG_NO_SYNC) && fsync(out) != 0) {
        rc = REPOLIB_ERR_IO;
    }
    if (in >= 0) {
        close(in);
    }
    if (out >= 0 && close(out) != 0 && rc == REPOLIB_OK) {
        rc = REPOLIB_ERR_IO;
    }
    if (rc == REPOLIB_OK && rename(tmp, dest) != 0) {
        rc = REPOLIB_ERR_IO;
    }
    if (rc != REPOLIB_OK) {
        unlink(tmp);
    }
    free(chunk);
    free(src);
    free(tmp);
    return rc;
}

static int rp_produced(const repolib_bundle_t *bundle, const char *rel)
{
    return repolib_bundle_find(bundle, rel) >= 0;
}

/* Remove files/symlinks under root/rel that the bundle did not produce. */
static int rp_prune(const repolib_bundle_t *bundle, const char *root,
                    const char *rel, unsigned flags, size_t *written)
{
    char *abs = rp_join(root, rel);
    DIR *dir;
    struct dirent *ent;
    int rc = REPOLIB_OK;

    if (!abs) {
        return REPOLIB_ERR_NOMEM;
    }
    dir = opendir(abs);
    if (!dir) {
        free(abs);
        return errno == ENOENT ? REPOLIB_OK : REPOLIB_ERR_IO;
    }
    while (rc == REPOLIB_OK && (ent = readdir(dir)) != NULL) {
        char *child_rel;
        char *child_abs;
        struct stat st;

        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) {
            continue;
        }
        child_rel = rp_join(rel, ent->d_name);
        child_abs = rp_join(abs, ent->d_name);
        if (!child_rel || !child_abs) {
            free(child_rel);
            free(child_abs);
            rc = REPOLIB_ERR_NOMEM;
            break;
        }
        if (lstat(child_abs, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                rc = rp_prune(bundle, root, child_rel, flags, written);
                if (rc == REPOLIB_OK && !(flags & REPOLIB_BUNDLE_FLAG_DRY_RUN)) {
                    (void)rmdir(child_abs); /* only succeeds when empty */
                }
            } else if (!rp_produced(bundle, child_rel)) {
                if (written) {
                    (*written)++;
                }
                if (!(flags & REPOLIB_BUNDLE_FLAG_DRY_RUN) && unlink(child_abs) != 0) {
                    rc = REPOLIB_ERR_IO;
                }
            }
        }
        free(child_rel);
        free(child_abs);
    }
    closedir(dir);
    free(abs);
    return rc;
}

int repolib_bundle_fflush(const repolib_bundle_t *bundle, const char *root,
                          unsigned flags, size_t *written)
{
    size_t i;
    struct stat st;
    int rc = REPOLIB_OK;

    if (written) {
        *written = 0;
    }
    if (!bundle || !root || !*root) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    for (i = 0; i < bundle->count && rc == REPOLIB_OK; i++) {
        const repolib_bundle_entry_t *e = &bundle->entries[i];
        char *dest;
        int changed = 0;

        if (e->kind == REPOLIB_BUNDLE_PRUNE || e->kind == REPOLIB_BUNDLE_KEEP) {
            continue;
        }
        dest = rp_join(root, e->path);
        if (!dest) {
            return REPOLIB_ERR_NOMEM;
        }
        if (!(flags & REPOLIB_BUNDLE_FLAG_DRY_RUN)) {
            rc = rp_mkdir_parents(dest);
        }
        if (rc == REPOLIB_OK) {
            switch (e->kind) {
            case REPOLIB_BUNDLE_FILE:
                rc = rp_apply_file(dest, e, flags, &changed);
                break;
            case REPOLIB_BUNDLE_LINK:
                rc = rp_apply_link(dest, e, flags, &changed);
                break;
            case REPOLIB_BUNDLE_RANGE:
                rc = rp_apply_range(root, dest, e, flags, &changed);
                break;
            case REPOLIB_BUNDLE_PRUNE:
            case REPOLIB_BUNDLE_KEEP:
                break;
            }
        }
        if (changed && written) {
            (*written)++;
        }
        free(dest);
    }
    for (i = 0; i < bundle->count && rc == REPOLIB_OK; i++) {
        if (bundle->entries[i].kind == REPOLIB_BUNDLE_PRUNE) {
            rc = rp_prune(bundle, root, bundle->entries[i].path, flags, written);
        }
    }
    return rc;
}
