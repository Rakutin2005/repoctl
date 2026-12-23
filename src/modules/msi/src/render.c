#define _POSIX_C_SOURCE 200809L

#include "repolib/graph.h"
#include "repolib/summary.h"
#include "repolib/repository.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int repolib_repository_render(const package_parser_t *parser, const repolib_repository_t *repository, const char *target, size_t *size, char **data);
int repolib_registry_render(const package_parser_t *parser, const repolib_repository_t *repository, const char *target, size_t *size, char **data);
int repolib_graph_render(const package_parser_t *parser, const repolib_dependency_graph_t *graph, const char *target, size_t *size, char **data);
int repolib_summary_render(const package_parser_t *parser, const repolib_summary_t *summary, const char *target, size_t *size, char **data);

int repolib_repository_render(const package_parser_t *parser, const repolib_repository_t *repository, const char *target, size_t *size, char **data)
{
    char *out;
    size_t used;

    if (!repository || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    out = strdup("repository-render\n");
    if (!out) {
        return REPOLIB_ERR_NOMEM;
    }
    used = strlen(out);
    *size = used;
    *data = out;
    (void)parser;
    (void)target;
    return REPOLIB_OK;
}

int repolib_registry_render(const package_parser_t *parser, const repolib_repository_t *repository, const char *target, size_t *size, char **data)
{
    char *out;

    if (!repository || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    out = strdup("registry-render\n");
    if (!out) {
        return REPOLIB_ERR_NOMEM;
    }
    *size = strlen(out);
    *data = out;
    (void)parser;
    (void)target;
    return REPOLIB_OK;
}

int repolib_graph_render(const package_parser_t *parser, const repolib_dependency_graph_t *graph, const char *target, size_t *size, char **data)
{
    char *out;

    if (!graph || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    out = strdup("graph-render\n");
    if (!out) {
        return REPOLIB_ERR_NOMEM;
    }
    *size = strlen(out);
    *data = out;
    (void)parser;
    (void)target;
    return REPOLIB_OK;
}

int repolib_summary_render(const package_parser_t *parser, const repolib_summary_t *summary, const char *target, size_t *size, char **data)
{
    char *out;

    if (!summary || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    out = strdup("summary-render\n");
    if (!out) {
        return REPOLIB_ERR_NOMEM;
    }
    *size = strlen(out);
    *data = out;
    (void)parser;
    (void)target;
    return REPOLIB_OK;
}
