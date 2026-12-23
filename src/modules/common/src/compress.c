#include "repoctl_mc.h"

#include <archive.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

int mc_gzip(const void *in, size_t inlen, char **out, size_t *outlen)
{
    z_stream zs;
    uLong bound;
    unsigned char *buf;
    int rc;

    if (!out || !outlen || (!in && inlen) || inlen > UINT32_MAX) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *outlen = 0;
    memset(&zs, 0, sizeof(zs));
    /* windowBits 15 + 16 = gzip wrapper; header mtime stays 0 */
    if (deflateInit2(&zs, 9, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return PACKLIB_ERR_NOMEM;
    }
    bound = deflateBound(&zs, (uLong)inlen) + 32;
    buf = (unsigned char *)malloc(bound);
    if (!buf) {
        deflateEnd(&zs);
        return PACKLIB_ERR_NOMEM;
    }
    zs.next_in = (Bytef *)(uintptr_t)in;
    zs.avail_in = (uInt)inlen;
    zs.next_out = buf;
    zs.avail_out = (uInt)bound;
    rc = deflate(&zs, Z_FINISH);
    if (rc != Z_STREAM_END) {
        deflateEnd(&zs);
        free(buf);
        return PACKLIB_ERR_IO;
    }
    *outlen = zs.total_out;
    deflateEnd(&zs);
    *out = (char *)buf;
    return PACKLIB_OK;
}

int mc_decompress(const void *in, size_t inlen, char **out, size_t *outlen)
{
    struct archive *a;
    struct archive_entry *entry;
    mc_buf_t b;
    char *chunk;
    int rc = PACKLIB_OK;

    if (!out || !outlen || (!in && inlen)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *outlen = 0;
    a = archive_read_new();
    chunk = (char *)malloc(65536);
    if (!a || !chunk) {
        archive_read_free(a);
        free(chunk);
        return PACKLIB_ERR_NOMEM;
    }
    archive_read_support_filter_all(a);
    archive_read_support_format_raw(a);
    archive_read_support_format_empty(a);
    mc_buf_init(&b);
    if (archive_read_open_memory(a, in, inlen) != ARCHIVE_OK) {
        rc = PACKLIB_ERR_PARSE;
    } else {
        int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_OK) {
            for (;;) {
                la_ssize_t n = archive_read_data(a, chunk, 65536);
                if (n < 0) {
                    rc = PACKLIB_ERR_PARSE;
                    break;
                }
                if (n == 0) {
                    break;
                }
                if (mc_buf_put(&b, chunk, (size_t)n)) {
                    rc = PACKLIB_ERR_NOMEM;
                    break;
                }
            }
        } else if (r != ARCHIVE_EOF) {
            rc = PACKLIB_ERR_PARSE;
        }
    }
    archive_read_free(a);
    free(chunk);
    if (rc != PACKLIB_OK) {
        mc_buf_free(&b);
        return rc;
    }
    *out = mc_buf_take(&b, outlen);
    return *out ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

int mc_part_load(const char *dir, const char *part, char **data, size_t *size)
{
    char *path = NULL;
    char *raw = NULL;
    size_t rawlen = 0;
    size_t dl;
    size_t pl;
    int rc;

    if (!dir || !part || !data || !size) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *data = NULL;
    *size = 0;
    dl = strlen(dir);
    pl = strlen(part);
    path = (char *)malloc(dl + pl + 2);
    if (!path) {
        return PACKLIB_ERR_NOMEM;
    }
    memcpy(path, dir, dl);
    path[dl] = '/';
    memcpy(path + dl + 1, part, pl + 1);
    rc = mc_read_file(path, &raw, &rawlen);
    free(path);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    rc = mc_decompress(raw, rawlen, data, size);
    free(raw);
    return rc;
}
