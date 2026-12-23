#include "packlib/error.h"

const char *packlib_strerror(int rc)
{
    switch (rc) {
    case PACKLIB_OK:                    return "ok";
    case PACKLIB_ERR_NOT_IMPLEMENTED:   return "not implemented";
    case PACKLIB_ERR_INVALID_ARG:       return "invalid argument";
    case PACKLIB_ERR_NOT_FOUND:         return "not found";
    case PACKLIB_ERR_NOMEM:             return "out of memory";
    case PACKLIB_ERR_IO:                return "i/o error";
    case PACKLIB_ERR_PARSE:             return "parse error";
    case PACKLIB_ERR_UNSUPPORTED:       return "unsupported";
    default:                            return "unknown error";
    }
}
