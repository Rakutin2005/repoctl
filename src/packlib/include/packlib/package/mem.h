#ifndef PACKLIB_PACKAGE_MEM_H
#define PACKLIB_PACKAGE_MEM_H

#include "packlib/types.h"

package_t packlib_package_mload(const package_parser_t *parser, const char *data);
int packlib_package_mflush(const package_parser_t *parser, package_t *package, size_t *size, char **data);
void packlib_package_mflush_free(char *data);

#endif /* PACKLIB_PACKAGE_MEM_H */
