#ifndef PACKLIB_CONTENT_META_H
#define PACKLIB_CONTENT_META_H

#include "packlib/types.h"

const char *packlib_content_name(const package_content_file_t *file);
int packlib_content_stat(const package_content_file_t *file, packlib_stat_t *stat);
int packlib_content_chmod(package_content_file_t *file, unsigned mode);
int packlib_content_set_mtime(package_content_file_t *file, long long mtime);

#endif /* PACKLIB_CONTENT_META_H */
