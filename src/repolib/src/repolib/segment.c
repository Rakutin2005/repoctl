#define _GNU_SOURCE
#include "repolib/segment.h"
#include "repolib/index.h"

#include "internal.h"

#include "packlib/attr.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* package attributes                                                  */
/* ------------------------------------------------------------------ */

int repolib_segment_add(package_t *package, const char *part, unsigned long long offset,
                        unsigned long long length)
{
    char *value = NULL;
    int rc;

    if (!package || !part || !*part || strchr(part, ' ')) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (asprintf(&value, "%s %llu %llu", part, offset, length) < 0) {
        return REPOLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_add(package, REPOLIB_ATTR_SEGMENT, value);
    free(value);
    return rc == 0 ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

int repolib_segment_parse(const char *value, char **part, repolib_segment_t *out)
{
    const char *sp;
    char *end = NULL;
    unsigned long long off;
    unsigned long long len;

    if (!value || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    sp = strchr(value, ' ');
    if (!sp || sp == value) {
        return REPOLIB_ERR_PARSE;
    }
    errno = 0;
    off = strtoull(sp + 1, &end, 10);
    if (errno || !end || *end != ' ') {
        return REPOLIB_ERR_PARSE;
    }
    len = strtoull(end + 1, &end, 10);
    if (errno || !end || *end) {
        return REPOLIB_ERR_PARSE;
    }
    if (part) {
        *part = strndup(value, (size_t)(sp - value));
        if (!*part) {
            return REPOLIB_ERR_NOMEM;
        }
    }
    out->offset = off;
    out->length = len;
    return REPOLIB_OK;
}

int repolib_segment_get(const package_t *package, const char *part, repolib_segment_t *out)
{
    size_t n;
    size_t i;
    size_t plen;

    if (!package || !part || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    plen = strlen(part);
    n = packlib_package_attr_count(package, REPOLIB_ATTR_SEGMENT);
    for (i = 0; i < n; i++) {
        const char *v = packlib_package_attr_nth(package, REPOLIB_ATTR_SEGMENT, i);
        if (v && !strncmp(v, part, plen) && v[plen] == ' ' &&
            repolib_segment_parse(v, NULL, out) == REPOLIB_OK) {
            return REPOLIB_OK;
        }
    }
    return REPOLIB_ERR_NOT_FOUND;
}

size_t repolib_segment_clear(package_t *package)
{
    return package ? packlib_package_attr_remove(package, REPOLIB_ATTR_SEGMENT) : 0;
}

/* ------------------------------------------------------------------ */
/* composer                                                            */
/* ------------------------------------------------------------------ */

struct repolib_composer {
    const char *old;
    size_t old_size;
    char *data;
    size_t used;
    size_t cap;
    size_t reused;
    unsigned long long fresh;
};

int repolib_composer_create(const char *old, size_t old_size, repolib_composer_t **out)
{
    repolib_composer_t *c;

    if (!out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    c = (repolib_composer_t *)calloc(1, sizeof(*c));
    if (!c) {
        return REPOLIB_ERR_NOMEM;
    }
    c->old = old;
    c->old_size = old ? old_size : 0;
    *out = c;
    return REPOLIB_OK;
}

void repolib_composer_destroy(repolib_composer_t *composer)
{
    if (composer) {
        free(composer->data);
        free(composer);
    }
}

static int rp_composer_append(repolib_composer_t *c, const void *data, size_t size)
{
    if (c->used + size + 1 < c->used) {
        return REPOLIB_ERR_NOMEM;
    }
    if (c->used + size + 1 > c->cap) {
        void *grown = rp_grow(c->data, &c->cap, c->used + size + 1, 1);
        if (!grown) {
            return REPOLIB_ERR_NOMEM;
        }
        c->data = (char *)grown;
    }
    if (size) {
        memcpy(c->data + c->used, data, size);
    }
    c->used += size;
    c->data[c->used] = '\0';
    return REPOLIB_OK;
}

int repolib_composer_put(repolib_composer_t *composer, const void *data, size_t size)
{
    int rc;

    if (!composer || (!data && size)) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    rc = rp_composer_append(composer, data, size);
    if (rc == REPOLIB_OK) {
        composer->fresh += size;
    }
    return rc;
}

int repolib_composer_puts(repolib_composer_t *composer, const char *text)
{
    return repolib_composer_put(composer, text, text ? strlen(text) : 0);
}

int repolib_composer_reuse(repolib_composer_t *composer, const repolib_segment_t *segment,
                           const char *beacon, const char *needle)
{
    const char *start;
    size_t len;
    int rc;

    if (!composer || !segment) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (!composer->old || segment->length == 0 || segment->offset > composer->old_size ||
        segment->length > composer->old_size - segment->offset) {
        return REPOLIB_ERR_CONFLICT;
    }
    start = composer->old + segment->offset;
    len = (size_t)segment->length;
    if (beacon && (strlen(beacon) > len || memcmp(start, beacon, strlen(beacon)))) {
        return REPOLIB_ERR_CONFLICT;
    }
    if (needle && *needle && !memmem(start, len, needle, strlen(needle))) {
        return REPOLIB_ERR_CONFLICT;
    }
    rc = rp_composer_append(composer, start, len);
    if (rc == REPOLIB_OK) {
        composer->reused++;
    }
    return rc;
}

unsigned long long repolib_composer_offset(const repolib_composer_t *composer)
{
    return composer ? composer->used : 0;
}

size_t repolib_composer_reused(const repolib_composer_t *composer)
{
    return composer ? composer->reused : 0;
}

unsigned long long repolib_composer_fresh_bytes(const repolib_composer_t *composer)
{
    return composer ? composer->fresh : 0;
}

int repolib_composer_take(repolib_composer_t *composer, char **data, size_t *size)
{
    if (!composer || !data || !size) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (!composer->data) {
        composer->data = (char *)calloc(1, 1);
        if (!composer->data) {
            return REPOLIB_ERR_NOMEM;
        }
    }
    *data = composer->data;
    *size = composer->used;
    composer->data = NULL;
    composer->used = 0;
    composer->cap = 0;
    return REPOLIB_OK;
}
