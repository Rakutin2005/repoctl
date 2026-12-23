#ifndef PACKLIB_CONTENT_DIR_H
#define PACKLIB_CONTENT_DIR_H

#include "packlib/types.h"

int packlib_package_content_root(const package_t *package, package_content_dir_t *root);
int packlib_package_content_getd(const package_content_dir_t *dir, package_content_dir_t *child, const char *name);
int packlib_package_content_putd(const package_content_dir_t *dir, const package_content_dir_t *child);
int packlib_package_content_deld(package_content_dir_t *dir, const char *name);

int packlib_content_dir_create(const char *name, package_content_dir_t *dir);
void packlib_content_dir_free(package_content_dir_t *dir);

int packlib_content_readd(const package_content_dir_t *dir, size_t *count, size_t **sizes, char ***names);
void packlib_content_readd_free(size_t *sizes, char **names);

int packlib_content_is_dir(const package_content_dir_t *dir);
int packlib_content_rename(package_content_dir_t *dir, const char *from, const char *to);

#endif /* PACKLIB_CONTENT_DIR_H */
