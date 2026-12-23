#include "repolib/graph.h"

#include "internal.h"

#include <stdlib.h>
#include <string.h>

rp_graph_node_t *rp_graph_node_by_record(repolib_dependency_graph_t *graph,
                                         const repolib_package_record_t *record)
{
    rp_graph_node_t *node;

    if (!graph || !record) {
        return NULL;
    }
    for (node = graph->nodes; node; node = node->next) {
        if (node->record == record) {
            return node;
        }
    }
    return NULL;
}

rp_graph_node_t *rp_graph_node_by_name(repolib_dependency_graph_t *graph,
                                       const char *name)
{
    rp_graph_node_t *node;

    if (!graph || !name) {
        return NULL;
    }
    for (node = graph->nodes; node; node = node->next) {
        if (node->record && node->record->name &&
            !strcmp(node->record->name, name)) {
            return node;
        }
    }
    return NULL;
}

size_t rp_graph_node_index(const repolib_dependency_graph_t *graph,
                           const rp_graph_node_t *wanted)
{
    const rp_graph_node_t *node;
    size_t index = 0;

    for (node = graph ? graph->nodes : NULL; node; node = node->next) {
        if (node == wanted) {
            return index;
        }
        index++;
    }
    return index;
}

int rp_graph_dfs_cycle(repolib_dependency_graph_t *graph,
                       rp_graph_node_t *node, unsigned char *state)
{
    size_t index;
    rp_edge_t *edge;

    if (!node) {
        return 0;
    }
    index = rp_graph_node_index(graph, node);
    if (state[index] == 1) {
        return 1;
    }
    if (state[index] == 2) {
        return 0;
    }
    state[index] = 1;
    for (edge = node->edges; edge; edge = edge->next) {
        rp_graph_node_t *target = rp_graph_node_by_record(graph, edge->target);
        if (rp_graph_dfs_cycle(graph, target, state)) {
            return 1;
        }
    }
    state[index] = 2;
    return 0;
}

int rp_graph_dfs_topo(repolib_dependency_graph_t *graph,
                      rp_graph_node_t *node, unsigned char *state,
                      repolib_package_record_t **order, size_t *used)
{
    size_t index;
    rp_edge_t *edge;

    if (!node) {
        return REPOLIB_OK;
    }
    index = rp_graph_node_index(graph, node);
    if (state[index] == 1) {
        return REPOLIB_ERR_CYCLE;
    }
    if (state[index] == 2) {
        return REPOLIB_OK;
    }
    state[index] = 1;
    for (edge = node->edges; edge; edge = edge->next) {
        rp_graph_node_t *target = rp_graph_node_by_record(graph, edge->target);
        int rc = rp_graph_dfs_topo(graph, target, state, order, used);
        if (rc != REPOLIB_OK) {
            return rc;
        }
    }
    state[index] = 2;
    order[*used] = node->record;
    (*used)++;
    return REPOLIB_OK;
}

int repolib_graph_build(const repolib_repository_t *repository,
                        repolib_dependency_graph_t **out)
{
    repolib_dependency_graph_t *graph;
    const repolib_package_record_t *record;
    rp_graph_node_t **tail;

    if (!repository || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    graph = (repolib_dependency_graph_t *)calloc(1, sizeof(*graph));
    if (!graph) {
        return REPOLIB_ERR_NOMEM;
    }

    tail = &graph->nodes;
    for (record = repository->records; record; record = record->next) {
        rp_graph_node_t *node = (rp_graph_node_t *)calloc(1, sizeof(*node));
        if (!node) {
            repolib_graph_destroy(graph);
            return REPOLIB_ERR_NOMEM;
        }
        node->record = (repolib_package_record_t *)record;
        *tail = node;
        tail = &node->next;
        graph->nnodes++;
    }

    for (record = repository->records; record; record = record->next) {
        rp_graph_node_t *source = rp_graph_node_by_record(graph, record);
        const repolib_version_node_t *version;

        for (version = record->head; version; version = version->next) {
            size_t index;

            if (!version->package) {
                continue;
            }
            for (index = 0; index < version->package->ndeps; index++) {
                const package_dependency_t *dep = &version->package->deps[index];
                repolib_package_record_t *target;
                rp_edge_t *edge;
                rp_edge_t **edge_tail;
                int duplicate = 0;

                if (dep->kind != PACKLIB_DEP_REQUIRES) {
                    continue;
                }
                target = rp_resolve(repository, dep);
                if (!target || !source || target == record) {
                    continue;
                }
                for (edge = source->edges; edge; edge = edge->next) {
                    if (edge->target == target) {
                        duplicate = 1;
                        break;
                    }
                }
                if (duplicate) {
                    continue;
                }
                edge = (rp_edge_t *)calloc(1, sizeof(*edge));
                if (!edge) {
                    repolib_graph_destroy(graph);
                    return REPOLIB_ERR_NOMEM;
                }
                if (rp_dependency_copy(dep, &edge->dependency) != REPOLIB_OK) {
                    free(edge);
                    repolib_graph_destroy(graph);
                    return REPOLIB_ERR_NOMEM;
                }
                edge->target = target;
                edge_tail = &source->edges;
                while (*edge_tail) {
                    edge_tail = &(*edge_tail)->next;
                }
                *edge_tail = edge;
                source->nedges++;
                graph->nedges++;
            }
        }
    }
    *out = graph;
    return REPOLIB_OK;
}

void repolib_graph_destroy(repolib_dependency_graph_t *graph)
{
    rp_graph_node_t *node;

    if (!graph) {
        return;
    }
    node = graph->nodes;
    while (node) {
        rp_graph_node_t *next = node->next;
        rp_edge_t *edge = node->edges;
        while (edge) {
            rp_edge_t *edge_next = edge->next;
            rp_dependency_free(&edge->dependency);
            free(edge);
            edge = edge_next;
        }
        free(node);
        node = next;
    }
    free(graph);
}

int repolib_graph_node_count(const repolib_dependency_graph_t *graph, size_t *out)
{
    if (!graph || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = graph->nnodes;
    return REPOLIB_OK;
}

int repolib_graph_edge_count(const repolib_dependency_graph_t *graph, size_t *out)
{
    if (!graph || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = graph->nedges;
    return REPOLIB_OK;
}

int repolib_graph_nodes(const repolib_dependency_graph_t *graph,
                        repolib_package_record_t ***out, size_t *count)
{
    repolib_package_record_t **list;
    const rp_graph_node_t *node;
    size_t index = 0;

    if (!graph || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = graph->nnodes;
    if (!graph->nnodes) {
        return REPOLIB_OK;
    }
    list = (repolib_package_record_t **)malloc(graph->nnodes * sizeof(*list));
    if (!list) {
        *count = 0;
        return REPOLIB_ERR_NOMEM;
    }
    for (node = graph->nodes; node; node = node->next) {
        list[index++] = node->record;
    }
    *out = list;
    return REPOLIB_OK;
}

void repolib_graph_nodes_free(repolib_package_record_t **nodes)
{
    free(nodes);
}

int repolib_graph_dependencies(const repolib_dependency_graph_t *graph,
                               const char *name,
                               repolib_package_record_t ***out, size_t *count)
{
    rp_graph_node_t *node;
    repolib_package_record_t **list;
    size_t total = 0;
    size_t index = 0;
    rp_edge_t *edge;

    if (!graph || !name || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    node = rp_graph_node_by_name((repolib_dependency_graph_t *)graph, name);
    if (!node) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    for (edge = node->edges; edge; edge = edge->next) {
        size_t earlier;
        rp_edge_t *prior;
        int duplicate = 0;

        for (prior = node->edges, earlier = 0; prior != edge;
             prior = prior->next, earlier++) {
            if (prior->target == edge->target) {
                duplicate = 1;
                break;
            }
        }
        (void)earlier;
        if (!duplicate) {
            total++;
        }
    }
    if (!total) {
        return REPOLIB_OK;
    }
    list = (repolib_package_record_t **)malloc(total * sizeof(*list));
    if (!list) {
        return REPOLIB_ERR_NOMEM;
    }
    for (edge = node->edges; edge; edge = edge->next) {
        rp_edge_t *prior;
        int duplicate = 0;

        for (prior = node->edges; prior != edge; prior = prior->next) {
            if (prior->target == edge->target) {
                duplicate = 1;
                break;
            }
        }
        if (!duplicate) {
            list[index++] = edge->target;
        }
    }
    *out = list;
    *count = total;
    return REPOLIB_OK;
}

int repolib_graph_dependents(const repolib_dependency_graph_t *graph,
                             const char *name,
                             repolib_package_record_t ***out, size_t *count)
{
    rp_graph_node_t *node;
    repolib_package_record_t **list;
    size_t total = 0;
    size_t index = 0;

    if (!graph || !name || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    for (node = graph->nodes; node; node = node->next) {
        rp_edge_t *edge;
        int present = 0;

        for (edge = node->edges; edge; edge = edge->next) {
            if (edge->target && edge->target->name &&
                !strcmp(edge->target->name, name)) {
                present = 1;
                break;
            }
        }
        if (present) {
            total++;
        }
    }
    if (!total) {
        return REPOLIB_OK;
    }
    list = (repolib_package_record_t **)malloc(total * sizeof(*list));
    if (!list) {
        return REPOLIB_ERR_NOMEM;
    }
    for (node = graph->nodes; node; node = node->next) {
        rp_edge_t *edge;
        int present = 0;

        for (edge = node->edges; edge; edge = edge->next) {
            if (edge->target && edge->target->name &&
                !strcmp(edge->target->name, name)) {
                present = 1;
                break;
            }
        }
        if (present) {
            list[index++] = node->record;
        }
    }
    *out = list;
    *count = total;
    return REPOLIB_OK;
}

void repolib_graph_records_free(repolib_package_record_t **records)
{
    free(records);
}

int repolib_graph_has_cycle(const repolib_dependency_graph_t *graph, int *out)
{
    unsigned char *state;
    const rp_graph_node_t *node;
    int cycle = 0;

    if (!graph || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (!graph->nnodes) {
        *out = 0;
        return REPOLIB_OK;
    }
    state = (unsigned char *)calloc(graph->nnodes, sizeof(*state));
    if (!state) {
        return REPOLIB_ERR_NOMEM;
    }
    for (node = graph->nodes; node; node = node->next) {
        if (rp_graph_dfs_cycle((repolib_dependency_graph_t *)graph,
                               (rp_graph_node_t *)node, state)) {
            cycle = 1;
            break;
        }
    }
    free(state);
    *out = cycle;
    return REPOLIB_OK;
}

int repolib_graph_topological(const repolib_dependency_graph_t *graph,
                              repolib_package_record_t ***out, size_t *count)
{
    unsigned char *state;
    repolib_package_record_t **order;
    const rp_graph_node_t *node;
    size_t used = 0;
    int rc = REPOLIB_OK;

    if (!graph || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    if (!graph->nnodes) {
        return REPOLIB_OK;
    }
    state = (unsigned char *)calloc(graph->nnodes, sizeof(*state));
    if (!state) {
        return REPOLIB_ERR_NOMEM;
    }
    order = (repolib_package_record_t **)malloc(graph->nnodes * sizeof(*order));
    if (!order) {
        free(state);
        return REPOLIB_ERR_NOMEM;
    }
    for (node = graph->nodes; node; node = node->next) {
        rc = rp_graph_dfs_topo((repolib_dependency_graph_t *)graph,
                               (rp_graph_node_t *)node, state, order, &used);
        if (rc != REPOLIB_OK) {
            break;
        }
    }
    free(state);
    if (rc != REPOLIB_OK) {
        free(order);
        return rc;
    }
    *out = order;
    *count = used;
    return REPOLIB_OK;
}

void repolib_graph_topological_free(repolib_package_record_t **order)
{
    free(order);
}
