#include "packlib/content/tree.h"

#include "../model.h"

#include <stdlib.h>
#include <string.h>

int packlib_package_content_import(package_t *package, const char *path,
                                   const packlib_stat_t *stat,
                                   const void *data, size_t size)
{
    packlib_content_type_t type;

    if (!package || !package->root || !path || !*path || !stat) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    type = stat->type == PACKLIB_CONTENT_TYPE_UNKNOWN ? PACKLIB_CONTENT_TYPE_FILE
                                                      : stat->type;
    if (type == PACKLIB_CONTENT_TYPE_DIR) {
        pk_node_t *dir = pk_node_mkdirs(package->root, path);
        if (!dir) {
            return PACKLIB_ERR_INVALID_ARG;
        }
        dir->mode = stat->mode;
        dir->uid = stat->uid;
        dir->gid = stat->gid;
        dir->mtime = stat->mtime;
        return PACKLIB_OK;
    }
    return pk_node_import(package->root, type, path, stat->mode, stat->uid,
                          stat->gid, stat->mtime, (const unsigned char *)data,
                          data ? size : 0, stat->symlink_target);
}

static int pk_walk(const pk_node_t *node, packlib_content_visit_fn visit, void *ctx)
{
    size_t i;

    for (i = 0; i < node->nchildren; i++) {
        const pk_node_t *child = node->children[i];
        packlib_stat_t st;
        char *path;
        int rc;

        path = pk_node_path(child);
        if (!path) {
            return PACKLIB_ERR_NOMEM;
        }
        memset(&st, 0, sizeof(st));
        st.type = child->type;
        st.mode = child->mode;
        st.uid = child->uid;
        st.gid = child->gid;
        st.mtime = child->mtime;
        st.symlink_target = child->target;
        rc = visit(ctx, path, &st, child->size);
        free(path);
        if (rc) {
            return rc;
        }
        if (child->type == PACKLIB_CONTENT_TYPE_DIR) {
            rc = pk_walk(child, visit, ctx);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}

int packlib_package_content_walk(const package_t *package,
                                 packlib_content_visit_fn visit, void *ctx)
{
    if (!package || !visit) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (!package->root) {
        return 0;
    }
    return pk_walk(package->root, visit, ctx);
}

static size_t pk_count(const pk_node_t *node)
{
    size_t i;
    size_t n = 0;

    for (i = 0; i < node->nchildren; i++) {
        n += 1 + pk_count(node->children[i]);
    }
    return n;
}

size_t packlib_package_content_count(const package_t *package)
{
    return package && package->root ? pk_count(package->root) : 0;
}
