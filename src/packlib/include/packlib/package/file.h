#ifndef PACKLIB_PACKAGE_FILE_H
#define PACKLIB_PACKAGE_FILE_H

#include "packlib/types.h"

package_t packlib_package_fload(const package_parser_t *parser, const char *path);
int packlib_package_fflush(const package_parser_t *parser, package_t *package, const char *path);

#endif /* PACKLIB_PACKAGE_FILE_H */
