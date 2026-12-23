#include "packlib/content/meta.h"

#include "../model.h"

#include <string.h>

const char *packlib_content_name(const package_content_file_t *file)
{
    return file && file->node ? file->node->name : NULL;
}

int packlib_content_stat(const package_content_file_t *file, packlib_stat_t *stat)
{
    if (!file || !file->node || !stat) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(stat, 0, sizeof(*stat));
    stat->type = file->node->type;
    stat->mode = file->node->mode;
    stat->uid = file->node->uid;
    stat->gid = file->node->gid;
    stat->mtime = file->node->mtime;
    stat->symlink_target = file->node->target;
    return PACKLIB_OK;
}

int packlib_content_chmod(package_content_file_t *file, unsigned mode)
{
    if (!file || !file->node) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    file->node->mode = mode;
    return PACKLIB_OK;
}

int packlib_content_set_mtime(package_content_file_t *file, long long mtime)
{
    if (!file || !file->node) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    file->node->mtime = mtime;
    return PACKLIB_OK;
}
