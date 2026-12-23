#ifndef PACMAN_H
#define PACMAN_H

#include <stddef.h>

/*
 * pacman (Arch Linux) format module for packlib/repolib.
 *
 * Memory convention: 8-byte little-endian length followed by the raw
 * .pkg.tar.* bytes (packlib_package_mload / packlib_package_mflush).
 */
char *pacman_memory_wrap(const void *data, size_t size, size_t *out_size);
const char *pacman_memory_unwrap(const char *data, size_t *size);
void pacman_memory_wrap_free(char *data);

#endif /* PACMAN_H */
