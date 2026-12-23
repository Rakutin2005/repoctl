#ifndef PACKLIB_INSTALL_H
#define PACKLIB_INSTALL_H

#include "packlib/types.h"

int packlib_install_dst_create(const char *root, package_install_dst_t *dst);
void packlib_install_dst_destroy(package_install_dst_t *dst);
int packlib_install_dst_set_root(package_install_dst_t *dst, const char *root);
int packlib_install_dst_set_flags(package_install_dst_t *dst, unsigned flags);

int packlib_package_install(const package_t *package, package_install_dst_t dst);
int packlib_package_remove(const package_t *package, package_install_dst_t dst);
int packlib_package_verify(const package_t *package, package_install_dst_t dst);
int packlib_package_install_check(const package_t *package, package_install_dst_t dst);

#endif /* PACKLIB_INSTALL_H */
