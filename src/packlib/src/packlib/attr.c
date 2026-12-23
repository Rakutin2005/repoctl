#include "packlib/attr.h"

#include "model.h"

#include <string.h>

int packlib_package_attr_set(package_t *package, const char *key, const char *value)
{
    if (!package || !key || !*key) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    pk_attr_remove(package, key);
    return pk_attr_add(package, key, value);
}

int packlib_package_attr_add(package_t *package, const char *key, const char *value)
{
    return pk_attr_add(package, key, value);
}

const char *packlib_package_attr_get(const package_t *package, const char *key)
{
    return packlib_package_attr_nth(package, key, 0);
}

size_t packlib_package_attr_count(const package_t *package, const char *key)
{
    size_t i;
    size_t n = 0;

    if (!package || !key) {
        return 0;
    }
    for (i = 0; i < package->nattrs; i++) {
        if (!strcmp(package->attrs[i].key, key)) {
            n++;
        }
    }
    return n;
}

const char *packlib_package_attr_nth(const package_t *package, const char *key, size_t n)
{
    size_t i;

    if (!package || !key) {
        return NULL;
    }
    for (i = 0; i < package->nattrs; i++) {
        if (!strcmp(package->attrs[i].key, key)) {
            if (!n) {
                return package->attrs[i].value;
            }
            n--;
        }
    }
    return NULL;
}

size_t packlib_package_attr_remove(package_t *package, const char *key)
{
    return pk_attr_remove(package, key);
}

size_t packlib_package_attr_total(const package_t *package)
{
    return package ? package->nattrs : 0;
}

int packlib_package_attr_at(const package_t *package, size_t index,
                            const char **key, const char **value)
{
    if (!package || index >= package->nattrs) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    if (key) {
        *key = package->attrs[index].key;
    }
    if (value) {
        *value = package->attrs[index].value;
    }
    return PACKLIB_OK;
}
