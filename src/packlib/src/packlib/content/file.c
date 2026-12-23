#define _POSIX_C_SOURCE 200809L

#include "packlib/content/file.h"

#include "../model.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int packlib_package_content_getf(const package_content_dir_t *dir,
                                 package_content_file_t *file, const char *name)
{
    pk_node_t *node;

    if (!dir || !dir->node || !file || !name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_find(dir->node, name);
    if (!node || node->type == PACKLIB_CONTENT_TYPE_DIR) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    file->node = node;
    file->_parser = dir->_parser;
    return PACKLIB_OK;
}

int packlib_package_content_putf(const package_content_dir_t *dir,
                                 const package_content_file_t *file)
{
    pk_node_t *copy;

    if (!dir || !dir->node || !file || !file->node) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    copy = pk_node_clone(file->node);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    return pk_node_add(dir->node, copy);
}

int packlib_package_content_delf(package_content_dir_t *dir, const char *name)
{
    return dir && dir->node ? pk_node_remove(dir->node, name, NULL)
                            : PACKLIB_ERR_INVALID_ARG;
}

int packlib_package_content_lookup(const package_t *package, const char *path,
                                   package_content_file_t *file)
{
    pk_node_t *node;
    const char *p;
    char *name;

    if (!package || !path || !file) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = package->root;
    p = path;
    name = (char *)malloc(strlen(path) + 1);
    if (!name) {
        return PACKLIB_ERR_NOMEM;
    }
    while (*p) {
        size_t n = 0;

        while (*p == '/') {
            p++;
        }
        while (*p && *p != '/') {
            name[n++] = *p++;
        }
        if (!n) {
            break;
        }
        name[n] = '\0';
        node = pk_node_find(node, name);
        if (!node) {
            free(name);
            return PACKLIB_ERR_NOT_FOUND;
        }
    }
    free(name);
    if (node->type == PACKLIB_CONTENT_TYPE_DIR) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    file->node = node;
    file->_parser = package->_parser;
    return PACKLIB_OK;
}

int packlib_content_file_create(const char *name, const void *data, size_t size,
                                package_content_file_t *file)
{
    pk_node_t *node;

    if (!name || !file) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_new(PACKLIB_CONTENT_TYPE_FILE, name);
    if (!node) {
        return PACKLIB_ERR_NOMEM;
    }
    if (size) {
        node->data = (unsigned char *)malloc(size);
        if (!node->data) {
            pk_node_free(node);
            return PACKLIB_ERR_NOMEM;
        }
        memcpy(node->data, data, size);
        node->size = size;
    }
    file->node = node;
    file->_parser = NULL;
    return PACKLIB_OK;
}

int packlib_content_file_from_fd(int fd, package_content_file_t *file)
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

int packlib_content_file_from_path(const char *path, package_content_file_t *file)
{
    FILE *f;
    long n;
    pk_node_t *node;
    char *base;

    if (!path || !file) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    f = fopen(path, "rb");
    if (!f) {
        return PACKLIB_ERR_IO;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return PACKLIB_ERR_IO;
    }
    node = pk_node_new(PACKLIB_CONTENT_TYPE_FILE, "");
    if (!node) {
        fclose(f);
        return PACKLIB_ERR_NOMEM;
    }
    if (n > 0) {
        node->data = (unsigned char *)malloc((size_t)n);
        if (!node->data || fread(node->data, 1, (size_t)n, f) != (size_t)n) {
            free(node->data);
            pk_node_free(node);
            fclose(f);
            return PACKLIB_ERR_IO;
        }
        node->size = (size_t)n;
    }
    fclose(f);
    base = strrchr(path, '/');
    free(node->name);
    node->name = pk_strdup(base ? base + 1 : path);
    if (!node->name) {
        pk_node_free(node);
        return PACKLIB_ERR_NOMEM;
    }
    file->node = node;
    file->_parser = NULL;
    return PACKLIB_OK;
}

int packlib_content_symlink_create(const char *name, const char *target,
                                   package_content_file_t *file)
{
    pk_node_t *node;

    if (!name || !file) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_new(PACKLIB_CONTENT_TYPE_SYMLINK, name);
    if (!node) {
        return PACKLIB_ERR_NOMEM;
    }
    node->target = pk_strdup(target ? target : "");
    if (!node->target) {
        pk_node_free(node);
        return PACKLIB_ERR_NOMEM;
    }
    file->node = node;
    file->_parser = NULL;
    return PACKLIB_OK;
}

void packlib_content_file_free(package_content_file_t *file)
{
    if (!file) {
        return;
    }
    if (file->node && !file->node->parent) {
        pk_node_free(file->node);
    }
    memset(file, 0, sizeof(*file));
}
