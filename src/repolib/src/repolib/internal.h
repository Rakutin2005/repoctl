#ifndef REPOLIB_INTERNAL_H
#define REPOLIB_INTERNAL_H

#include "repolib/types.h"

#include "packlib/metadata/version.h"
#include "packlib/module.h"
#include "packlib/package.h"
#include "packlib/dependency.h"

/*
 * Internal layouts. Nothing here is allocated by library startup code:
 * every instance is created by an explicit repolib_* call.
 */

struct repolib_repository {
    char *name;
    repolib_package_record_t *records;
    const package_parser_t *parser;
    char **attr_keys;
    char **attr_values;
    size_t nattrs;
    size_t cap_attrs;
};

typedef struct rp_edge {
    repolib_package_record_t *target; /* borrowed from the source repository */
    package_dependency_t dependency;  /* owned copy */
    struct rp_edge *next;
} rp_edge_t;

typedef struct rp_graph_node {
    repolib_package_record_t *record; /* borrowed */
    rp_edge_t *edges;
    size_t nedges;
    size_t capedges;
    struct rp_graph_node *next;
} rp_graph_node_t;

struct repolib_dependency_graph {
    rp_graph_node_t *nodes;
    size_t nnodes;
    size_t nedges;
};

struct repolib_summary {
    size_t records;
    size_t versions;
    size_t dependencies;
    size_t missing;
    package_architecture_t *architectures;
    size_t architecture_count;
    repolib_package_record_t **missing_records; /* borrowed */
    size_t missing_count;
    int has_cycles;
};

/* Explicit helpers. No static storage, no implicit initialisation. */
char *rp_strdup(const char *text);
void *rp_grow(void *array, size_t *capacity, size_t need, size_t element);
char *rp_version_key(const package_meta_ver_t *version);
void rp_bind_symbol(void *symbol, void *target, size_t target_size);
void *rp_module_symbol(const package_parser_t *parser, const char *name);

typedef int (*rp_fn_repository_fload)(const package_parser_t *, const char *,
                                      repolib_repository_t **);
typedef int (*rp_fn_repository_fflush)(const package_parser_t *,
                                       repolib_repository_t *, const char *);
typedef int (*rp_fn_repository_mload)(const package_parser_t *, const char *,
                                      size_t, repolib_repository_t **);
typedef int (*rp_fn_repository_mflush)(const package_parser_t *,
                                       repolib_repository_t *, size_t *, char **);

void rp_dependency_free(package_dependency_t *dependency);
int rp_dependency_copy(const package_dependency_t *source,
                       package_dependency_t *target);
repolib_version_node_t *rp_version_clone(const repolib_version_node_t *source);

/* Record whose package satisfies `dependency` by name or by PROVIDES. */
repolib_package_record_t *rp_resolve(const repolib_repository_t *repository,
                                     const package_dependency_t *dependency);
int rp_attrs_copy(const repolib_repository_t *source, repolib_repository_t *target);
void rp_attrs_clear(repolib_repository_t *repository);

repolib_package_record_t *rp_record_find(const repolib_repository_t *repository,
                                         const char *name);
repolib_version_node_t *rp_version_select(
    const repolib_package_record_t *record,
    const package_meta_ver_t *version);

rp_graph_node_t *rp_graph_node_by_record(repolib_dependency_graph_t *graph,
                                         const repolib_package_record_t *record);
rp_graph_node_t *rp_graph_node_by_name(repolib_dependency_graph_t *graph,
                                       const char *name);
size_t rp_graph_node_index(const repolib_dependency_graph_t *graph,
                           const rp_graph_node_t *wanted);
int rp_graph_dfs_cycle(repolib_dependency_graph_t *graph,
                       rp_graph_node_t *node, unsigned char *state);
int rp_graph_dfs_topo(repolib_dependency_graph_t *graph,
                      rp_graph_node_t *node, unsigned char *state,
                      repolib_package_record_t **order, size_t *used);

#endif /* REPOLIB_INTERNAL_H */
