#define _GNU_SOURCE
#include "docker.h"
#include "docker_int.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/metadata.h"
#include "packlib/module.h"
#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"
#include "repolib/render.h"
#include "repolib/repository.h"
#include "repolib/repository/file.h"
#include "repolib/repository/mem.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* packages                                                            */
/* ------------------------------------------------------------------ */

static package_t dk_load_path(const package_parser_t *parser, const char *path)
{
    package_t pkg = packlib_package_create(parser);

    if (dk_parse_file(parser, path, &pkg) != PACKLIB_OK) {
        packlib_package_destroy(&pkg);
        pkg = packlib_package_create(parser);
    }
    return pkg;
}

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    return dk_load_path(parser, path);
}

int packlib_package_fflush(const package_parser_t *parser, package_t *package,
                           const char *path)
{
    const char *source;

    (void)parser;
    if (!package || !path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (mc_pkg_has_content_data(package)) {
        return dk_build_image(package, path);
    }
    if (packlib_package_attr_get(package, "docker.storage")) {
        /* stored as layers: write a loadable archive from the blob store */
        return dk_export_stored(package, path);
    }
    source = packlib_package_attr_get(package, "file.source");
    if (source && *source) {
        return mc_copy_file(source, path);
    }
    return PACKLIB_ERR_UNSUPPORTED;
}

/* The parser needs random access (member offsets): spill to a temp file. */
static char *dk_spill(const char *data, size_t size)
{
    const char *dir = getenv("TMPDIR");
    char *tmpl = NULL;
    int fd;
    size_t done = 0;

    if (asprintf(&tmpl, "%s/repoctl-docker-XXXXXX", dir && *dir ? dir : "/tmp") < 0) {
        return NULL;
    }
    fd = mkstemp(tmpl);
    if (fd < 0) {
        free(tmpl);
        return NULL;
    }
    while (done < size) {
        ssize_t n = write(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            close(fd);
            unlink(tmpl);
            free(tmpl);
            return NULL;
        }
        done += (size_t)n;
    }
    close(fd);
    return tmpl;
}

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    size_t size = 0;
    const char *payload = mc_memory_unwrap(data, &size);
    char *tmp;
    package_t pkg;

    if (!payload) {
        return packlib_package_create(parser);
    }
    tmp = dk_spill(payload, size);
    if (!tmp) {
        return packlib_package_create(parser);
    }
    pkg = dk_load_path(parser, tmp);
    unlink(tmp);
    free(tmp);
    /* the temporary file is gone: keep checksums, drop the path references */
    packlib_package_attr_remove(&pkg, "file.source");
    packlib_package_attr_remove(&pkg, "file.name");
    return pkg;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package,
                           size_t *size, char **data)
{
    const char *source;
    char *raw = NULL;
    size_t len = 0;
    int rc;

    (void)parser;
    if (!size || !data) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    *size = 0;
    *data = NULL;
    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (mc_pkg_has_content_data(package) || packlib_package_attr_get(package, "docker.storage")) {
        char *tmp = dk_spill("", 0);
        if (!tmp) {
            return PACKLIB_ERR_IO;
        }
        rc = mc_pkg_has_content_data(package) ? dk_build_image(package, tmp)
                                               : dk_export_stored(package, tmp);
        if (rc == PACKLIB_OK) {
            rc = mc_read_file(tmp, &raw, &len);
        }
        unlink(tmp);
        free(tmp);
    } else {
        source = packlib_package_attr_get(package, "file.source");
        rc = source && *source ? mc_read_file(source, &raw, &len) : PACKLIB_ERR_UNSUPPORTED;
    }
    if (rc != PACKLIB_OK) {
        return rc;
    }
    *data = mc_memory_wrap(raw, len, size);
    free(raw);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

const char *packlib_module_name(const package_parser_t *parser)
{
    (void)parser;
    return "docker";
}

/* ------------------------------------------------------------------ */
/* repositories                                                        */
/* ------------------------------------------------------------------ */

int repolib_repository_fload(const package_parser_t *parser, const char *path,
                             repolib_repository_t **out)
{
    return mc_repo_load_dir(parser, path, dk_parse_file, out);
}

int repolib_repository_fflush(const package_parser_t *parser,
                              repolib_repository_t *repository, const char *path)
{
    return mc_repo_fflush(parser, repository, path, dk_render_bundle);
}

static int dk_index_add(const package_parser_t *parser, repolib_repository_t *repo,
                        const char *name, const char *tag)
{
    package_t pkg = packlib_package_create(parser);
    package_metadata_t meta;
    int rc;

    memset(&meta, 0, sizeof(meta));
    meta.name = (char *)name;
    meta.version.version = (char *)tag;
    meta.version.release = (char *)"";
    meta.summary = (char *)"";
    meta.license = (char *)"";
    meta.vendor = (char *)"";
    rc = packlib_package_meta_set(&pkg, &meta);
    if (rc == PACKLIB_OK) {
        rc = mc_repo_add_package(repo, &pkg);
    }
    packlib_package_destroy(&pkg);
    return rc;
}

/*
 * Index formats accepted:
 *   v2/_catalog              {"repositories":["a","b"]}  -> names, empty tag
 *   v2/<name>/tags/list      {"name":"a","tags":["1","2"]} -> name:tag
 */
int repolib_repository_mload(const package_parser_t *parser, const char *data, size_t size,
                             repolib_repository_t **out)
{
    dk_json_t *doc = NULL;
    const dk_json_t *list;
    repolib_repository_t *repo = NULL;
    size_t i;
    int rc;

    if (!data || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (dk_json_parse(data, size, &doc) || doc->type != DK_JOBJ) {
        dk_json_free(doc);
        return REPOLIB_ERR_PARSE;
    }
    rc = repolib_repository_create("docker", &repo);
    if (rc != REPOLIB_OK) {
        dk_json_free(doc);
        return rc;
    }
    repolib_repository_set_parser(repo, parser);
    if ((list = dk_json_get(doc, "repositories")) != NULL && list->type == DK_JARR) {
        for (i = 0; rc == REPOLIB_OK && i < list->count; i++) {
            if (list->items[i]->type == DK_JSTR) {
                rc = dk_index_add(parser, repo, list->items[i]->text, "");
            }
        }
    } else if (dk_json_str(doc, "name") &&
               (list = dk_json_get(doc, "tags")) != NULL && list->type == DK_JARR) {
        for (i = 0; rc == REPOLIB_OK && i < list->count; i++) {
            if (list->items[i]->type == DK_JSTR) {
                rc = dk_index_add(parser, repo, dk_json_str(doc, "name"),
                                  list->items[i]->text);
            }
        }
    } else {
        rc = REPOLIB_ERR_PARSE;
    }
    dk_json_free(doc);
    if (rc != REPOLIB_OK) {
        repolib_repository_destroy(repo);
        return rc;
    }
    *out = repo;
    return REPOLIB_OK;
}

int repolib_repository_mflush(const package_parser_t *parser,
                              repolib_repository_t *repository, size_t *size, char **data)
{
    return mc_repo_render(parser, repository, NULL, dk_render_bundle, size, data);
}

int repolib_repository_render(const package_parser_t *parser,
                              const repolib_repository_t *repository, const char *target,
                              size_t *size, char **data)
{
    return mc_repo_render(parser, repository, target, dk_render_bundle, size, data);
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
