#include "docker.h"

#include "repoctl_mc.h"

#include <stdlib.h>

/* Memory convention: 8-byte little-endian length + raw image archive bytes. */

char *docker_memory_wrap(const void *data, size_t size, size_t *out_size)
{
    return mc_memory_wrap(data, size, out_size);
}

const char *docker_memory_unwrap(const char *data, size_t *size)
{
    return mc_memory_unwrap(data, size);
}

void docker_memory_wrap_free(char *data)
{
    free(data);
}
