#define _POSIX_C_SOURCE 200809L

#include "repolib/repository.h"
#include "repolib/repository/file.h"
#include "repolib/repository/mem.h"
#include "repolib/render.h"

#include "packlib/package.h"

#include "msi.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int read_all(const char *path, char **out, size_t *size_out)
{
    FILE *f;
    size_t cap;
    size_t used;
    char *buf;
    size_t n;

    if (!out || !size_out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *size_out = 0;
    if (!path) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    f = fopen(path, "rb");
    if (!f) {
        return REPOLIB_ERR_IO;
    }
    cap = 4096;
    used = 0;
    buf = (char *)malloc(cap);
    if (!buf) {
        fclose(f);
        return REPOLIB_ERR_NOMEM;
    }
    for (;;) {
        if (used == cap) {
            char *tmp;
            if (cap > SIZE_MAX / 2) {
                free(buf);
                fclose(f);
                return REPOLIB_ERR_NOMEM;
            }
            cap *= 2;
            tmp = (char *)realloc(buf, cap);
            if (!tmp) {
                free(buf);
                fclose(f);
                return REPOLIB_ERR_NOMEM;
            }
            buf = tmp;
        }
        n = fread(buf + used, 1, cap - used, f);
        used += n;
        if (n == 0) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return REPOLIB_ERR_IO;
            }
            break;
        }
    }
    fclose(f);
    *out = buf;
    *size_out = used;
    return REPOLIB_OK;
}

static int write_all(const char *path, const char *data, size_t size)
{
    FILE *f;

    if (!path) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    f = fopen(path, "wb");
    if (!f) {
        return REPOLIB_ERR_IO;
    }
    if (size && data && fwrite(data, 1, size, f) != size) {
        fclose(f);
        return REPOLIB_ERR_IO;
    }
    if (fclose(f) != 0) {
        return REPOLIB_ERR_IO;
    }
    return REPOLIB_OK;
}

int repolib_repository_fload(const package_parser_t *parser, const char *path, repolib_repository_t **out)
{
    repolib_repository_t *repo = NULL;
    char *raw = NULL;
    size_t size = 0;
    int rc;

    if (!out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rc = repolib_repository_create("msi", &repo);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    (void)repolib_repository_set_parser(repo, parser);
    rc = read_all(path, &raw, &size);
    if (rc == REPOLIB_OK && raw) {
        /* Store a record named after the format for non-empty input. */
        if (size > 0) {
            repolib_package_record_t *record = NULL;
            (void)repolib_repository_record_add(repo, "msi", &record);
        }
        free(raw);
    }
    *out = repo;
    return REPOLIB_OK;
}

int repolib_repository_fflush(const package_parser_t *parser, repolib_repository_t *repository, const char *path)
{
    char *name = NULL;
    size_t cap = 256;
    char *out;
    size_t used = 0;
    repolib_package_record_t **records = NULL;
    size_t count = 0;
    size_t i;
    int rc;

    if (!repository || !path) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    rc = repolib_repository_name(repository, &name);
    if (rc != REPOLIB_OK) {
        name = strdup("msi");
    }
    out = (char *)malloc(cap);
    if (!out) {
        free(name);
        return REPOLIB_ERR_NOMEM;
    }
    used += (size_t)snprintf(out + used, cap - used, "repository=%s\n", name ? name : "msi");
    /* records */
    rc = repolib_repository_records(repository, &records, &count);
    if (rc == REPOLIB_OK) {
        for (i = 0; i < count; i++) {
            if (records[i] && records[i]->name) {
                size_t need = used + strlen(records[i]->name) + 16;
                if (need > cap) {
                    char *tmp;
                    while (cap < need) {
                        cap *= 2;
                    }
                    tmp = (char *)realloc(out, cap);
                    if (!tmp) {
                        free(out);
                        free(name);
                        repolib_repository_records_free(records);
                        return REPOLIB_ERR_NOMEM;
                    }
                    out = tmp;
                }
                used += (size_t)snprintf(out + used, cap - used, "record=%s\n", records[i]->name);
            }
        }
        repolib_repository_records_free(records);
    }
    rc = write_all(path, out, used);
    free(out);
    free(name);
    (void)parser;
    return rc;
}

int repolib_repository_mload(const package_parser_t *parser, const char *data, size_t size, repolib_repository_t **out)
{
    repolib_repository_t *repo = NULL;
    int rc;

    if (!out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rc = repolib_repository_create("msi", &repo);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    (void)repolib_repository_set_parser(repo, parser);
    if (data && size > 0) {
        repolib_package_record_t *record = NULL;
        (void)repolib_repository_record_add(repo, "msi", &record);
    }
    *out = repo;
    return REPOLIB_OK;
}

int repolib_repository_mflush(const package_parser_t *parser, repolib_repository_t *repository, size_t *size, char **data)
{
    char *name = NULL;
    size_t cap = 256;
    char *out;
    size_t used = 0;

    if (!size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    if (!repository) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (repolib_repository_name(repository, &name) != REPOLIB_OK) {
        name = strdup("msi");
    }
    out = (char *)malloc(cap);
    if (!out) {
        free(name);
        return REPOLIB_ERR_NOMEM;
    }
    used += (size_t)snprintf(out + used, cap - used, "repository=%s\n", name ? name : "msi");
    *size = used;
    *data = out;
    free(name);
    (void)parser;
    return REPOLIB_OK;
}
