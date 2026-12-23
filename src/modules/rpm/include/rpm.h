#ifndef RPM_H
#define RPM_H

#include <stddef.h>

/*
 * Memory convention helpers of the rpm module: an 8-byte little-endian
 * length prefix followed by the raw .rpm bytes.
 */
char *rpm_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *rpm_memory_unwrap(const char *data, size_t *size);
void rpm_memory_wrap_free(char *data);

#endif
