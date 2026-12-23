#define _GNU_SOURCE
#include "internal.h"
#include "repolib/init.h"

#include <dlfcn.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

char *rp_strdup(const char *text)
{
    char *copy;
    size_t length;

    if (!text) {
        return NULL;
    }
    length = strlen(text) + 1;
    copy = (char *)malloc(length);
    if (copy) {
        memcpy(copy, text, length);
    }
    return copy;
}

void *rp_grow(void *array, size_t *capacity, size_t need, size_t element)
{
    size_t next;
    void *grown;

    if (!capacity || need <= *capacity) {
        return array;
    }
    next = *capacity ? *capacity : 8;
    while (next < need) {
        if (next > SIZE_MAX / 2) {
            return NULL;
        }
        next *= 2;
    }
    if (element && next > SIZE_MAX / element) {
        return NULL;
    }
    grown = realloc(array, next * element);
    if (grown) {
        *capacity = next;
    }
    return grown;
}

char *rp_version_key(const package_meta_ver_t *version)
{
    return version ? packlib_meta_ver_str(version) : NULL;
}

void rp_bind_symbol(void *symbol, void *target, size_t target_size)
{
    size_t copied;

    if (!target) {
        return;
    }
    if (!symbol) {
        memset(target, 0, target_size);
        return;
    }
    copied = sizeof(symbol);
    if (copied > target_size) {
        copied = target_size;
    }
    memcpy(target, &symbol, copied);
    if (target_size > copied) {
        memset((char *)target + copied, 0, target_size - copied);
    }
}

void *rp_module_symbol(const package_parser_t *parser, const char *name)
{
    void *symbol = packlib_module_symbol(parser, name);
    Dl_info mine;
    Dl_info found;
    union { int (*fn)(void); void *obj; } self;

    if (!symbol) {
        return NULL;
    }
    /*
     * dlsym() on a module handle also searches the module's dependencies.
     * A module linked against librepolib that does not define `name`
     * would hand back repolib's own dispatcher; calling it would recurse
     * forever. Report such a symbol as missing (REPOLIB_ERR_NOT_IMPLEMENTED).
     */
    self.fn = repolib_init;
    if (dladdr(self.obj, &mine) && dladdr(symbol, &found) &&
        mine.dli_fbase == found.dli_fbase) {
        return NULL;
    }
    return symbol;
}

static int rp_node_usable(const repolib_version_node_t *node)
{
    return node && node->package;
}

repolib_package_record_t *rp_resolve(const repolib_repository_t *repository,
                                     const package_dependency_t *dependency)
{
    repolib_package_record_t *record;
    repolib_version_node_t *node;

    if (!repository || !dependency || !dependency->name) {
        return NULL;
    }
    record = rp_record_find(repository, dependency->name);
    if (record) {
        for (node = record->head; node; node = node->next) {
            if (rp_node_usable(node) &&
                packlib_package_dependency_satisfies(node->package, dependency)) {
                return record;
            }
        }
    }
    for (record = repository->records; record; record = record->next) {
        for (node = record->head; node; node = node->next) {
            if (rp_node_usable(node) &&
                packlib_package_dependency_satisfies(node->package, dependency)) {
                return record;
            }
        }
    }
    return NULL;
}

void rp_dependency_free(package_dependency_t *dependency)
{
    if (!dependency) {
        return;
    }
    free(dependency->name);
    free(dependency->version_range);
    dependency->name = NULL;
    dependency->version_range = NULL;
    dependency->arch = PACKAGE_ARCH_UNKNOWN;
}

int rp_dependency_copy(const package_dependency_t *source,
                       package_dependency_t *target)
{
    if (!target) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    memset(target, 0, sizeof(*target));
    if (!source) {
        return REPOLIB_OK;
    }
    target->arch = source->arch;
    target->kind = source->kind;
    target->flags = source->flags;
    target->name = rp_strdup(source->name ? source->name : "");
    target->version_range = rp_strdup(source->version_range
                                      ? source->version_range : "");
    if (!target->name || !target->version_range) {
        rp_dependency_free(target);
        return REPOLIB_ERR_NOMEM;
    }
    return REPOLIB_OK;
}

repolib_package_record_t *rp_record_find(const repolib_repository_t *repository,
                                         const char *name)
{
    repolib_package_record_t *record;

    if (!repository || !name) {
        return NULL;
    }
    record = repository->records;
    while (record) {
        if (record->name && !strcmp(record->name, name)) {
            return record;
        }
        record = record->next;
    }
    return NULL;
}

repolib_version_node_t *rp_version_select(
    const repolib_package_record_t *record,
    const package_meta_ver_t *version)
{
    repolib_version_node_t *node;

    if (!record) {
        return NULL;
    }
    if (!version) {
        return record->head;
    }
    for (node = record->head; node; node = node->next) {
        if (packlib_meta_ver_cmp(&node->version, version) == 0) {
            return node;
        }
    }
    return NULL;
}
