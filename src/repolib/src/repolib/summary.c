#include "repolib/summary.h"
#include "repolib/dependency.h"
#include "repolib/graph.h"

#include "internal.h"

#include <stdlib.h>
#include <string.h>

int repolib_summary_build(const repolib_repository_t *repository,
                          const repolib_dependency_graph_t *graph,
                          repolib_summary_t **out)
{
    repolib_summary_t *summary;
    const repolib_package_record_t *record;
    const repolib_version_node_t *version;
    package_architecture_t *architectures = NULL;
    size_t architecture_capacity = 0;
    size_t architecture_count = 0;
    repolib_package_record_t **missing = NULL;
    size_t missing_capacity = 0;
    size_t missing_count = 0;
    size_t records = 0;
    size_t versions = 0;
    size_t dependencies = 0;
    int cycles = 0;
    int rc;

    if (!repository || !graph || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;

    rc = repolib_graph_node_count(graph, &records);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    rc = repolib_graph_edge_count(graph, &dependencies);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    rc = repolib_graph_has_cycle(graph, &cycles);
    if (rc != REPOLIB_OK) {
        return rc;
    }

    summary = (repolib_summary_t *)calloc(1, sizeof(*summary));
    if (!summary) {
        return REPOLIB_ERR_NOMEM;
    }

    for (record = repository->records; record; record = record->next) {
        const repolib_version_node_t *best = rp_version_select(record, NULL);
        size_t index;

        for (version = record->head; version; version = version->next) {
            versions++;
            for (index = 0; index < architecture_count; index++) {
                if (architectures[index] == version->arch) {
                    break;
                }
            }
            if (index == architecture_count) {
                void *grown = rp_grow(architectures, &architecture_capacity,
                                      architecture_count + 1,
                                      sizeof(*architectures));
                if (!grown) {
                    free(architectures);
                    free(missing);
                    free(summary);
                    return REPOLIB_ERR_NOMEM;
                }
                architectures = (package_architecture_t *)grown;
                architectures[architecture_count++] = version->arch;
            }
        }

        if (best && best->package) {
            for (index = 0; index < best->package->ndeps; index++) {
                int is_missing = 0;

                if (best->package->deps[index].kind != PACKLIB_DEP_REQUIRES) {
                    continue;
                }
                rc = repolib_repository_missing(repository,
                                                &best->package->deps[index],
                                                &is_missing);
                if (rc != REPOLIB_OK) {
                    free(architectures);
                    free(missing);
                    free(summary);
                    return rc;
                }
                if (is_missing) {
                    void *grown = rp_grow(missing, &missing_capacity,
                                          missing_count + 1, sizeof(*missing));
                    if (!grown) {
                        free(architectures);
                        free(missing);
                        free(summary);
                        return REPOLIB_ERR_NOMEM;
                    }
                    missing = (repolib_package_record_t **)grown;
                    missing[missing_count] = (repolib_package_record_t *)record;
                    missing_count++;
                    summary->missing++;
                    break; /* one record per missing package is enough */
                }
            }
        }
    }

    summary->records = records;
    summary->versions = versions;
    summary->dependencies = dependencies;
    summary->architectures = architectures;
    summary->architecture_count = architecture_count;
    summary->missing_records = missing;
    summary->missing_count = missing_count;
    summary->has_cycles = cycles;
    *out = summary;
    return REPOLIB_OK;
}

void repolib_summary_destroy(repolib_summary_t *summary)
{
    if (!summary) {
        return;
    }
    free(summary->architectures);
    free(summary->missing_records);
    free(summary);
}

int repolib_summary_counts(const repolib_summary_t *summary,
                           size_t *records, size_t *versions,
                           size_t *dependencies, size_t *missing)
{
    if (!summary || !records || !versions || !dependencies || !missing) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *records = summary->records;
    *versions = summary->versions;
    *dependencies = summary->dependencies;
    *missing = summary->missing;
    return REPOLIB_OK;
}

int repolib_summary_architectures(const repolib_summary_t *summary,
                                  package_architecture_t **out, size_t *count)
{
    package_architecture_t *copy;

    if (!summary || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = summary->architecture_count;
    if (!summary->architecture_count) {
        return REPOLIB_OK;
    }
    copy = (package_architecture_t *)malloc(summary->architecture_count *
                                            sizeof(*copy));
    if (!copy) {
        *count = 0;
        return REPOLIB_ERR_NOMEM;
    }
    memcpy(copy, summary->architectures,
           summary->architecture_count * sizeof(*copy));
    *out = copy;
    return REPOLIB_OK;
}

void repolib_summary_architectures_free(package_architecture_t *architectures)
{
    free(architectures);
}

int repolib_summary_missing(const repolib_summary_t *summary,
                            repolib_package_record_t ***out, size_t *count)
{
    repolib_package_record_t **copy;

    if (!summary || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = summary->missing_count;
    if (!summary->missing_count) {
        return REPOLIB_OK;
    }
    copy = (repolib_package_record_t **)malloc(summary->missing_count *
                                               sizeof(*copy));
    if (!copy) {
        *count = 0;
        return REPOLIB_ERR_NOMEM;
    }
    memcpy(copy, summary->missing_records,
           summary->missing_count * sizeof(*copy));
    *out = copy;
    return REPOLIB_OK;
}

void repolib_summary_missing_free(repolib_package_record_t **records)
{
    free(records);
}

int repolib_summary_has_cycles(const repolib_summary_t *summary, int *out)
{
    if (!summary || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = summary->has_cycles;
    return REPOLIB_OK;
}
