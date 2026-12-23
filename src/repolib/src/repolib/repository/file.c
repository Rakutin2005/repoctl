#include "repolib/repository/file.h"

#include "../internal.h"

int repolib_repository_fload(const package_parser_t *parser, const char *path,
                             repolib_repository_t **out)
{
    rp_fn_repository_fload fload = NULL;

    if (!parser || !path || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_fload"),
                   &fload, sizeof(fload));
    if (!fload) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return fload(parser, path, out);
}

int repolib_repository_fflush(const package_parser_t *parser,
                              repolib_repository_t *repository,
                              const char *path)
{
    rp_fn_repository_fflush fflush_fn = NULL;

    if (!parser || !repository || !path) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_fflush"),
                   &fflush_fn, sizeof(fflush_fn));
    if (!fflush_fn) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return fflush_fn(parser, repository, path);
}
