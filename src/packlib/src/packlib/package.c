#include "packlib/package.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

package_t packlib_package_create(const package_parser_t *parser)
{
    package_t out;
    package_t *pkg;

    memset(&out, 0, sizeof(out));
    pkg = pk_pkg_new();
    if (!pkg) {
        return out;
    }
    out = *pkg;
    free(pkg);
    pk_pkg_stamp(&out, parser);
    return out;
}

int packlib_package_init(package_t *package)
{
    const package_parser_t *parser;
    package_t *fresh;

    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    parser = package->_parser;
    fresh = pk_pkg_new();
    if (!fresh) {
        return PACKLIB_ERR_NOMEM;
    }
    pk_pkg_clear(package);
    *package = *fresh;
    pk_pkg_stamp(package, parser);
    free(fresh);
    return PACKLIB_OK;
}

void packlib_package_destroy(package_t *package)
{
    if (package) {
        pk_pkg_clear(package);
    }
}

package_t packlib_package_clone(const package_t *package)
{
    package_t out;

    out = pk_pkg_clone(package);
    if (package) {
        pk_pkg_stamp(&out, package->_parser);
    }
    return out;
}
