#include "packlib/package/mem.h"

#include "../dispatch.h"
#include "../model.h"

#include <stdlib.h>
#include <string.h>

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);
    package_t out;

    memset(&out, 0, sizeof(out));
    if (!impl || !impl->vt.mload) {
        return out;
    }
    out = impl->vt.mload(parser, data);
    pk_pkg_stamp(&out, parser);
    return out;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package,
                           size_t *size, char **data)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);

    if (!package || !impl || !impl->vt.mflush) {
        if (size) {
            *size = 0;
        }
        if (data) {
            *data = NULL;
        }
        return PACKLIB_ERR_NOT_IMPLEMENTED;
    }
    pk_pkg_stamp(package, parser);
    return impl->vt.mflush(parser, package, size, data);
}

void packlib_package_mflush_free(char *data)
{
    free(data);
}
