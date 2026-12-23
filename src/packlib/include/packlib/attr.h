#ifndef PACKLIB_ATTR_H
#define PACKLIB_ATTR_H

#include "packlib/types.h"

/*
 * Package attributes: ordered, repeatable key/value text pairs owned by the
 * package object. They carry format-specific metadata that has no dedicated
 * field in package_t (description, url, checksums, file location, ...).
 *
 * Well-known keys used by the bundled modules and repoctld:
 *   description, url, packager, group, maintainer, section, priority,
 *   build.time, file.name, file.size, file.mtime, file.sha256,
 *   installed.size, location
 */

/* Replace every value of `key` with one value. */
int packlib_package_attr_set(package_t *package, const char *key, const char *value);
/* Append one more value of `key`. */
int packlib_package_attr_add(package_t *package, const char *key, const char *value);
/* First value of `key` or NULL. The pointer is borrowed from the package. */
const char *packlib_package_attr_get(const package_t *package, const char *key);
/* Number of values stored under `key`. */
size_t packlib_package_attr_count(const package_t *package, const char *key);
/* n-th (0-based) value of `key` or NULL. Borrowed. */
const char *packlib_package_attr_nth(const package_t *package, const char *key, size_t n);
/* Remove every value of `key`; returns the number of removed values. */
size_t packlib_package_attr_remove(package_t *package, const char *key);
/* Total number of attributes and positional access (borrowed pointers). */
size_t packlib_package_attr_total(const package_t *package);
int packlib_package_attr_at(const package_t *package, size_t index,
                            const char **key, const char **value);

#endif /* PACKLIB_ATTR_H */
