#ifndef PACKLIB_METADATA_VERSION_H
#define PACKLIB_METADATA_VERSION_H

#include "packlib/types.h"

int packlib_meta_ver_parse(const char *text, package_meta_ver_t *version);
int packlib_meta_ver_cmp(const package_meta_ver_t *a, const package_meta_ver_t *b);
char *packlib_meta_ver_str(const package_meta_ver_t *version);
void packlib_meta_ver_free(char *text);

#endif /* PACKLIB_METADATA_VERSION_H */
