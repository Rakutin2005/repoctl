#define _POSIX_C_SOURCE 200809L

#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"
#include "packlib/module.h"
#include "packlib/metadata/version.h"
#include "packlib/metadata/arch.h"

#include "msi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static char *read_file(const char *path, size_t *size_out)
{
    FILE *f;
    size_t cap;
    size_t used;
    char *buf;
    size_t n;

    if (size_out) {
        *size_out = 0;
    }
    if (!path) {
        return NULL;
    }
    f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    cap = 4096;
    used = 0;
    buf = (char *)malloc(cap);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (used == cap) {
            char *tmp;
            if (cap > SIZE_MAX / 2) {
                free(buf);
                fclose(f);
                return NULL;
            }
            cap *= 2;
            tmp = (char *)realloc(buf, cap);
            if (!tmp) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = tmp;
        }
        n = fread(buf + used, 1, cap - used, f);
        used += n;
        if (n == 0) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return NULL;
            }
            break;
        }
    }
    fclose(f);
    if (size_out) {
        *size_out = used;
    }
    return buf;
}

static int write_file(const char *path, const char *data, size_t size)
{
    FILE *f;

    if (!path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    f = fopen(path, "wb");
    if (!f) {
        return PACKLIB_ERR_IO;
    }
    if (size && data && fwrite(data, 1, size, f) != size) {
        fclose(f);
        return PACKLIB_ERR_IO;
    }
    if (fclose(f) != 0) {
        return PACKLIB_ERR_IO;
    }
    return PACKLIB_OK;
}

static void set_text(char **slot, const char *value)
{
    free(*slot);
    *slot = strdup(value ? value : "");
}

static void parse_package(package_t *package, const char *payload, size_t size)
{
    char *copy;
    char *line;
    char *save = NULL;

    if (!package || !payload) {
        return;
    }
    copy = (char *)malloc(size + 1);
    if (!copy) {
        return;
    }
    memcpy(copy, payload, size);
    copy[size] = '\0';

    line = strtok_r(copy, "\n", &save);
    while (line) {
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            if (!strcmp(line, "name")) {
                set_text(&package->name, eq + 1);
            } else if (!strcmp(line, "summary")) {
                set_text(&package->summary, eq + 1);
            } else if (!strcmp(line, "license")) {
                set_text(&package->license, eq + 1);
            } else if (!strcmp(line, "vendor")) {
                set_text(&package->vendor, eq + 1);
            } else if (!strcmp(line, "version")) {
                packlib_meta_ver_parse(eq + 1, &package->version);
            } else if (!strcmp(line, "arch")) {
                package->arch = packlib_arch_parse(eq + 1);
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(copy);
}

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    package_t out = packlib_package_create(parser);
    size_t size = 0;
    char *raw = read_file(path, &size);
    size_t wrapped_size = 0;
    char *wrapped;
    package_t parsed;

    if (!raw) {
        return out;
    }
    wrapped = msi_memory_wrap(raw, size, &wrapped_size);
    free(raw);
    if (!wrapped) {
        return out;
    }
    parsed = packlib_package_mload(parser, wrapped);
    msi_memory_wrap_free(wrapped);
    packlib_package_destroy(&out);
    return parsed;
}

int packlib_package_fflush(const package_parser_t *parser, package_t *package, const char *path)
{
    size_t size = 0;
    char *data = NULL;
    int rc;

    rc = packlib_package_mflush(parser, package, &size, &data);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    rc = write_file(path, data, size);
    if (data) {
        packlib_package_mflush_free(data);
    }
    return rc;
}

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    package_t out = packlib_package_create(parser);
    size_t size = 0;
    const char *payload;

    payload = msi_memory_unwrap(data, &size);
    if (payload) {
        parse_package(&out, payload, size);
    }
    return out;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package, size_t *size, char **data)
{
    typedef struct { char *data; size_t used; size_t cap; } sb_t;
    sb_t sb;
    char *version;
    size_t i;
    size_t wrapped_size;
    char *wrapped;

    if (!size || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }

    sb.data = NULL;
    sb.used = 0;
    sb.cap = 0;

#define SB_APPENDF(fmt, ...) do { \
        char *tmp; \
        int n = snprintf(NULL, 0, fmt, __VA_ARGS__); \
        if (n < 0) { free(sb.data); return PACKLIB_ERR_IO; } \
        if (sb.used + (size_t)n + 1 > sb.cap) { \
            size_t nc = sb.cap ? sb.cap : 256; \
            char *np; \
            while (nc < sb.used + (size_t)n + 1) { \
                if (nc > SIZE_MAX / 2) { free(sb.data); return PACKLIB_ERR_NOMEM; } \
                nc *= 2; \
            } \
            np = (char *)realloc(sb.data, nc); \
            if (!np) { free(sb.data); return PACKLIB_ERR_NOMEM; } \
            sb.data = np; \
            sb.cap = nc; \
        } \
        tmp = sb.data + sb.used; \
        snprintf(tmp, sb.cap - sb.used, fmt, __VA_ARGS__); \
        sb.used += (size_t)n; \
    } while (0)

    SB_APPENDF("name=%s\n", package->name ? package->name : "");
    version = packlib_meta_ver_str(&package->version);
    SB_APPENDF("version=%s\n", version ? version : "");
    free(version);
    SB_APPENDF("arch=%s\n", packlib_arch_str(package->arch));
    SB_APPENDF("summary=%s\n", package->summary ? package->summary : "");
    SB_APPENDF("license=%s\n", package->license ? package->license : "");
    SB_APPENDF("vendor=%s\n", package->vendor ? package->vendor : "");
    SB_APPENDF("deps=%lu\n", (unsigned long)package->ndeps);
    for (i = 0; i < package->ndeps; i++) {
        SB_APPENDF("dep=%s|%s|%s\n",
                   package->deps[i].name ? package->deps[i].name : "",
                   package->deps[i].version_range ? package->deps[i].version_range : "",
                   packlib_arch_str(package->deps[i].arch));
    }

#undef SB_APPENDF

    wrapped = msi_memory_wrap(sb.data, sb.used, &wrapped_size);
    free(sb.data);
    if (!wrapped) {
        return PACKLIB_ERR_NOMEM;
    }
    *size = wrapped_size;
    *data = wrapped;
    (void)parser;
    return PACKLIB_OK;
}

const char *packlib_module_name(const package_parser_t *parser)
{
    (void)parser;
    return "msi";
}
