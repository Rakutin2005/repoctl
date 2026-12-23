#ifndef PACKLIB_CONTENT_FILE_H
#define PACKLIB_CONTENT_FILE_H

#include "packlib/types.h"

int packlib_package_content_getf(const package_content_dir_t *dir, package_content_file_t *file, const char *name);
int packlib_package_content_putf(const package_content_dir_t *dir, const package_content_file_t *file);
int packlib_package_content_delf(package_content_dir_t *dir, const char *name);
int packlib_package_content_lookup(const package_t *package, const char *path, package_content_file_t *file);

int packlib_content_file_create(const char *name, const void *data, size_t size, package_content_file_t *file);
int packlib_content_file_from_fd(int fd, package_content_file_t *file);
int packlib_content_file_from_path(const char *path, package_content_file_t *file);
int packlib_content_symlink_create(const char *name, const char *target, package_content_file_t *file);
void packlib_content_file_free(package_content_file_t *file);

#endif /* PACKLIB_CONTENT_FILE_H */
