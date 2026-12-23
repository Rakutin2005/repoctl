#ifndef DEB_H
#define DEB_H

#include <stddef.h>

/* Memory convention: 8-byte little-endian length followed by payload. */
char *deb_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *deb_memory_unwrap(const char *data, size_t *size);
void deb_memory_wrap_free(char *data);

/*
 * dpkg version ordering ("[epoch:]upstream[-revision]", '~' sorts before
 * everything, letters before non-letters). Returns <0, 0, >0.
 */
int deb_version_compare(const char *a, const char *b);

#endif /* DEB_H */
