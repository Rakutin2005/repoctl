#include "repolib/index.h"

#include "internal.h"

#include <stdlib.h>

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out)
{
    repolib_index_fn index = NULL;

    if (!parser || !dir || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_index"), &index,
                   sizeof(index));
    if (!index) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return index(parser, dir, out);
}

int repolib_repository_import(const package_parser_t *parser, const char *dir,
                              const char *file, const package_t *package,
                              const char *version, unsigned flags, char **location)
{
    repolib_import_fn import = NULL;

    if (!parser || !dir || !file || !package || !version || !location) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *location = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_import"), &import,
                   sizeof(import));
    if (!import) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return import(parser, dir, file, package, version, flags, location);
}

int repolib_module_has_index(const package_parser_t *parser)
{
    return parser && rp_module_symbol(parser, "repolib_repository_index") != NULL;
}

int repolib_module_has_import(const package_parser_t *parser)
{
    return parser && rp_module_symbol(parser, "repolib_repository_import") != NULL;
}
