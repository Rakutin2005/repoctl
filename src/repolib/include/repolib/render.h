#ifndef REPOLIB_RENDER_H
#define REPOLIB_RENDER_H

#include "repolib/types.h"

/*
 * Rendering/serialization is NOT implemented by repolib. Every entry point is
 * taken explicitly from the same module instance that backs `parser`:
 * repolib uses packlib_module_symbol(parser, "<symbol>") and calls the result.
 *
 * The prototypes are identical to the ones a module exports, so a module
 * can include this header for its own definitions.
 *
 * `target` is an optional module-defined hint (e.g. format/profile name).
 * `data` is allocated by the module and released with repolib_render_free().
 *
 * Convention used by the bundled modules and repoctld:
 *   repolib_repository_render(target NULL) -> serialized repolib bundle
 *     (see repolib/bundle.h) with every metadata file of the repository;
 *   repolib_registry_render   -> human readable register listing;
 *   repolib_graph_render      -> Graphviz DOT ("dot") or edge list ("text");
 *   repolib_summary_render    -> "key: value" text.
 */

typedef int (*repolib_render_repository_fn)(const package_parser_t *,
                                            const repolib_repository_t *,
                                            const char *, size_t *, char **);
typedef int (*repolib_render_registry_fn)(const package_parser_t *,
                                          const repolib_repository_t *,
                                          const char *, size_t *, char **);
typedef int (*repolib_render_graph_fn)(const package_parser_t *,
                                       const repolib_dependency_graph_t *,
                                       const char *, size_t *, char **);
typedef int (*repolib_render_summary_fn)(const package_parser_t *,
                                         const repolib_summary_t *,
                                         const char *, size_t *, char **);

int repolib_repository_render(const package_parser_t *parser,
                              const repolib_repository_t *repository,
                              const char *target, size_t *size, char **data);
int repolib_registry_render(const package_parser_t *parser,
                              const repolib_repository_t *repository,
                            const char *target, size_t *size, char **data);
int repolib_graph_render(const package_parser_t *parser,
                              const repolib_dependency_graph_t *graph,
                         const char *target, size_t *size, char **data);
int repolib_summary_render(const package_parser_t *parser,
                              const repolib_summary_t *summary,
                           const char *target, size_t *size, char **data);

void repolib_render_free(char *data);

#endif /* REPOLIB_RENDER_H */
