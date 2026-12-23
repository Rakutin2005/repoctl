#ifndef PACKLIB_METADATA_H
#define PACKLIB_METADATA_H

#include "packlib/types.h"

int packlib_package_meta_get(const package_t *package, package_metadata_t *meta);
int packlib_package_meta_set(package_t *package, const package_metadata_t *meta);
void packlib_metadata_free(package_metadata_t *meta);

const char *packlib_package_name(const package_t *package);
int packlib_package_version(const package_t *package, package_meta_ver_t *version);
package_architecture_t packlib_package_arch(const package_t *package);

#endif /* PACKLIB_METADATA_H */
