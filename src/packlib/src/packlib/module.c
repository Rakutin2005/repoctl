#define _POSIX_C_SOURCE 200809L

#include "packlib/module.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"

#include "dispatch.h"

#include <stdlib.h>

#define pk_is_self(bound, own) pk_same_fn((void (*)(void))(bound), (void (*)(void))(own))

static int pk_same_fn(void (*a)(void), void (*b)(void))
{
    return a && a == b;
}

package_parser_t *packlib_module_fload(const char *path)
{
    package_parser_t *parser;
    pk_parser_impl_t *impl;
    void *dl;

    if (!path) {
        return NULL;
    }
    dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!dl) {
        return NULL;
    }
    impl = (pk_parser_impl_t *)calloc(1, sizeof(*impl));
    if (!impl) {
        dlclose(dl);
        return NULL;
    }
    impl->dl = dl;
    PK_BIND(impl->vt.fload, pk_fn_fload, dl, "packlib_package_fload");
    PK_BIND(impl->vt.fflush, pk_fn_fflush, dl, "packlib_package_fflush");
    PK_BIND(impl->vt.mload, pk_fn_mload, dl, "packlib_package_mload");
    PK_BIND(impl->vt.mflush, pk_fn_mflush, dl, "packlib_package_mflush");
    PK_BIND(impl->vt.module_name, pk_fn_module_name, dl, "packlib_module_name");

    /*
     * A module that does not define a symbol itself but links against
     * libpacklib would hand back the library dispatcher (dlsym searches the
     * module's dependencies too). Treat that as "missing" instead of
     * recursing forever.
     */
    if (pk_is_self(impl->vt.fload, packlib_package_fload) ||
        pk_is_self(impl->vt.fflush, packlib_package_fflush) ||
        pk_is_self(impl->vt.mload, packlib_package_mload) ||
        pk_is_self(impl->vt.mflush, packlib_package_mflush)) {
        dlclose(dl);
        free(impl);
        return NULL;
    }
    if (pk_is_self(impl->vt.module_name, packlib_module_name)) {
        impl->vt.module_name = NULL;
    }
    if (!impl->vt.fload || !impl->vt.fflush ||
        !impl->vt.mload || !impl->vt.mflush) {
        dlclose(dl);
        free(impl);
        return NULL;
    }

    parser = (package_parser_t *)calloc(1, sizeof(*parser));
    if (!parser) {
        dlclose(dl);
        free(impl);
        return NULL;
    }
    parser->_impl = impl;
    return parser;
}

package_parser_t *packlib_module_probe(const char *path)
{
    return packlib_module_fload(path);
}

const char *packlib_module_name(const package_parser_t *parser)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);

    return impl && impl->vt.module_name ? impl->vt.module_name(parser) : NULL;
}

void *packlib_module_symbol(const package_parser_t *parser, const char *name)
{
    const pk_parser_impl_t *impl = pk_impl_c(parser);

    if (!impl || !impl->dl || !name || !*name) {
        return NULL;
    }
    return pk_sym(impl->dl, name);
}

void packlib_module_unload(package_parser_t *parser)
{
    pk_parser_impl_t *impl;

    if (!parser) {
        return;
    }
    impl = pk_impl(parser);
    if (impl) {
        if (impl->dl) {
            dlclose(impl->dl);
        }
        free(impl);
    }
    parser->_impl = NULL;
    free(parser);
}
