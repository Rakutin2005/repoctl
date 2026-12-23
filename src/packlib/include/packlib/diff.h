#ifndef PACKLIB_DIFF_H
#define PACKLIB_DIFF_H

#include "packlib/types.h"

/* Diffs are opaque upgrade templates. The library does not apply them. */

int packlib_package_diff_add(package_t *package,
                             const char *from, const char *to,
                             const char *target, packlib_diff_format_t format,
                             const void *data, size_t size,
                             const char *checksum);

int packlib_package_diff_count(const package_t *package, size_t *count);

int packlib_package_diff_list(const package_t *package,
                              packlib_diff_t **diffs, size_t *count);

void packlib_diff_free(packlib_diff_t *diff);
void packlib_package_diff_list_free(packlib_diff_t *diffs, size_t count);

int packlib_package_diff_find(const package_t *package,
                              const char *from, const char *to,
                              const char *target, packlib_diff_t *diff);

int packlib_package_diff_remove(package_t *package, size_t index);

void packlib_package_diff_clear(package_t *package);

const char *packlib_diff_format_str(packlib_diff_format_t format);
packlib_diff_format_t packlib_diff_format_parse(const char *text);

#endif /* PACKLIB_DIFF_H */
