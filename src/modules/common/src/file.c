#define _GNU_SOURCE
#include "repoctl_mc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

const char *mc_basename(const char *path)
{
    const char *slash = path ? strrchr(path, '/') : NULL;
    return slash ? slash + 1 : (path ? path : "");
}

int mc_read_file(const char *path, char **data, size_t *size)
{
    int fd;
    struct stat st;
    char *buf;
    size_t cap;
    size_t used = 0;

    if (!path || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *data = NULL;
    if (size) {
        *size = 0;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return errno == ENOENT ? PACKLIB_ERR_NOT_FOUND : PACKLIB_ERR_IO;
    }
    if (fstat(fd, &st) != 0) {
        close(fd);
        return PACKLIB_ERR_IO;
    }
    cap = S_ISREG(st.st_mode) && st.st_size > 0 ? (size_t)st.st_size + 1 : 65536;
    buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return PACKLIB_ERR_NOMEM;
    }
    for (;;) {
        ssize_t n;

        if (used + 1 >= cap) {
            char *grown;
            if (cap > SIZE_MAX / 2) {
                free(buf);
                close(fd);
                return PACKLIB_ERR_NOMEM;
            }
            grown = (char *)realloc(buf, cap * 2);
            if (!grown) {
                free(buf);
                close(fd);
                return PACKLIB_ERR_NOMEM;
            }
            buf = grown;
            cap *= 2;
        }
        n = read(fd, buf + used, cap - used - 1);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            close(fd);
            return PACKLIB_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    *data = buf;
    if (size) {
        *size = used;
    }
    return PACKLIB_OK;
}

static int mc_write_fd(int fd, const char *data, size_t size)
{
    while (size) {
        ssize_t n = write(fd, data, size);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return PACKLIB_ERR_IO;
        }
        data += n;
        size -= (size_t)n;
    }
    return PACKLIB_OK;
}

static char *mc_tmp_for(const char *path)
{
    size_t len = strlen(path) + sizeof(REPOLIB_BUNDLE_PROGRESS_SUFFIX);
    char *tmp = (char *)malloc(len);

    if (tmp) {
        snprintf(tmp, len, "%s%s", path, REPOLIB_BUNDLE_PROGRESS_SUFFIX);
    }
    return tmp;
}

int mc_write_file(const char *path, const void *data, size_t size)
{
    char *tmp;
    int fd;
    int rc;

    if (!path || (!data && size)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    tmp = mc_tmp_for(path);
    if (!tmp) {
        return PACKLIB_ERR_NOMEM;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        free(tmp);
        return PACKLIB_ERR_IO;
    }
    rc = mc_write_fd(fd, (const char *)data, size);
    if (rc == PACKLIB_OK && fsync(fd) != 0) {
        rc = PACKLIB_ERR_IO;
    }
    if (close(fd) != 0 && rc == PACKLIB_OK) {
        rc = PACKLIB_ERR_IO;
    }
    if (rc == PACKLIB_OK && rename(tmp, path) != 0) {
        rc = PACKLIB_ERR_IO;
    }
    if (rc != PACKLIB_OK) {
        unlink(tmp);
    }
    free(tmp);
    return rc;
}

int mc_copy_file(const char *src, const char *dst)
{
    int in;
    int out;
    char *tmp;
    char *chunk;
    int rc = PACKLIB_OK;

    if (!src || !dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    tmp = mc_tmp_for(dst);
    chunk = (char *)malloc(1u << 20);
    if (!tmp || !chunk) {
        free(tmp);
        free(chunk);
        close(in);
        return PACKLIB_ERR_NOMEM;
    }
    out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) {
        rc = PACKLIB_ERR_IO;
    }
    while (rc == PACKLIB_OK) {
        ssize_t n = read(in, chunk, 1u << 20);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            rc = PACKLIB_ERR_IO;
            break;
        }
        if (n == 0) {
            break;
        }
        rc = mc_write_fd(out, chunk, (size_t)n);
    }
    if (out >= 0) {
        if (rc == PACKLIB_OK && fsync(out) != 0) {
            rc = PACKLIB_ERR_IO;
        }
        if (close(out) != 0 && rc == PACKLIB_OK) {
            rc = PACKLIB_ERR_IO;
        }
    }
    close(in);
    if (rc == PACKLIB_OK && rename(tmp, dst) != 0) {
        rc = PACKLIB_ERR_IO;
    }
    if (rc != PACKLIB_OK) {
        unlink(tmp);
    }
    free(tmp);
    free(chunk);
    return rc;
}

long long mc_now(void)
{
    return (long long)time(NULL);
}

char *mc_rfc2822(long long when)
{
    time_t t = (time_t)when;
    struct tm tm;
    char *out = (char *)malloc(64);

    if (!out) {
        return NULL;
    }
    if (!gmtime_r(&t, &tm) || !strftime(out, 64, "%a, %d %b %Y %H:%M:%S UTC", &tm)) {
        free(out);
        return NULL;
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* streaming atomic writer                                             */
/* ------------------------------------------------------------------ */

int mc_out_open(mc_out_t *o, const char *path)
{
    if (!o || !path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(o, 0, sizeof(*o));
    o->fd = -1;
    o->path = strdup(path);
    o->tmp = mc_tmp_for(path);
    if (!o->path || !o->tmp) {
        mc_out_abort(o);
        return PACKLIB_ERR_NOMEM;
    }
    o->fd = open(o->tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (o->fd < 0) {
        mc_out_abort(o);
        return PACKLIB_ERR_IO;
    }
    return PACKLIB_OK;
}

int mc_out_write(mc_out_t *o, const void *data, size_t size)
{
    if (!o || o->fd < 0 || o->failed) {
        return PACKLIB_ERR_IO;
    }
    if (size && mc_write_fd(o->fd, (const char *)data, size) != PACKLIB_OK) {
        o->failed = 1;
        return PACKLIB_ERR_IO;
    }
    o->written += size;
    return PACKLIB_OK;
}

int mc_out_copy_range(mc_out_t *o, int fd, unsigned long long offset,
                      unsigned long long length)
{
    size_t chunk_size = 1u << 20;
    char *chunk;
    int rc = PACKLIB_OK;

    if (!o || o->fd < 0 || o->failed || fd < 0) {
        return PACKLIB_ERR_IO;
    }
    chunk = (char *)malloc(chunk_size);
    if (!chunk) {
        return PACKLIB_ERR_NOMEM;
    }
    while (rc == PACKLIB_OK && length) {
        size_t want = length < chunk_size ? (size_t)length : chunk_size;
        ssize_t n = pread(fd, chunk, want, (off_t)offset);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            rc = PACKLIB_ERR_IO;
            break;
        }
        rc = mc_out_write(o, chunk, (size_t)n);
        offset += (unsigned long long)n;
        length -= (unsigned long long)n;
    }
    free(chunk);
    if (rc != PACKLIB_OK) {
        o->failed = 1;
    }
    return rc;
}

int mc_out_commit(mc_out_t *o)
{
    int rc = PACKLIB_OK;

    if (!o || o->fd < 0) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (o->failed || fsync(o->fd) != 0) {
        rc = PACKLIB_ERR_IO;
    }
    if (close(o->fd) != 0 && rc == PACKLIB_OK) {
        rc = PACKLIB_ERR_IO;
    }
    o->fd = -1;
    if (rc == PACKLIB_OK && rename(o->tmp, o->path) != 0) {
        rc = PACKLIB_ERR_IO;
    }
    if (rc != PACKLIB_OK) {
        unlink(o->tmp);
    }
    free(o->tmp);
    free(o->path);
    o->tmp = NULL;
    o->path = NULL;
    return rc;
}

void mc_out_abort(mc_out_t *o)
{
    if (!o) {
        return;
    }
    if (o->fd >= 0) {
        close(o->fd);
        o->fd = -1;
    }
    if (o->tmp) {
        unlink(o->tmp);
    }
    free(o->tmp);
    free(o->path);
    o->tmp = NULL;
    o->path = NULL;
}
