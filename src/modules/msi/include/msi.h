#ifndef MSI_H
#define MSI_H

#include <stddef.h>

char *msi_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *msi_memory_unwrap(const char *data, size_t *size);
void msi_memory_wrap_free(char *data);

#endif
