#include "packlib/diff.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

typedef struct pk_diff_name {
    packlib_diff_format_t format;
    const char *name;
} pk_diff_name_t;

static const pk_diff_name_t pk_diff_names[] = {
    { PACKLIB_DIFF_UNIFIED, "unified" },
    { PACKLIB_DIFF_BINARY,  "binary" },
    { PACKLIB_DIFF_OPAQUE,  "opaque" }
};

const char *packlib_diff_format_str(packlib_diff_format_t format)
{
    size_t i;

    for (i = 0; i < sizeof(pk_diff_names) / sizeof(pk_diff_names[0]); i++) {
        if (pk_diff_names[i].format == format) {
            return pk_diff_names[i].name;
        }
    }
    return NULL;
}

packlib_diff_format_t packlib_diff_format_parse(const char *text)
{
    size_t i;

    if (text) {
        for (i = 0; i < sizeof(pk_diff_names) / sizeof(pk_diff_names[0]); i++) {
            if (!strcmp(text, pk_diff_names[i].name)) {
                return pk_diff_names[i].format;
            }
        }
    }
    return PACKLIB_DIFF_OPAQUE;
}

int packlib_package_diff_add(package_t *package,
                             const char *from, const char *to,
                             const char *target, packlib_diff_format_t format,
                             const void *data, size_t size,
                             const char *checksum)
{
    packlib_diff_t tmp;
    void *p;

    if (!package || (size && !data)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow(package->diffs, &package->cap_diffs,
                package->ndiffs + 1, sizeof(*package->diffs));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    package->diffs = (packlib_diff_t *)p;

    memset(&tmp, 0, sizeof(tmp));
    tmp.format = format;
    tmp.size = size;
    tmp.from = pk_strdup(from ? from : "");
    tmp.to = pk_strdup(to ? to : "");
    tmp.target = pk_strdup(target ? target : "");
    tmp.checksum = pk_strdup(checksum ? checksum : "");
    if ((from && !tmp.from) || (to && !tmp.to) ||
        (target && !tmp.target) || (checksum && !tmp.checksum)) {
        goto fail;
    }
    if (size) {
        tmp.data = (unsigned char *)malloc(size);
        if (!tmp.data) {
            goto fail;
        }
        memcpy(tmp.data, data, size);
    }

    package->diffs[package->ndiffs++] = tmp;
    return PACKLIB_OK;

fail:
    pk_diff_free(&tmp);
    return PACKLIB_ERR_NOMEM;
}

int packlib_package_diff_count(const package_t *package, size_t *count)
{
    if (!package || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *count = package->ndiffs;
    return PACKLIB_OK;
}

int packlib_package_diff_list(const package_t *package,
                              packlib_diff_t **diffs, size_t *count)
{
    packlib_diff_t *out;
    size_t i;

    if (!package || !diffs || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    out = package->ndiffs
        ? (packlib_diff_t *)calloc(package->ndiffs, sizeof(*out)) : NULL;
    if (package->ndiffs && !out) {
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < package->ndiffs; i++) {
        if (pk_diff_copy(&package->diffs[i], &out[i]) != PACKLIB_OK) {
            packlib_package_diff_list_free(out, i);
            return PACKLIB_ERR_NOMEM;
        }
    }
    *diffs = out;
    *count = package->ndiffs;
    return PACKLIB_OK;
}

void packlib_diff_free(packlib_diff_t *diff)
{
    pk_diff_free(diff);
}

void packlib_package_diff_list_free(packlib_diff_t *diffs, size_t count)
{
    size_t i;

    if (!diffs) {
        return;
    }
    for (i = 0; i < count; i++) {
        pk_diff_free(&diffs[i]);
    }
    free(diffs);
}

static int pk_match(const char *wanted, const char *value)
{
    return !wanted || !strcmp(wanted, value ? value : "");
}

int packlib_package_diff_find(const package_t *package,
                              const char *from, const char *to,
                              const char *target, packlib_diff_t *diff)
{
    size_t i;

    if (!package || !diff) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(diff, 0, sizeof(*diff));
    for (i = 0; i < package->ndiffs; i++) {
        const packlib_diff_t *d = &package->diffs[i];
        if (pk_match(from, d->from) &&
            pk_match(to, d->to) &&
            pk_match(target, d->target)) {
            return pk_diff_copy(d, diff);
        }
    }
    return PACKLIB_ERR_NOT_FOUND;
}

int packlib_package_diff_remove(package_t *package, size_t index)
{
    if (!package || index >= package->ndiffs) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    pk_diff_free(&package->diffs[index]);
    memmove(&package->diffs[index], &package->diffs[index + 1],
            (package->ndiffs - index - 1) * sizeof(*package->diffs));
    package->ndiffs--;
    return PACKLIB_OK;
}

void packlib_package_diff_clear(package_t *package)
{
    size_t i;

    if (!package) {
        return;
    }
    for (i = 0; i < package->ndiffs; i++) {
        pk_diff_free(&package->diffs[i]);
    }
    free(package->diffs);
    package->diffs = NULL;
    package->ndiffs = 0;
    package->cap_diffs = 0;
}
