#define _GNU_SOURCE
#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/dependency.h"
#include "packlib/content/tree.h"
#include "packlib/metadata/version.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

char *mc_evr(const package_meta_ver_t *v)
{
    mc_buf_t b;

    if (!v) {
        return NULL;
    }
    mc_buf_init(&b);
    if (v->epoch) {
        mc_buf_printf(&b, "%llu:", v->epoch);
    }
    mc_buf_puts(&b, v->version ? v->version : "");
    if (v->release && *v->release) {
        mc_buf_printf(&b, "-%s", v->release);
    }
    return mc_buf_take(&b, NULL);
}

int mc_ver_parse(const char *text, package_meta_ver_t *version)
{
    return packlib_meta_ver_parse(text, version);
}

static int mc_attr_num(package_t *package, const char *key, long long value)
{
    mc_buf_t b;
    char *text;
    int rc;

    mc_buf_init(&b);
    mc_buf_printf(&b, "%lld", value);
    text = mc_buf_take(&b, NULL);
    if (!text) {
        return PACKLIB_ERR_NOMEM;
    }
    rc = packlib_package_attr_set(package, key, text);
    free(text);
    return rc;
}

int mc_pkg_set_file_attrs(package_t *package, const char *path)
{
    struct stat st;
    char *abs;
    char *sha;
    unsigned long long size = 0;
    int rc;

    if (!package || !path) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (stat(path, &st) != 0) {
        return PACKLIB_ERR_NOT_FOUND;
    }
    sha = mc_file_digest_hex("sha256", path, &size);
    if (!sha) {
        return PACKLIB_ERR_IO;
    }
    abs = realpath(path, NULL);
    rc = packlib_package_attr_set(package, "file.name", mc_basename(path));
    if (rc == PACKLIB_OK) {
        rc = mc_attr_num(package, "file.size", (long long)size);
    }
    if (rc == PACKLIB_OK) {
        rc = mc_attr_num(package, "file.mtime", (long long)st.st_mtime);
    }
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(package, "file.sha256", sha);
    }
    if (rc == PACKLIB_OK) {
        rc = packlib_package_attr_set(package, "file.source", abs ? abs : path);
    }
    free(abs);
    free(sha);
    return rc;
}

typedef struct mc_data_check {
    int files;
    int with_data;
} mc_data_check_t;

static int mc_data_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    mc_data_check_t *c = (mc_data_check_t *)ctx;

    (void)path;
    if (st->type == PACKLIB_CONTENT_TYPE_FILE) {
        c->files++;
        if (size) {
            c->with_data++;
        }
    }
    return 0;
}

int mc_pkg_has_content_data(const package_t *package)
{
    mc_data_check_t c;

    memset(&c, 0, sizeof(c));
    packlib_package_content_walk(package, mc_data_visit, &c);
    /* Empty files legitimately have size 0; require at least one payload. */
    return c.files > 0 && c.with_data > 0;
}

char *mc_dep_format(const package_dependency_t *d)
{
    mc_buf_t b;
    int op;
    const char *ver;

    if (!d) {
        return NULL;
    }
    mc_buf_init(&b);
    mc_buf_puts(&b, d->name ? d->name : "");
    packlib_dependency_range_split(d->version_range, &op, &ver);
    if (op && ver && *ver) {
        const char *ops[] = { "", "=", ">=", "<=", ">", "<" };
        mc_buf_printf(&b, " %s %s", ops[op], ver);
    }
    return mc_buf_take(&b, NULL);
}
