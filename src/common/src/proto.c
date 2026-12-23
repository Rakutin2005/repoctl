#define _GNU_SOURCE
#include "rc_proto.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

int rc_write_all(int fd, const void *data, size_t size)
{
    const char *p = (const char *)data;

    while (size) {
        ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
        if (n < 0 && errno == ENOTSOCK) {
            n = write(fd, p, size);
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

int rc_read_exact(int fd, void *data, size_t size)
{
    char *p = (char *)data;

    while (size) {
        ssize_t n = read(fd, p, size);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

int rc_read_line(int fd, char **line, size_t max)
{
    size_t cap = 256;
    size_t len = 0;
    char *buf = (char *)malloc(cap);

    *line = NULL;
    if (!buf) {
        return -1;
    }
    for (;;) {
        char c;
        ssize_t n = read(fd, &c, 1);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            free(buf);
            return -1;
        }
        if (n == 0) {
            if (!len) {
                free(buf);
                return 0;
            }
            break;
        }
        if (c == '\n') {
            break;
        }
        if (len + 2 > cap) {
            char *grown;
            if (cap >= max + 2) {
                free(buf);
                errno = E2BIG;
                return -1;
            }
            grown = (char *)realloc(buf, cap * 2);
            if (!grown) {
                free(buf);
                return -1;
            }
            buf = grown;
            cap *= 2;
        }
        buf[len++] = c;
        if (len > max) {
            free(buf);
            errno = E2BIG;
            return -1;
        }
    }
    if (len && buf[len - 1] == '\r') {
        len--;
    }
    buf[len] = '\0';
    *line = buf;
    return 1;
}

static int rc_safe_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           strchr("._~:/@+=,*-", c);
}

char *rc_arg_encode(const char *text)
{
    const unsigned char *p;
    size_t len = 2;
    char *out;
    char *q;

    if (!text) {
        text = "";
    }
    if (!*text) {
        return strdup("%");
    }
    for (p = (const unsigned char *)text; *p; p++) {
        len += rc_safe_char(*p) ? 1 : 3;
    }
    out = (char *)malloc(len);
    if (!out) {
        return NULL;
    }
    q = out;
    for (p = (const unsigned char *)text; *p; p++) {
        if (rc_safe_char(*p)) {
            *q++ = (char)*p;
        } else {
            *q++ = '%';
            *q++ = "0123456789ABCDEF"[*p >> 4];
            *q++ = "0123456789ABCDEF"[*p & 15];
        }
    }
    *q = '\0';
    return out;
}

static int rc_hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static char *rc_arg_decode(const char *s, size_t len)
{
    char *out = (char *)malloc(len + 1);
    size_t i;
    size_t o = 0;

    if (!out) {
        return NULL;
    }
    if (len == 1 && s[0] == '%') {
        out[0] = '\0';
        return out;
    }
    for (i = 0; i < len; i++) {
        if (s[i] == '%') {
            int hi;
            int lo;
            if (i + 2 >= len) {
                free(out);
                return NULL;
            }
            hi = rc_hexval(s[i + 1]);
            lo = rc_hexval(s[i + 2]);
            if (hi < 0 || lo < 0 || (hi == 0 && lo == 0)) {
                free(out);
                return NULL;
            }
            out[o++] = (char)(hi * 16 + lo);
            i += 2;
        } else {
            out[o++] = s[i];
        }
    }
    out[o] = '\0';
    return out;
}

void rc_argv_free(char **argv, size_t argc)
{
    size_t i;

    if (!argv) {
        return;
    }
    for (i = 0; i < argc; i++) {
        free(argv[i]);
    }
    free(argv);
}

int rc_split_args(const char *line, char ***argv, size_t *argc)
{
    char **out = NULL;
    size_t n = 0;
    const char *p = line;

    *argv = NULL;
    *argc = 0;
    if (!line) {
        return -1;
    }
    while (*p) {
        const char *start;
        char **grown;
        char *arg;

        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        start = p;
        while (*p && *p != ' ' && *p != '\t') {
            p++;
        }
        arg = rc_arg_decode(start, (size_t)(p - start));
        grown = arg ? (char **)realloc(out, (n + 1) * sizeof(*out)) : NULL;
        if (!grown) {
            free(arg);
            rc_argv_free(out, n);
            return -1;
        }
        out = grown;
        out[n++] = arg;
    }
    *argv = out;
    *argc = n;
    return 0;
}

char *rc_request_build(size_t argc, const char *const *argv)
{
    size_t i;
    size_t len = 2;
    char **enc;
    char *out;
    char *q;

    enc = (char **)calloc(argc ? argc : 1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }
    for (i = 0; i < argc; i++) {
        enc[i] = i == 0 ? strdup(argv[i]) : rc_arg_encode(argv[i]);
        if (!enc[i]) {
            rc_argv_free(enc, argc);
            return NULL;
        }
        len += strlen(enc[i]) + 1;
    }
    out = (char *)malloc(len);
    if (out) {
        q = out;
        for (i = 0; i < argc; i++) {
            size_t l = strlen(enc[i]);
            if (i) {
                *q++ = ' ';
            }
            memcpy(q, enc[i], l);
            q += l;
        }
        *q++ = '\n';
        *q = '\0';
    }
    rc_argv_free(enc, argc);
    return out;
}

int rc_unix_connect(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (!path || strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

void rc_socket_timeouts(int fd, unsigned seconds)
{
    struct timeval tv;

    tv.tv_sec = (time_t)seconds;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

int rc_copy_fd(int in, int out, unsigned long long size)
{
    char *chunk = (char *)malloc(1u << 20);
    int rc = 0;

    if (!chunk) {
        return -1;
    }
    while (size) {
        size_t want = size < (1u << 20) ? (size_t)size : (1u << 20);
        ssize_t n = read(in, chunk, want);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0 || rc_write_all(out, chunk, (size_t)n) != 0) {
            rc = -1;
            break;
        }
        size -= (unsigned long long)n;
    }
    free(chunk);
    return rc;
}
