#include "packlib/content/dir.h"

#include "../model.h"

#include <stdlib.h>
#include <string.h>

int packlib_package_content_root(const package_t *package, package_content_dir_t *root)
{
    package_content_dir_t *h;

    if (!package || !root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    h = pk_dir_handle((package_t *)package, package->root);
    if (!h) {
        return PACKLIB_ERR_NOMEM;
    }
    *root = *h;
    free(h);
    return PACKLIB_OK;
}

int packlib_package_content_getd(const package_content_dir_t *dir,
                                 package_content_dir_t *child, const char *name)
{
    pk_node_t *node;

    if (!dir || !dir->node || !child || !name) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_find(dir->node, name);
    if (!node || node->type != PACKLIB_CONTENT_TYPE_DIR) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    child->node = node;
    child->_parser = dir->_parser;
    return PACKLIB_OK;
}

int packlib_package_content_putd(const package_content_dir_t *dir,
                                 const package_content_dir_t *child)
{
    pk_node_t *copy;

    if (!dir || !dir->node || !child || !child->node) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    copy = pk_node_clone(child->node);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    return pk_node_add(dir->node, copy);
}

int packlib_package_content_deld(package_content_dir_t *dir, const char *name)
{
    return dir && dir->node ? pk_node_remove(dir->node, name, NULL)
                            : PACKLIB_ERR_INVALID_ARG;
}

int packlib_content_dir_create(const char *name, package_content_dir_t *dir)
{
    pk_node_t *node;

    if (!name || !dir) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_new(PACKLIB_CONTENT_TYPE_DIR, name);
    if (!node) {
        return PACKLIB_ERR_NOMEM;
    }
    dir->node = node;
    dir->_parser = NULL;
    return PACKLIB_OK;
}

void packlib_content_dir_free(package_content_dir_t *dir)
{
    if (!dir) {
        return;
    }
    if (dir->node && !dir->node->parent) {
        pk_node_free(dir->node);
    }
    memset(dir, 0, sizeof(*dir));
}

int packlib_content_readd(const package_content_dir_t *dir, size_t *count,
                          size_t **sizes, char ***names)
{
    size_t i;
    size_t *sz;
    char **ns;

    if (!dir || !dir->node || !count || !sizes || !names) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    sz = dir->node->nchildren
        ? (size_t *)calloc(dir->node->nchildren, sizeof(*sz)) : NULL;
    ns = dir->node->nchildren
        ? (char **)calloc(dir->node->nchildren, sizeof(*ns)) : NULL;
    if (dir->node->nchildren && (!sz || !ns)) {
        free(sz);
        free(ns);
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < dir->node->nchildren; i++) {
        const char *name = dir->node->children[i]->name;
        sz[i] = strlen(name);
        ns[i] = pk_strdup(name);
    }
    *count = dir->node->nchildren;
    *sizes = sz;
    *names = ns;
    return PACKLIB_OK;
}

void packlib_content_readd_free(size_t *sizes, char **names)
{
    size_t i;

    if (names) {
        for (i = 0; names[i]; i++) {
            free(names[i]);
        }
    }
    free(sizes);
    free(names);
}

int packlib_content_is_dir(const package_content_dir_t *dir)
{
    return dir && dir->node && dir->node->type == PACKLIB_CONTENT_TYPE_DIR;
}

int packlib_content_rename(package_content_dir_t *dir, const char *from, const char *to)
{
    pk_node_t *node;
    char *name;

    if (!dir || !dir->node || !from || !to || !*to) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    node = pk_node_find(dir->node, from);
    if (!node || pk_node_find(dir->node, to)) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    name = pk_strdup(to);
    if (!name) {
        return PACKLIB_ERR_NOMEM;
    }
    free(node->name);
    node->name = name;
    return PACKLIB_OK;
}
