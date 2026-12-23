#include "deb.h"

#include "repoctl_mc.h"

#include <stdlib.h>

char *deb_memory_wrap(const void *data, size_t size, size_t *out_size)
{
    return mc_memory_wrap(data, size, out_size);
}

const char *deb_memory_unwrap(const char *data, size_t *size)
{
    return mc_memory_unwrap(data, size);
}

void deb_memory_wrap_free(char *data)
{
    free(data);
}
