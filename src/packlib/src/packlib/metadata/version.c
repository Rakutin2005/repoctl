#include "packlib/metadata/version.h"

#include "../model.h"

#include <stdlib.h>

int packlib_meta_ver_parse(const char *text, package_meta_ver_t *version)
{
    return pk_ver_parse(text, version);
}

int packlib_meta_ver_cmp(const package_meta_ver_t *a, const package_meta_ver_t *b)
{
    return pk_ver_cmp(a, b);
}

char *packlib_meta_ver_str(const package_meta_ver_t *version)
{
    return pk_ver_format(version);
}

void packlib_meta_ver_free(char *text)
{
    free(text);
}
