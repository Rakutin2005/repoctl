#ifndef PACKLIB_DISPATCH_H
#define PACKLIB_DISPATCH_H

#include "packlib/types.h"

#include <dlfcn.h>

/*
 * One parser instance = one dlopen handle + the four format functions.
 * Filled explicitly by packlib_module_fload() from symbols named exactly
 * as the public API. No registry, no global state, no implicit fallback.
 */

typedef package_t (*pk_fn_fload)(const package_parser_t *, const char *);
typedef int (*pk_fn_fflush)(const package_parser_t *, package_t *, const char *);
typedef package_t (*pk_fn_mload)(const package_parser_t *, const char *);
typedef int (*pk_fn_mflush)(const package_parser_t *, package_t *, size_t *, char **);
typedef const char *(*pk_fn_module_name)(const package_parser_t *);

typedef struct pk_vtable {
    pk_fn_fload       fload;
    pk_fn_fflush      fflush;
    pk_fn_mload       mload;
    pk_fn_mflush      mflush;
    pk_fn_module_name module_name;
} pk_vtable_t;

typedef struct pk_parser_impl {
    void *dl;
    pk_vtable_t vt;
} pk_parser_impl_t;

static inline pk_parser_impl_t *pk_impl(const package_parser_t *parser)
{
    return parser ? (pk_parser_impl_t *)parser->_impl : NULL;
}

static inline const pk_parser_impl_t *pk_impl_c(const package_parser_t *parser)
{
    return parser ? (const pk_parser_impl_t *)parser->_impl : NULL;
}

static inline void *pk_sym(void *dl, const char *name)
{
    return dl ? dlsym(dl, name) : NULL;
}

#define PK_BIND(field, type, dl, name)                                  \
    do {                                                                \
        void *pk_s_ = pk_sym((dl), (name));                             \
        union { void *obj; type fn; } pk_u_;                            \
        pk_u_.obj = pk_s_;                                              \
        (field) = pk_u_.fn;                                             \
    } while (0)

#endif /* PACKLIB_DISPATCH_H */
