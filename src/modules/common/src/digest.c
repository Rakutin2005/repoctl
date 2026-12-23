#define _GNU_SOURCE
#include "repoctl_mc.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static char *mc_hex(const unsigned char *md, unsigned int len)
{
    char *out = (char *)malloc((size_t)len * 2 + 1);
    unsigned int i;

    if (!out) {
        return NULL;
    }
    for (i = 0; i < len; i++) {
        out[2 * i] = "0123456789abcdef"[md[i] >> 4];
        out[2 * i + 1] = "0123456789abcdef"[md[i] & 15];
    }
    out[2 * len] = '\0';
    return out;
}

char *mc_digest_hex(const char *algo, const void *data, size_t size)
{
    const EVP_MD *md = EVP_get_digestbyname(algo ? algo : "sha256");
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;

    if (!md || (!data && size)) {
        return NULL;
    }
    if (!EVP_Digest(data ? data : "", size, out, &len, md, NULL)) {
        return NULL;
    }
    return mc_hex(out, len);
}

char *mc_file_range_digest_hex(const char *algo, const char *path,
                               unsigned long long offset, unsigned long long length)
{
    const EVP_MD *md = EVP_get_digestbyname(algo ? algo : "sha256");
    EVP_MD_CTX *ctx;
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    unsigned char *chunk;
    int fd;
    int ok = 1;
    unsigned long long left = length;

    if (!md || !path) {
        return NULL;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    if (lseek(fd, (off_t)offset, SEEK_SET) < 0) {
        close(fd);
        return NULL;
    }
    ctx = EVP_MD_CTX_new();
    chunk = (unsigned char *)malloc(1u << 20);
    if (!ctx || !chunk || !EVP_DigestInit_ex(ctx, md, NULL)) {
        ok = 0;
    }
    while (ok && left) {
        size_t want = left < (1u << 20) ? (size_t)left : (1u << 20);
        ssize_t n = read(fd, chunk, want);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0 || !EVP_DigestUpdate(ctx, chunk, (size_t)n)) {
            ok = 0;
            break;
        }
        left -= (unsigned long long)n;
    }
    if (ok && !EVP_DigestFinal_ex(ctx, out, &len)) {
        ok = 0;
    }
    EVP_MD_CTX_free(ctx);
    free(chunk);
    close(fd);
    return ok ? mc_hex(out, len) : NULL;
}

char *mc_file_digest_hex(const char *algo, const char *path, unsigned long long *size)
{
    off_t end;
    int fd;

    if (!path) {
        return NULL;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    end = lseek(fd, 0, SEEK_END);
    close(fd);
    if (end < 0) {
        return NULL;
    }
    if (size) {
        *size = (unsigned long long)end;
    }
    return mc_file_range_digest_hex(algo, path, 0, (unsigned long long)end);
}
