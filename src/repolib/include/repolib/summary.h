#ifndef REPOLIB_SUMMARY_H
#define REPOLIB_SUMMARY_H

#include "repolib/types.h"

/* The graph argument is mandatory: nothing is built or cached implicitly. */
int repolib_summary_build(const repolib_repository_t *repository,
                          const repolib_dependency_graph_t *graph,
                          repolib_summary_t **out);
void repolib_summary_destroy(repolib_summary_t *summary);

/* counts: records, versions, dependency edges, missing dependencies. */
int repolib_summary_counts(const repolib_summary_t *summary,
                           size_t *records, size_t *versions,
                           size_t *dependencies, size_t *missing);
int repolib_summary_architectures(const repolib_summary_t *summary,
                                  package_architecture_t **out, size_t *count);
void repolib_summary_architectures_free(package_architecture_t *architectures);
int repolib_summary_missing(const repolib_summary_t *summary,
                            repolib_package_record_t ***out, size_t *count);
void repolib_summary_missing_free(repolib_package_record_t **records);
int repolib_summary_has_cycles(const repolib_summary_t *summary, int *out);

#endif /* REPOLIB_SUMMARY_H */
