#include "packlib/package/file.h"

#include "../dispatch.h"
#include "../model.h"

#include <string.h>

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);
    package_t out;

    memset(&out, 0, sizeof(out));
    if (!impl || !impl->vt.fload) {
        return out;
    }
    out = impl->vt.fload(parser, path);
    pk_pkg_stamp(&out, parser);
    return out;
}

int packlib_package_fflush(const package_parser_t *parser, package_t *package, const char *path)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);

    if (!package || !impl || !impl->vt.fflush) {
        return PACKLIB_ERR_NOT_IMPLEMENTED;
    }
    pk_pkg_stamp(package, parser);
    return impl->vt.fflush(parser, package, path);
}
