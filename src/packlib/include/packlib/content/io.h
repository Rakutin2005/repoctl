#ifndef PACKLIB_CONTENT_IO_H
#define PACKLIB_CONTENT_IO_H

#include "packlib/types.h"

int packlib_content_readf(const package_content_file_t *file, size_t *size, char **data);
void packlib_content_readf_free(char *data);
int packlib_content_writef(const package_content_file_t *file, size_t size, char *data);

int packlib_content_readf_at(const package_content_file_t *file, size_t offset, size_t *size, char **data);
int packlib_content_writef_at(const package_content_file_t *file, size_t offset, const void *data, size_t size);

int packlib_content_f2fd(const package_content_file_t *file, int *fd);
int packlib_content_fd2f(int fd, package_content_file_t *file);

#endif /* PACKLIB_CONTENT_IO_H */
