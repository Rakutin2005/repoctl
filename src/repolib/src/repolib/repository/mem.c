#include "repolib/repository/mem.h"

#include "../internal.h"

#include <stdlib.h>

int repolib_repository_mload(const package_parser_t *parser,
                             const char *data, size_t size,
                             repolib_repository_t **out)
{
    rp_fn_repository_mload mload = NULL;

    if (!parser || (!size && !data) || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_mload"),
                   &mload, sizeof(mload));
    if (!mload) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return mload(parser, data, size, out);
}

int repolib_repository_mflush(const package_parser_t *parser,
                              repolib_repository_t *repository,
                              size_t *size, char **data)
{
    rp_fn_repository_mflush mflush = NULL;

    if (!parser || !repository || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_mflush"),
                   &mflush, sizeof(mflush));
    if (!mflush) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return mflush(parser, repository, size, data);
}

void repolib_repository_mflush_free(char *data)
{
    free(data);
}
