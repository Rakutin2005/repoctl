#ifndef REPOLIB_REGISTRY_H
#define REPOLIB_REGISTRY_H

#include "repolib/types.h"

/*
 * The register is a singly linked chain of repolib_package_record_t objects.
 * Each record owns one singly linked repolib_version_node_t chain.
 * Insert/remove transfer ownership of the node; the record frees it later.
 */

int repolib_version_node_create(const package_t *package, unsigned flags,
                                repolib_version_node_t **out);
void repolib_version_node_free(repolib_version_node_t *node);

/* Insert after `after`; NULL means at the head of the version line. */
int repolib_version_line_insert(repolib_package_record_t *record,
                                repolib_version_node_t *node,
                                repolib_version_node_t *after);

/* Insert using packlib's version comparison; newest version becomes head. */
int repolib_version_line_insert_sorted(repolib_package_record_t *record,
                                       repolib_version_node_t *node);

/* Detach a node and transfer its ownership to the caller. */
int repolib_version_line_remove(repolib_package_record_t *record,
                                repolib_version_node_t *node);

int repolib_version_line_find(const repolib_package_record_t *record,
                              const package_meta_ver_t *version,
                              repolib_version_node_t **out);
int repolib_version_line_best(const repolib_package_record_t *record,
                              repolib_version_node_t **out);

int repolib_version_line_list(const repolib_package_record_t *record,
                              repolib_version_node_t ***out, size_t *count);
void repolib_version_line_list_free(repolib_version_node_t **list);

#endif /* REPOLIB_REGISTRY_H */
