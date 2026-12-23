#define _GNU_SOURCE
#include "docker_int.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DK_TAR_MAX_MEMBERS 100000u
#define DK_TAR_MAX_NAME 4096u

static int dk_pread_all(int fd, void *buf, size_t n, unsigned long long off)
{
    size_t done = 0;

    while (done < n) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, (off_t)(off + done));
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            return -1;
        }
        done += (size_t)r;
    }
    return 0;
}

static int dk_octal(const unsigned char *f, size_t n, unsigned long long *out)
{
    unsigned long long v = 0;
    size_t i = 0;

    if (f[0] & 0x80) { /* GNU base-256 */
        if (f[0] != 0x80) {
            return -1;
        }
        for (i = 1; i < n; i++) {
            if (v >> 55) {
                return -1;
            }
            v = (v << 8) | f[i];
        }
        *out = v;
        return 0;
    }
    while (i < n && (f[i] == ' ' || f[i] == '\0')) {
        i++;
    }
    for (; i < n && f[i] >= '0' && f[i] <= '7'; i++) {
        if (v >> 60) {
            return -1;
        }
        v = (v << 3) | (unsigned long long)(f[i] - '0');
    }
    *out = v;
    return 0;
}

static char *dk_field(const unsigned char *f, size_t n)
{
    size_t len = 0;
    char *s;

    while (len < n && f[len]) {
        len++;
    }
    s = (char *)malloc(len + 1);
    if (s) {
        memcpy(s, f, len);
        s[len] = '\0';
    }
    return s;
}

static char *dk_normalise(char *name)
{
    char *p = name;
    size_t len;

    while (p[0] == '.' && p[1] == '/') {
        p += 2;
    }
    while (*p == '/') {
        p++;
    }
    memmove(name, p, strlen(p) + 1);
    len = strlen(name);
    while (len && name[len - 1] == '/') {
        name[--len] = '\0';
    }
    return name;
}

/* Parse pax records; extract "path" and "size". */
static void dk_pax(const char *data, size_t n, char **path, unsigned long long *size,
                   int *has_size)
{
    size_t off = 0;

    while (off < n) {
        size_t reclen = 0;
        size_t i = off;
        const char *kv;
        const char *eq;
        size_t kvlen;

        while (i < n && data[i] >= '0' && data[i] <= '9' && reclen < n) {
            reclen = reclen * 10 + (size_t)(data[i] - '0');
            i++;
        }
        if (i >= n || data[i] != ' ' || reclen == 0 || off + reclen > n || reclen <= i - off + 1) {
            return;
        }
        kv = data + i + 1;
        kvlen = off + reclen - (i + 1) - 1; /* without trailing newline */
        eq = (const char *)memchr(kv, '=', kvlen);
        if (eq) {
            size_t klen = (size_t)(eq - kv);
            size_t vlen = kvlen - klen - 1;
            if (klen == 4 && !memcmp(kv, "path", 4) && vlen < DK_TAR_MAX_NAME) {
                char *v = (char *)malloc(vlen + 1);
                if (v) {
                    memcpy(v, eq + 1, vlen);
                    v[vlen] = '\0';
                    free(*path);
                    *path = v;
                }
            } else if (klen == 4 && !memcmp(kv, "size", 4)) {
                unsigned long long s = 0;
                size_t k;
                for (k = 0; k < vlen && eq[1 + k] >= '0' && eq[1 + k] <= '9'; k++) {
                    s = s * 10 + (unsigned long long)(eq[1 + k] - '0');
                }
                *size = s;
                *has_size = 1;
            }
        }
        off += reclen;
    }
}

void dk_tar_close(dk_tar_t *tar)
{
    size_t i;

    if (!tar) {
        return;
    }
    for (i = 0; i < tar->count; i++) {
        free(tar->members[i].name);
    }
    free(tar->members);
    free(tar->path);
    memset(tar, 0, sizeof(*tar));
}

int dk_tar_open(const char *path, dk_tar_t *tar)
{
    int fd;
    struct stat st;
    unsigned char *hdr;
    unsigned long long off = 0;
    char *next_name = NULL;
    unsigned long long next_size = 0;
    int next_has_size = 0;
    int rc = -1;

    memset(tar, 0, sizeof(*tar));
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    hdr = (unsigned char *)malloc(512);
    if (!hdr || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        free(hdr);
        close(fd);
        return -1;
    }
    tar->file_size = (unsigned long long)st.st_size;
    tar->path = strdup(path);
    if (!tar->path) {
        free(hdr);
        close(fd);
        return -1;
    }
    for (;;) {
        unsigned long long size;
        unsigned long long data_off;
        unsigned long long padded;
        char type;
        unsigned sum = 0;
        unsigned long long want;
        size_t i;

        if (off + 512 > tar->file_size) {
            rc = tar->count ? 0 : -1; /* truncated end marker tolerated */
            break;
        }
        if (dk_pread_all(fd, hdr, 512, off)) {
            break;
        }
        for (i = 0; i < 512; i++) {
            sum += hdr[i];
        }
        if (sum == 0) {
            rc = 0; /* end of archive */
            break;
        }
        /* checksum: field counted as spaces */
        for (i = 148; i < 156; i++) {
            sum -= hdr[i];
        }
        sum += 8 * ' ';
        if (dk_octal(hdr + 148, 8, &want) || want != sum ||
            dk_octal(hdr + 124, 12, &size)) {
            break;
        }
        type = (char)hdr[156];
        data_off = off + 512;
        if (next_has_size) {
            size = next_size;
        }
        if (size > tar->file_size || data_off > tar->file_size - size) {
            break; /* member escapes the file */
        }
        padded = (size + 511) & ~511ULL;
        if (type == 'L' || type == 'x') {
            char *data;
            if (size > (type == 'L' ? DK_TAR_MAX_NAME : 1u << 20)) {
                break;
            }
            data = (char *)malloc((size_t)size + 1);
            if (!data || dk_pread_all(fd, data, (size_t)size, data_off)) {
                free(data);
                break;
            }
            data[size] = '\0';
            if (type == 'L') {
                free(next_name);
                next_name = data;
            } else {
                dk_pax(data, (size_t)size, &next_name, &next_size, &next_has_size);
                free(data);
            }
        } else if (type == 'g') {
            /* global pax header: ignored */
        } else {
            char *name = next_name;
            dk_member_t *m;

            next_name = NULL;
            if (!name) {
                char *base = dk_field(hdr, 100);
                if (!base) {
                    break;
                }
                if (!memcmp(hdr + 257, "ustar", 5) && hdr[345]) {
                    char *prefix = dk_field(hdr + 345, 155);
                    size_t lp = prefix ? strlen(prefix) : 0;
                    name = prefix ? (char *)malloc(lp + strlen(base) + 2) : NULL;
                    if (name) {
                        memcpy(name, prefix, lp);
                        name[lp] = '/';
                        strcpy(name + lp + 1, base);
                    }
                    free(prefix);
                    free(base);
                    if (!name) {
                        break;
                    }
                } else {
                    name = base;
                }
            }
            dk_normalise(name);
            if (tar->count >= DK_TAR_MAX_MEMBERS) {
                free(name);
                break;
            }
            if (tar->count == tar->cap) {
                size_t cap = tar->cap ? tar->cap * 2 : 32;
                dk_member_t *grown = (dk_member_t *)realloc(tar->members, cap * sizeof(*grown));
                if (!grown) {
                    free(name);
                    break;
                }
                tar->members = grown;
                tar->cap = cap;
            }
            m = &tar->members[tar->count++];
            m->name = name;
            m->offset = data_off;
            m->size = (type == '0' || type == '\0' || type == '7') ? size : 0;
            m->type = type == '\0' || type == '7' ? '0' : type;
            if (type != '0' && type != '\0' && type != '7') {
                padded = (type == '1' || type == '2' || type == '5') ? 0 : padded;
            }
        }
        if (type != 'x') {
            next_has_size = 0;
        }
        off = data_off + padded;
    }
    free(next_name);
    free(hdr);
    close(fd);
    if (rc != 0) {
        dk_tar_close(tar);
    }
    return rc;
}

const dk_member_t *dk_tar_find(const dk_tar_t *tar, const char *name)
{
    size_t i;
    const dk_member_t *found = NULL;

    if (!tar || !name) {
        return NULL;
    }
    while (name[0] == '.' && name[1] == '/') {
        name += 2;
    }
    /* last occurrence wins, like tar extraction */
    for (i = 0; i < tar->count; i++) {
        if (tar->members[i].type == '0' && !strcmp(tar->members[i].name, name)) {
            found = &tar->members[i];
        }
    }
    return found;
}

int dk_tar_read(const dk_tar_t *tar, const dk_member_t *m, size_t limit,
                char **data, size_t *size)
{
    int fd;
    char *buf;

    *data = NULL;
    *size = 0;
    if (!m || m->size > limit) {
        return -1;
    }
    fd = open(tar->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    buf = (char *)malloc((size_t)m->size + 1);
    if (!buf || dk_pread_all(fd, buf, (size_t)m->size, m->offset)) {
        free(buf);
        close(fd);
        return -1;
    }
    close(fd);
    buf[m->size] = '\0';
    *data = buf;
    *size = (size_t)m->size;
    return 0;
}

int dk_tar_peek(const dk_tar_t *tar, const dk_member_t *m, unsigned char *buf, size_t n)
{
    int fd;
    int rc;

    memset(buf, 0, n);
    if (!m) {
        return -1;
    }
    if (n > m->size) {
        n = (size_t)m->size;
    }
    fd = open(tar->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    rc = dk_pread_all(fd, buf, n, m->offset);
    close(fd);
    return rc;
}
