#include "repolib/registry.h"
#include "repolib/repository.h"

#include "internal.h"

#include "packlib/metadata.h"

#include <stdlib.h>
#include <string.h>

int repolib_version_node_create(const package_t *package, unsigned flags,
                                repolib_version_node_t **out)
{
    repolib_version_node_t *node;
    package_t *owned;
    int rc;

    if (!package || !out ||
        !((flags == REPOLIB_ENTRY_BORROW_PACKAGE) ||
          (flags == REPOLIB_ENTRY_CLONE_PACKAGE))) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    node = (repolib_version_node_t *)calloc(1, sizeof(*node));
    if (!node) {
        return REPOLIB_ERR_NOMEM;
    }
    rc = packlib_package_version(package, &node->version);
    if (rc != PACKLIB_OK) {
        free(node);
        return rc == PACKLIB_ERR_NOMEM ? REPOLIB_ERR_NOMEM : REPOLIB_ERR_INVALID_ARG;
    }
    node->key = rp_version_key(&node->version);
    if (!node->key) {
        packlib_meta_ver_free(node->version.version);
        packlib_meta_ver_free(node->version.release);
        free(node);
        return REPOLIB_ERR_NOMEM;
    }
    node->arch = package->arch;

    if (flags == REPOLIB_ENTRY_BORROW_PACKAGE) {
        node->package = package;
    } else {
        owned = (package_t *)malloc(sizeof(*owned));
        if (!owned) {
            repolib_version_node_free(node);
            return REPOLIB_ERR_NOMEM;
        }
        *owned = packlib_package_clone(package);
        if (!owned->root) {
            free(owned);
            repolib_version_node_free(node);
            return REPOLIB_ERR_NOMEM;
        }
        node->package = owned;
    }
    node->flags = flags;
    node->next = NULL;
    *out = node;
    return REPOLIB_OK;
}

void repolib_version_node_free(repolib_version_node_t *node)
{
    if (!node) {
        return;
    }
    if ((node->flags & REPOLIB_ENTRY_CLONE_PACKAGE) && node->package) {
        package_t *owned = (package_t *)node->package;
        packlib_package_destroy(owned);
        free(owned);
    }
    repolib_string_free(node->key);
    packlib_meta_ver_free(node->version.version);
    packlib_meta_ver_free(node->version.release);
    free(node);
}

repolib_version_node_t *rp_version_clone(const repolib_version_node_t *source)
{
    repolib_version_node_t *copy = NULL;

    if (!source || !source->package) {
        return NULL;
    }
    if (repolib_version_node_create(source->package, source->flags, &copy) != REPOLIB_OK) {
        return NULL;
    }
    return copy;
}

int repolib_version_line_insert(repolib_package_record_t *record,
                                repolib_version_node_t *node,
                                repolib_version_node_t *after)
{
    repolib_version_node_t *cursor;

    if (!record || !node) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    node->next = NULL;
    if (!after) {
        node->next = record->head;
        record->head = node;
        return REPOLIB_OK;
    }
    for (cursor = record->head; cursor; cursor = cursor->next) {
        if (cursor == after) {
            node->next = cursor->next;
            cursor->next = node;
            return REPOLIB_OK;
        }
    }
    return REPOLIB_ERR_NOT_FOUND;
}

int repolib_version_line_insert_sorted(repolib_package_record_t *record,
                                       repolib_version_node_t *node)
{
    repolib_version_node_t *cursor;

    if (!record || !node) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    node->next = NULL;
    if (!record->head ||
        packlib_meta_ver_cmp(&node->version, &record->head->version) > 0) {
        node->next = record->head;
        record->head = node;
        return REPOLIB_OK;
    }
    cursor = record->head;
    while (cursor->next &&
           packlib_meta_ver_cmp(&node->version, &cursor->next->version) <= 0) {
        cursor = cursor->next;
    }
    node->next = cursor->next;
    cursor->next = node;
    return REPOLIB_OK;
}

int repolib_version_line_remove(repolib_package_record_t *record,
                                repolib_version_node_t *node)
{
    repolib_version_node_t *cursor;
    repolib_version_node_t *previous = NULL;

    if (!record || !node) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    for (cursor = record->head; cursor; cursor = cursor->next) {
        if (cursor == node) {
            if (previous) {
                previous->next = cursor->next;
            } else {
                record->head = cursor->next;
            }
            node->next = NULL;
            return REPOLIB_OK;
        }
        previous = cursor;
    }
    return REPOLIB_ERR_NOT_FOUND;
}

int repolib_version_line_find(const repolib_package_record_t *record,
                              const package_meta_ver_t *version,
                              repolib_version_node_t **out)
{
    repolib_version_node_t *node;

    if (!record || !version || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    node = rp_version_select(record, version);
    if (!node) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    *out = node;
    return REPOLIB_OK;
}

int repolib_version_line_best(const repolib_package_record_t *record,
                              repolib_version_node_t **out)
{
    if (!record || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (!record->head) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    *out = record->head;
    return REPOLIB_OK;
}

int repolib_version_line_list(const repolib_package_record_t *record,
                              repolib_version_node_t ***out, size_t *count)
{
    repolib_version_node_t **list;
    const repolib_version_node_t *node;
    size_t total = 0;
    size_t index = 0;

    if (!record || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    for (node = record->head; node; node = node->next) {
        total++;
    }
    if (!total) {
        return REPOLIB_OK;
    }
    list = (repolib_version_node_t **)malloc(total * sizeof(*list));
    if (!list) {
        return REPOLIB_ERR_NOMEM;
    }
    for (node = record->head; node; node = node->next) {
        list[index++] = (repolib_version_node_t *)node;
    }
    *out = list;
    *count = total;
    return REPOLIB_OK;
}

void repolib_version_line_list_free(repolib_version_node_t **list)
{
    free(list);
}
