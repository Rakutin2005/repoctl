#ifndef PACKLIB_PACKAGE_H
#define PACKLIB_PACKAGE_H

#include "packlib/types.h"

package_t packlib_package_create(const package_parser_t *parser);
int packlib_package_init(package_t *package);
void packlib_package_destroy(package_t *package);
package_t packlib_package_clone(const package_t *package);

#endif /* PACKLIB_PACKAGE_H */
