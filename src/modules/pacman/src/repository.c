#include "pm.h"

#include "repoctl_mc.h"

#include "repolib/index.h"
#include "repolib/render.h"
#include "repolib/repository.h"
#include "repolib/repository/file.h"
#include "repolib/repository/mem.h"

int repolib_repository_fload(const package_parser_t *parser, const char *path,
                             repolib_repository_t **out)
{
    return mc_repo_load_dir(parser, path, pm_parse_file, out);
}

int repolib_repository_index(const package_parser_t *parser, const char *dir,
                             repolib_repository_t **out)
{
    return pm_index(parser, dir, out);
}

int repolib_repository_fflush(const package_parser_t *parser,
                              repolib_repository_t *repository, const char *path)
{
    return mc_repo_fflush(parser, repository, path, pm_fill_bundle);
}

int repolib_repository_mload(const package_parser_t *parser, const char *data, size_t size,
                             repolib_repository_t **out)
{
    return pm_db_load(parser, data, size, out);
}

int repolib_repository_mflush(const package_parser_t *parser,
                              repolib_repository_t *repository, size_t *size, char **data)
{
    return mc_repo_render(parser, repository, NULL, pm_fill_bundle, size, data);
}

int repolib_repository_render(const package_parser_t *parser,
                              const repolib_repository_t *repository, const char *target,
                              size_t *size, char **data)
{
    return mc_repo_render(parser, repository, target, pm_fill_bundle, size, data);
}

int repolib_registry_render(const package_parser_t *parser,
                            const repolib_repository_t *repository, const char *target,
                            size_t *size, char **data)
{
    (void)parser;
    return mc_render_registry(repository, target, size, data);
}

int repolib_graph_render(const package_parser_t *parser,
                         const repolib_dependency_graph_t *graph, const char *target,
                         size_t *size, char **data)
{
    (void)parser;
    return mc_render_graph(graph, target, size, data);
}

int repolib_summary_render(const package_parser_t *parser, const repolib_summary_t *summary,
                           const char *target, size_t *size, char **data)
{
    (void)parser;
    return mc_render_summary(summary, target, size, data);
}
