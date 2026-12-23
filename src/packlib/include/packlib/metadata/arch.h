#ifndef PACKLIB_METADATA_ARCH_H
#define PACKLIB_METADATA_ARCH_H

#include "packlib/types.h"

const char *packlib_arch_str(package_architecture_t arch);
package_architecture_t packlib_arch_parse(const char *text);

#endif /* PACKLIB_METADATA_ARCH_H */
