#define _GNU_SOURCE
#include "rpm_int.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t rpm_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static const unsigned char rpm_lead_magic[4] = { 0xed, 0xab, 0xee, 0xdb };
static const unsigned char rpm_hdr_magic[4] = { 0x8e, 0xad, 0xe8, 0x01 };

/* Validate one header blob at buf[off..len); returns its total size or 0. */
static size_t rpm_hdr_at(const unsigned char *buf, size_t len, size_t off, rpm_hdr_t *h)
{
    uint32_t il;
    uint32_t dl;
    size_t total;

    if (off > len || len - off < RPM_HDR_INTRO || memcmp(buf + off, rpm_hdr_magic, 4)) {
        return 0;
    }
    il = rpm_be32(buf + off + 8);
    dl = rpm_be32(buf + off + 12);
    if (il == 0 || il > RPM_HDR_MAX_IL || dl > RPM_HDR_MAX_DL) {
        return 0;
    }
    total = RPM_HDR_INTRO + (size_t)il * 16 + dl;
    if (len - off < total) {
        return 0;
    }
    h->index = buf + off + RPM_HDR_INTRO;
    h->il = il;
    h->data = h->index + (size_t)il * 16;
    h->dl = dl;
    return total;
}

int rpm_layout_parse(const unsigned char *buf, size_t len, rpm_layout_t *out)
{
    size_t sig_size;
    size_t hdr_size;
    size_t off;

    if (!buf || !out || len < RPM_LEAD_SIZE || memcmp(buf, rpm_lead_magic, 4)) {
        return PACKLIB_ERR_PARSE;
    }
    memset(out, 0, sizeof(*out));
    out->source = buf[7] == 1;
    sig_size = rpm_hdr_at(buf, len, RPM_LEAD_SIZE, &out->sig);
    if (!sig_size) {
        return PACKLIB_ERR_PARSE;
    }
    off = RPM_LEAD_SIZE + sig_size;
    off += (8 - (off % 8)) % 8;
    hdr_size = rpm_hdr_at(buf, len, off, &out->hdr);
    if (!hdr_size) {
        return PACKLIB_ERR_PARSE;
    }
    out->hdr_start = off;
    out->hdr_end = off + hdr_size;
    return PACKLIB_OK;
}

static int rpm_read_exact(int fd, unsigned char *dst, size_t n)
{
    while (n) {
        ssize_t r = read(fd, dst, n);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            return -1;
        }
        dst += r;
        n -= (size_t)r;
    }
    return 0;
}

/* Append the next header blob (intro + index + data) read from fd. */
static int rpm_read_blob(int fd, unsigned char **buf, size_t *len)
{
    unsigned char *grown;
    uint32_t il;
    uint32_t dl;
    size_t body;

    grown = (unsigned char *)realloc(*buf, *len + RPM_HDR_INTRO);
    if (!grown) {
        return PACKLIB_ERR_NOMEM;
    }
    *buf = grown;
    if (rpm_read_exact(fd, *buf + *len, RPM_HDR_INTRO) != 0 ||
        memcmp(*buf + *len, rpm_hdr_magic, 4)) {
        return PACKLIB_ERR_PARSE;
    }
    il = rpm_be32(*buf + *len + 8);
    dl = rpm_be32(*buf + *len + 12);
    if (il == 0 || il > RPM_HDR_MAX_IL || dl > RPM_HDR_MAX_DL) {
        return PACKLIB_ERR_PARSE;
    }
    *len += RPM_HDR_INTRO;
    body = (size_t)il * 16 + dl;
    grown = (unsigned char *)realloc(*buf, *len + body + 8);
    if (!grown) {
        return PACKLIB_ERR_NOMEM;
    }
    *buf = grown;
    if (rpm_read_exact(fd, *buf + *len, body) != 0) {
        return PACKLIB_ERR_PARSE;
    }
    *len += body;
    return PACKLIB_OK;
}

int rpm_read_headers(const char *path, unsigned char **buf, size_t *len)
{
    int fd;
    int rc;
    unsigned char *b;
    size_t l = RPM_LEAD_SIZE;
    size_t pad;

    if (!path || !buf || !len) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *buf = NULL;
    *len = 0;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    b = (unsigned char *)malloc(RPM_LEAD_SIZE);
    if (!b) {
        close(fd);
        return PACKLIB_ERR_NOMEM;
    }
    if (rpm_read_exact(fd, b, RPM_LEAD_SIZE) != 0 || memcmp(b, rpm_lead_magic, 4)) {
        free(b);
        close(fd);
        return PACKLIB_ERR_PARSE;
    }
    rc = rpm_read_blob(fd, &b, &l);
    if (rc == PACKLIB_OK) {
        pad = (8 - (l % 8)) % 8;
        if (pad && rpm_read_exact(fd, b + l, pad) != 0) {
            rc = PACKLIB_ERR_PARSE;
        }
        l += pad;
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_read_blob(fd, &b, &l);
    }
    close(fd);
    if (rc != PACKLIB_OK) {
        free(b);
        return rc;
    }
    *buf = b;
    *len = l;
    return PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* tag access                                                          */
/* ------------------------------------------------------------------ */

typedef struct rpm_entry {
    uint32_t tag;
    uint32_t type;
    uint32_t offset;
    uint32_t count;
} rpm_entry_t;

static int rpm_find(const rpm_hdr_t *h, uint32_t tag, rpm_entry_t *e)
{
    uint32_t i;

    if (!h || !h->index) {
        return 0;
    }
    for (i = 0; i < h->il; i++) {
        const unsigned char *p = h->index + (size_t)i * 16;
        if (rpm_be32(p) == tag) {
            e->tag = tag;
            e->type = rpm_be32(p + 4);
            e->offset = rpm_be32(p + 8);
            e->count = rpm_be32(p + 12);
            return e->offset < h->dl && e->count > 0;
        }
    }
    return 0;
}

int rpm_hdr_has(const rpm_hdr_t *h, uint32_t tag)
{
    rpm_entry_t e;
    return rpm_find(h, tag, &e);
}

void rpm_strings_free(char **list, size_t count)
{
    size_t i;

    if (!list) {
        return;
    }
    for (i = 0; i < count; i++) {
        free(list[i]);
    }
    free(list);
}

int rpm_hdr_strings(const rpm_hdr_t *h, uint32_t tag, char ***out, size_t *count)
{
    rpm_entry_t e;
    char **list;
    size_t off;
    uint32_t i;

    *out = NULL;
    *count = 0;
    if (!rpm_find(h, tag, &e)) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    if (e.type != RPM_T_STRING && e.type != RPM_T_STRING_ARRAY &&
        e.type != RPM_T_I18NSTRING) {
        return PACKLIB_ERR_PARSE;
    }
    if (e.type == RPM_T_STRING) {
        e.count = 1;
    }
    if (e.count > h->dl) {
        return PACKLIB_ERR_PARSE;
    }
    list = (char **)calloc(e.count, sizeof(*list));
    if (!list) {
        return PACKLIB_ERR_NOMEM;
    }
    off = e.offset;
    for (i = 0; i < e.count; i++) {
        const unsigned char *s = h->data + off;
        const unsigned char *nul;

        if (off >= h->dl) {
            rpm_strings_free(list, i);
            return PACKLIB_ERR_PARSE;
        }
        nul = (const unsigned char *)memchr(s, '\0', h->dl - off);
        if (!nul) {
            rpm_strings_free(list, i);
            return PACKLIB_ERR_PARSE;
        }
        list[i] = strdup((const char *)s);
        if (!list[i]) {
            rpm_strings_free(list, i);
            return PACKLIB_ERR_NOMEM;
        }
        off += (size_t)(nul - s) + 1;
    }
    *out = list;
    *count = e.count;
    return PACKLIB_OK;
}

char *rpm_hdr_string(const rpm_hdr_t *h, uint32_t tag)
{
    char **list = NULL;
    size_t n = 0;
    char *first;

    if (rpm_hdr_strings(h, tag, &list, &n) != PACKLIB_OK || !n) {
        return NULL;
    }
    first = list[0];
    list[0] = NULL;
    rpm_strings_free(list, n);
    return first;
}

int rpm_hdr_ints(const rpm_hdr_t *h, uint32_t tag, uint64_t **out, size_t *count)
{
    rpm_entry_t e;
    size_t width;
    uint64_t *vals;
    uint32_t i;

    *out = NULL;
    *count = 0;
    if (!rpm_find(h, tag, &e)) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    switch (e.type) {
    case RPM_T_CHAR:
    case RPM_T_INT8: width = 1; break;
    case RPM_T_INT16: width = 2; break;
    case RPM_T_INT32: width = 4; break;
    case RPM_T_INT64: width = 8; break;
    default: return PACKLIB_ERR_PARSE;
    }
    if (e.count > (h->dl - e.offset) / width) {
        return PACKLIB_ERR_PARSE;
    }
    vals = (uint64_t *)calloc(e.count, sizeof(*vals));
    if (!vals) {
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < e.count; i++) {
        const unsigned char *p = h->data + e.offset + (size_t)i * width;
        uint64_t v = 0;
        size_t k;

        for (k = 0; k < width; k++) {
            v = (v << 8) | p[k];
        }
        vals[i] = v;
    }
    *out = vals;
    *count = e.count;
    return PACKLIB_OK;
}

uint64_t rpm_hdr_int(const rpm_hdr_t *h, uint32_t tag, uint64_t def)
{
    uint64_t *vals = NULL;
    size_t n = 0;
    uint64_t v = def;

    if (rpm_hdr_ints(h, tag, &vals, &n) == PACKLIB_OK && n) {
        v = vals[0];
    }
    free(vals);
    return v;
}
