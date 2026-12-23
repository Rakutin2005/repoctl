#include "packlib/install.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

int packlib_install_dst_create(const char *root, package_install_dst_t *dst)
{
    char *copy;

    if (!root || !dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    copy = pk_strdup(root);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    dst->root = copy;
    dst->flags = PACKLIB_INSTALL_FLAG_NONE;
    dst->_parser = NULL;
    return PACKLIB_OK;
}

void packlib_install_dst_destroy(package_install_dst_t *dst)
{
    if (!dst) {
        return;
    }
    free(dst->root);
    memset(dst, 0, sizeof(*dst));
}

int packlib_install_dst_set_root(package_install_dst_t *dst, const char *root)
{
    char *copy;

    if (!dst || !root) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    copy = pk_strdup(root);
    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    free(dst->root);
    dst->root = copy;
    return PACKLIB_OK;
}

int packlib_install_dst_set_flags(package_install_dst_t *dst, unsigned flags)
{
    if (!dst) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dst->flags = flags;
    return PACKLIB_OK;
}

int packlib_package_install(const package_t *package, package_install_dst_t dst)
{
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dst._parser = package->_parser;
    return pk_install_files(package, &dst, 0);
}

int packlib_package_remove(const package_t *package, package_install_dst_t dst)
{
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dst._parser = package->_parser;
    return pk_remove_files(package, &dst);
}

int packlib_package_verify(const package_t *package, package_install_dst_t dst)
{
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dst._parser = package->_parser;
    return pk_verify_files(package, &dst);
}

int packlib_package_install_check(const package_t *package, package_install_dst_t dst)
{
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    dst._parser = package->_parser;
    return pk_install_files(package, &dst, 1);
}
