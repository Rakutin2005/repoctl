#include "repoctl_mc.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void mc_buf_init(mc_buf_t *b)
{
    memset(b, 0, sizeof(*b));
}

void mc_buf_free(mc_buf_t *b)
{
    free(b->data);
    memset(b, 0, sizeof(*b));
}

static int mc_buf_reserve(mc_buf_t *b, size_t extra)
{
    size_t need;
    size_t cap;
    char *grown;

    if (b->failed) {
        return -1;
    }
    if (b->len + extra + 1 < b->len) {
        b->failed = 1;
        return -1;
    }
    need = b->len + extra + 1;
    if (need <= b->cap) {
        return 0;
    }
    cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            b->failed = 1;
            return -1;
        }
        cap *= 2;
    }
    grown = (char *)realloc(b->data, cap);
    if (!grown) {
        b->failed = 1;
        return -1;
    }
    b->data = grown;
    b->cap = cap;
    return 0;
}

int mc_buf_put(mc_buf_t *b, const void *data, size_t size)
{
    if (mc_buf_reserve(b, size) != 0) {
        return -1;
    }
    if (size) {
        memcpy(b->data + b->len, data, size);
    }
    b->len += size;
    b->data[b->len] = '\0';
    return 0;
}

int mc_buf_puts(mc_buf_t *b, const char *text)
{
    return mc_buf_put(b, text ? text : "", text ? strlen(text) : 0);
}

int mc_buf_printf(mc_buf_t *b, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->failed = 1;
        return -1;
    }
    if (mc_buf_reserve(b, (size_t)n) != 0) {
        return -1;
    }
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
    return 0;
}

int mc_buf_xml(mc_buf_t *b, const char *text)
{
    const unsigned char *p;

    for (p = (const unsigned char *)(text ? text : ""); *p; p++) {
        int rc;
        switch (*p) {
        case '&': rc = mc_buf_puts(b, "&amp;"); break;
        case '<': rc = mc_buf_puts(b, "&lt;"); break;
        case '>': rc = mc_buf_puts(b, "&gt;"); break;
        case '"': rc = mc_buf_puts(b, "&quot;"); break;
        case '\'': rc = mc_buf_puts(b, "&apos;"); break;
        default:
            if (*p < 0x20 && *p != '\n' && *p != '\t' && *p != '\r') {
                rc = 0; /* not representable in XML 1.0: drop */
            } else {
                rc = mc_buf_put(b, p, 1);
            }
            break;
        }
        if (rc) {
            return rc;
        }
    }
    return 0;
}

int mc_buf_json(mc_buf_t *b, const char *text)
{
    const unsigned char *p;

    if (mc_buf_put(b, "\"", 1)) {
        return -1;
    }
    for (p = (const unsigned char *)(text ? text : ""); *p; p++) {
        int rc;
        switch (*p) {
        case '"': rc = mc_buf_puts(b, "\\\""); break;
        case '\\': rc = mc_buf_puts(b, "\\\\"); break;
        case '\n': rc = mc_buf_puts(b, "\\n"); break;
        case '\r': rc = mc_buf_puts(b, "\\r"); break;
        case '\t': rc = mc_buf_puts(b, "\\t"); break;
        default:
            if (*p < 0x20) {
                rc = mc_buf_printf(b, "\\u%04x", *p);
            } else {
                rc = mc_buf_put(b, p, 1);
            }
            break;
        }
        if (rc) {
            return rc;
        }
    }
    return mc_buf_put(b, "\"", 1);
}

char *mc_buf_take(mc_buf_t *b, size_t *len)
{
    char *out;

    if (b->failed) {
        mc_buf_free(b);
        if (len) {
            *len = 0;
        }
        return NULL;
    }
    if (!b->data) {
        if (mc_buf_reserve(b, 0) != 0) {
            return NULL;
        }
        b->data[0] = '\0';
    }
    out = b->data;
    if (len) {
        *len = b->len;
    }
    memset(b, 0, sizeof(*b));
    return out;
}

char *mc_memory_wrap(const void *data, size_t size, size_t *out_size)
{
    char *out;
    int i;

    if (out_size) {
        *out_size = 0;
    }
    if ((!data && size) || size > SIZE_MAX - 9) {
        return NULL;
    }
    out = (char *)malloc(size + 9);
    if (!out) {
        return NULL;
    }
    for (i = 0; i < 8; i++) {
        out[i] = (char)(unsigned char)((unsigned long long)size >> (8 * i));
    }
    if (size) {
        memcpy(out + 8, data, size);
    }
    out[size + 8] = '\0';
    if (out_size) {
        *out_size = size + 8;
    }
    return out;
}

const char *mc_memory_unwrap(const char *data, size_t *size)
{
    unsigned long long n = 0;
    int i;

    if (size) {
        *size = 0;
    }
    if (!data) {
        return NULL;
    }
    for (i = 0; i < 8; i++) {
        n |= (unsigned long long)(unsigned char)data[i] << (8 * i);
    }
    if (n > SIZE_MAX) {
        return NULL;
    }
    if (size) {
        *size = (size_t)n;
    }
    return data + 8;
}
