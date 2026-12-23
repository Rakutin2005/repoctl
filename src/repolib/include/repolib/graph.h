#ifndef REPOLIB_GRAPH_H
#define REPOLIB_GRAPH_H

#include "repolib/types.h"

/* Graph is built explicitly from a repository; it borrows record pointers. */
int repolib_graph_build(const repolib_repository_t *repository,
                        repolib_dependency_graph_t **out);
void repolib_graph_destroy(repolib_dependency_graph_t *graph);

int repolib_graph_node_count(const repolib_dependency_graph_t *graph, size_t *out);
int repolib_graph_edge_count(const repolib_dependency_graph_t *graph, size_t *out);

int repolib_graph_nodes(const repolib_dependency_graph_t *graph,
                        repolib_package_record_t ***out, size_t *count);
void repolib_graph_nodes_free(repolib_package_record_t **nodes);

/* Returned records are borrowed; free only the array with *_records_free. */
int repolib_graph_dependencies(const repolib_dependency_graph_t *graph,
                               const char *name,
                               repolib_package_record_t ***out, size_t *count);
int repolib_graph_dependents(const repolib_dependency_graph_t *graph,
                             const char *name,
                             repolib_package_record_t ***out, size_t *count);
void repolib_graph_records_free(repolib_package_record_t **records);

int repolib_graph_has_cycle(const repolib_dependency_graph_t *graph, int *out);
int repolib_graph_topological(const repolib_dependency_graph_t *graph,
                              repolib_package_record_t ***out, size_t *count);
void repolib_graph_topological_free(repolib_package_record_t **order);

#endif /* REPOLIB_GRAPH_H */
