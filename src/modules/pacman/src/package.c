#define _GNU_SOURCE
#include "pm.h"
#include "pacman.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/module.h"
#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"

#include <stdlib.h>
#include <string.h>

/*
 * Exported package entry points. Internal helpers are static or pm_*;
 * nothing here calls the exported names (they would resolve to the
 * packlib dispatchers).
 */

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    package_t pkg = packlib_package_create(parser);

    if (pm_parse_file(parser, path, &pkg) != PACKLIB_OK) {
        packlib_package_destroy(&pkg);
        pkg = packlib_package_create(parser);
    }
    return pkg;
}

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    package_t pkg = packlib_package_create(parser);
    size_t size = 0;
    const char *payload = pacman_memory_unwrap(data, &size);

    if (!payload || pm_parse_memory(parser, payload, size, &pkg) != PACKLIB_OK) {
        packlib_package_destroy(&pkg);
        pkg = packlib_package_create(parser);
    }
    return pkg;
}

/* Raw package bytes: rebuilt from the model or the original file. */
static int pm_package_bytes(const package_t *pkg, char **data, size_t *size)
{
    const char *src;

    if (mc_pkg_has_content_data(pkg)) {
        return pm_build(pkg, data, size);
    }
    src = packlib_package_attr_get(pkg, "file.source");
    if (src && *src) {
        return mc_read_file(src, data, size);
    }
    return PACKLIB_ERR_UNSUPPORTED;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package,
                           size_t *size, char **data)
{
    char *raw = NULL;
    size_t rawlen = 0;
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
    rc = pm_package_bytes(package, &raw, &rawlen);
    if (rc != PACKLIB_OK) {
        return rc;
    }
    *data = pacman_memory_wrap(raw, rawlen, size);
    free(raw);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

int packlib_package_fflush(const package_parser_t *parser, package_t *package,
                           const char *path)
{
    const char *src;
    char *data = NULL;
    size_t size = 0;
    int rc;

    (void)parser;
    if (!package || !path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (mc_pkg_has_content_data(package)) {
        rc = pm_build(package, &data, &size);
        if (rc == PACKLIB_OK) {
            rc = mc_write_file(path, data, size);
        }
        free(data);
        return rc;
    }
    src = packlib_package_attr_get(package, "file.source");
    if (!src || !*src) {
        return PACKLIB_ERR_UNSUPPORTED;
    }
    {
        char *a = realpath(src, NULL);
        char *b = realpath(path, NULL);
        int same = a && b && !strcmp(a, b);

        free(a);
        free(b);
        if (same) {
            return PACKLIB_OK;
        }
    }
    return mc_copy_file(src, path);
}

const char *packlib_module_name(const package_parser_t *parser)
{
    (void)parser;
    return "pacman";
}
