#include "packlib/metadata.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

int packlib_package_meta_get(const package_t *package, package_metadata_t *meta)
{
    if (!package || !meta) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(meta, 0, sizeof(*meta));
    meta->name = pk_strdup(package->name ? package->name : "");
    meta->arch = package->arch;
    meta->summary = pk_strdup(package->summary ? package->summary : "");
    meta->license = pk_strdup(package->license ? package->license : "");
    meta->vendor = pk_strdup(package->vendor ? package->vendor : "");
    if (pk_ver_copy(&package->version, &meta->version) != PACKLIB_OK ||
        !meta->name || !meta->summary || !meta->license || !meta->vendor) {
        packlib_metadata_free(meta);
        return PACKLIB_ERR_NOMEM;
    }
    return PACKLIB_OK;
}

int packlib_package_meta_set(package_t *package, const package_metadata_t *meta)
{
    package_meta_ver_t version = {0};
    char *name;
    char *summary;
    char *license;
    char *vendor;

    if (!package || !meta) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    name = pk_strdup(meta->name ? meta->name : "");
    summary = pk_strdup(meta->summary ? meta->summary : "");
    license = pk_strdup(meta->license ? meta->license : "");
    vendor = pk_strdup(meta->vendor ? meta->vendor : "");
    if (pk_ver_copy(&meta->version, &version) != PACKLIB_OK ||
        !name || !summary || !license || !vendor) {
        free(name);
        free(summary);
        free(license);
        free(vendor);
        pk_ver_free(&version);
        return PACKLIB_ERR_NOMEM;
    }
    free(package->name);
    free(package->summary);
    free(package->license);
    free(package->vendor);
    pk_ver_free(&package->version);
    package->name = name;
    package->summary = summary;
    package->license = license;
    package->vendor = vendor;
    package->version = version;
    package->arch = meta->arch;
    return PACKLIB_OK;
}

void packlib_metadata_free(package_metadata_t *meta)
{
    if (!meta) {
        return;
    }
    free(meta->name);
    pk_ver_free(&meta->version);
    free(meta->summary);
    free(meta->license);
    free(meta->vendor);
    memset(meta, 0, sizeof(*meta));
}

const char *packlib_package_name(const package_t *package)
{
    return package ? package->name : NULL;
}

int packlib_package_version(const package_t *package, package_meta_ver_t *version)
{
    if (!package || !version) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    return pk_ver_copy(&package->version, version);
}

package_architecture_t packlib_package_arch(const package_t *package)
{
    return package ? package->arch : PACKAGE_ARCH_UNKNOWN;
}
