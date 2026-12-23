#define _POSIX_C_SOURCE 200809L

#include "packlib/content/io.h"

#include "../model.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int packlib_content_readf(const package_content_file_t *file, size_t *size, char **data)
{
    unsigned char *copy;

    if (!file || !file->node || !size || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (file->node->type != PACKLIB_CONTENT_TYPE_FILE) {
        return PACKLIB_ERR_UNSUPPORTED;
    }
    copy = file->node->size ? (unsigned char *)malloc(file->node->size) : NULL;
    if (file->node->size && !copy) {
        return PACKLIB_ERR_NOMEM;
    }
    if (copy) {
        memcpy(copy, file->node->data, file->node->size);
    }
    *size = file->node->size;
    *data = (char *)copy;
    return PACKLIB_OK;
}

void packlib_content_readf_free(char *data)
{
    free(data);
}

int packlib_content_writef(const package_content_file_t *file, size_t size, char *data)
{
    unsigned char *copy;
    pk_node_t *node;

    if (!file || !file->node || (size && !data)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = file->node;
    if (node->type != PACKLIB_CONTENT_TYPE_FILE) {
        return PACKLIB_ERR_UNSUPPORTED;
    }
    copy = size ? (unsigned char *)malloc(size) : NULL;
    if (size && !copy) {
        return PACKLIB_ERR_NOMEM;
    }
    if (copy) {
        memcpy(copy, data, size);
    }
    free(node->data);
    node->data = copy;
    node->size = size;
    return PACKLIB_OK;
}

int packlib_content_readf_at(const package_content_file_t *file, size_t offset,
                             size_t *size, char **data)
{
    unsigned char *copy;
    size_t n;

    if (!file || !file->node || !size || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (file->node->type != PACKLIB_CONTENT_TYPE_FILE || offset > file->node->size) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    n = file->node->size - offset;
    copy = n ? (unsigned char *)malloc(n) : NULL;
    if (n && !copy) {
        return PACKLIB_ERR_NOMEM;
    }
    if (copy) {
        memcpy(copy, file->node->data + offset, n);
    }
    *size = n;
    *data = (char *)copy;
    return PACKLIB_OK;
}

int packlib_content_writef_at(const package_content_file_t *file, size_t offset,
                              const void *data, size_t size)
{
    pk_node_t *node;
    unsigned char *next;
    size_t need;

    if (!file || !file->node || (size && !data)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = file->node;
    if (node->type != PACKLIB_CONTENT_TYPE_FILE || offset > node->size) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    need = offset + size;
    if (need < offset) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    next = need ? (unsigned char *)malloc(need) : NULL;
    if (need && !next) {
        return PACKLIB_ERR_NOMEM;
    }
    if (node->size) {
        memcpy(next, node->data, offset);
    }
    if (size) {
        memcpy(next + offset, data, size);
    }
    free(node->data);
    node->data = next;
    node->size = need;
    return PACKLIB_OK;
}

int packlib_content_f2fd(const package_content_file_t *file, int *fd)
{
    FILE *tmp;
    int dupfd;

    if (!file || !file->node || !fd) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (file->node->type != PACKLIB_CONTENT_TYPE_FILE) {
        return PACKLIB_ERR_UNSUPPORTED;
    }
    *fd = -1;
    tmp = tmpfile();
    if (!tmp) {
        return PACKLIB_ERR_IO;
    }
    if (file->node->size &&
        fwrite(file->node->data, 1, file->node->size, tmp) != file->node->size) {
        fclose(tmp);
        return PACKLIB_ERR_IO;
    }
    rewind(tmp);
    dupfd = dup(fileno(tmp));
    fclose(tmp);
    if (dupfd < 0) {
        return PACKLIB_ERR_IO;
    }
    *fd = dupfd;
    return PACKLIB_OK;
}

int packlib_content_fd2f(int fd, package_content_file_t *file)
{
    unsigned char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    pk_node_t *node;

    if (fd < 0 || !file) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (;;) {
        ssize_t n;
        void *p;

        if (len == cap) {
            p = pk_grow(buf, &cap, len + 4096, 1);
            if (!p) {
                free(buf);
                return PACKLIB_ERR_NOMEM;
            }
            buf = (unsigned char *)p;
        }
        n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return PACKLIB_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    node = pk_node_new(PACKLIB_CONTENT_TYPE_FILE, "");
    if (!node) {
        free(buf);
        return PACKLIB_ERR_NOMEM;
    }
    node->data = buf;
    node->size = len;
    file->node = node;
    file->_parser = NULL;
    return PACKLIB_OK;
}
