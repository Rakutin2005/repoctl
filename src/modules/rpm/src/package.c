#define _GNU_SOURCE
#include "rpm_int.h"
#include "rpm.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/error.h"
#include "packlib/module.h"
#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"

#include <stdlib.h>
#include <string.h>

package_t packlib_package_fload(const package_parser_t *parser, const char *path)
{
    package_t pkg = packlib_package_create(parser);

    if (!path || rpm_parse_file(parser, path, &pkg) != PACKLIB_OK) {
        packlib_package_destroy(&pkg);
        pkg = packlib_package_create(parser);
    }
    return pkg;
}

static int rpm_set_mem_attrs(package_t *pkg, const char *data, size_t size)
{
    mc_buf_t b;
    char *num;
    char *sha;
    int rc;

    sha = mc_digest_hex("sha256", data, size);
    mc_buf_init(&b);
    mc_buf_printf(&b, "%zu", size);
    num = mc_buf_take(&b, NULL);
    if (!sha || !num) {
        free(sha);
        free(num);
        return PACKLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_set(pkg, "file.size", num);
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(pkg, "file.sha256", sha);
    }
    if (rc == PACKLIB_OK) {
        const char *canon = packlib_package_attr_get(pkg, "canonical.filename");
        rc = packlib_package_attr_set(pkg, "file.name", canon ? canon : "");
    }
    free(sha);
    free(num);
    return rc;
}

package_t packlib_package_mload(const package_parser_t *parser, const char *data)
{
    package_t pkg = packlib_package_create(parser);
    const char *payload;
    size_t size = 0;
    rpm_layout_t layout;
    int rc;

    payload = rpm_memory_unwrap(data, &size);
    if (!payload) {
        return pkg;
    }
    rc = rpm_layout_parse((const unsigned char *)payload, size, &layout);
    if (rc == PACKLIB_OK) {
        rc = rpm_fill_package(&layout, &pkg);
    }
    if (rc == PACKLIB_OK) {
        rc = rpm_set_mem_attrs(&pkg, payload, size);
    }
    if (rc != PACKLIB_OK) {
        packlib_package_destroy(&pkg);
        pkg = packlib_package_create(parser);
    }
    return pkg;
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
        return rpm_write_package(package, path);
    }
    source = packlib_package_attr_get(package, "file.source");
    if (source && *source) {
        if (!strcmp(source, path)) {
            return PACKLIB_OK;
        }
        return mc_copy_file(source, path);
    }
    return PACKLIB_ERR_UNSUPPORTED;
}

int packlib_package_mflush(const package_parser_t *parser, package_t *package,
                           size_t *size, char **data)
{
    char *raw = NULL;
    size_t len = 0;
    const char *source;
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
    source = packlib_package_attr_get(package, "file.source");
    if (mc_pkg_has_content_data(package)) {
        rc = rpm_build_package(package, &raw, &len);
    } else if (source && *source) {
        rc = mc_read_file(source, &raw, &len);
    } else {
        rc = PACKLIB_ERR_UNSUPPORTED;
    }
    if (rc != PACKLIB_OK) {
        return rc;
    }
    *data = rpm_memory_wrap(raw, len, size);
    free(raw);
    return *data ? PACKLIB_OK : PACKLIB_ERR_NOMEM;
}

const char *packlib_module_name(const package_parser_t *parser)
{
    (void)parser;
    return "rpm";
}
