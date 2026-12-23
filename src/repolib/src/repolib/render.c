#include "repolib/render.h"

#include "internal.h"

#include <stdlib.h>

int repolib_repository_render(const package_parser_t *parser,
                              const repolib_repository_t *repository,
                              const char *target, size_t *size, char **data)
{
    repolib_render_repository_fn render = NULL;

    if (!repository || !parser || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_repository_render"),
                   &render, sizeof(render));
    if (!render) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return render(parser, repository, target, size, data);
}

int repolib_registry_render(const package_parser_t *parser,
                              const repolib_repository_t *repository,
                            const char *target, size_t *size, char **data)
{
    repolib_render_registry_fn render = NULL;

    if (!repository || !parser || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_registry_render"),
                   &render, sizeof(render));
    if (!render) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return render(parser, repository, target, size, data);
}

int repolib_graph_render(const package_parser_t *parser,
                              const repolib_dependency_graph_t *graph,
                         const char *target, size_t *size, char **data)
{
    repolib_render_graph_fn render = NULL;

    if (!graph || !parser || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_graph_render"),
                   &render, sizeof(render));
    if (!render) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return render(parser, graph, target, size, data);
}

int repolib_summary_render(const package_parser_t *parser,
                              const repolib_summary_t *summary,
                           const char *target, size_t *size, char **data)
{
    repolib_render_summary_fn render = NULL;

    if (!summary || !parser || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    rp_bind_symbol(rp_module_symbol(parser, "repolib_summary_render"),
                   &render, sizeof(render));
    if (!render) {
        return REPOLIB_ERR_NOT_IMPLEMENTED;
    }
    return render(parser, summary, target, size, data);
}

void repolib_render_free(char *data)
{
    free(data);
}
