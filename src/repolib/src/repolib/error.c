#include "repolib/error.h"

const char *repolib_strerror(int rc)
{
    switch (rc) {
    case REPOLIB_OK:                    return "ok";
    case REPOLIB_ERR_NOT_IMPLEMENTED:   return "not implemented";
    case REPOLIB_ERR_INVALID_ARG:       return "invalid argument";
    case REPOLIB_ERR_NOT_FOUND:         return "not found";
    case REPOLIB_ERR_NOMEM:             return "out of memory";
    case REPOLIB_ERR_IO:                return "i/o error";
    case REPOLIB_ERR_PARSE:             return "parse error";
    case REPOLIB_ERR_UNSUPPORTED:       return "unsupported";
    case REPOLIB_ERR_CONFLICT:          return "conflict";
    case REPOLIB_ERR_CYCLE:             return "dependency cycle";
    default:                            return "unknown error";
    }
}
