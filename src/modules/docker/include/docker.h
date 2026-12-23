#ifndef DOCKER_H
#define DOCKER_H

#include <stddef.h>

/* Memory convention: 8-byte little-endian length + raw image archive bytes. */
char *docker_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *docker_memory_unwrap(const char *data, size_t *size);
void docker_memory_wrap_free(char *data);

#endif /* DOCKER_H */
