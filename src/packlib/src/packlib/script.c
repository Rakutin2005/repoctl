#include "packlib/script.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

typedef struct pk_script_name {
    packlib_script_stage_t stage;
    const char *name;
} pk_script_name_t;

static const pk_script_name_t pk_script_names[] = {
    { PACKLIB_SCRIPT_PRE_INSTALL,  "pre_install" },
    { PACKLIB_SCRIPT_POST_INSTALL, "post_install" },
    { PACKLIB_SCRIPT_PRE_REMOVE,   "pre_remove" },
    { PACKLIB_SCRIPT_POST_REMOVE,  "post_remove" }
};

const char *packlib_script_stage_str(packlib_script_stage_t stage)
{
    size_t i;

    for (i = 0; i < sizeof(pk_script_names) / sizeof(pk_script_names[0]); i++) {
        if (pk_script_names[i].stage == stage) {
            return pk_script_names[i].name;
        }
    }
    return NULL;
}

packlib_script_stage_t packlib_script_stage_parse(const char *text)
{
    size_t i;
    char *copy;
    char *dash;
    packlib_script_stage_t stage = PACKLIB_SCRIPT_PRE_INSTALL;
    int found = 0;

    if (!text) {
        return stage;
    }
    copy = pk_strdup(text);
    if (!copy) {
        return stage;
    }
    for (dash = copy; *dash; dash++) {
        if (*dash == '-') {
            *dash = '_';
        }
    }
    for (i = 0; i < sizeof(pk_script_names) / sizeof(pk_script_names[0]); i++) {
        if (!strcmp(copy, pk_script_names[i].name)) {
            stage = pk_script_names[i].stage;
            found = 1;
            break;
        }
    }
    free(copy);
    (void)found;
    return stage;
}

int packlib_package_script_add(package_t *package,
                               packlib_script_stage_t stage,
                               const char *interpreter,
                               const char *script, size_t size,
                               const char *const *argv, size_t argc,
                               const char *cwd, unsigned flags)
{
    packlib_script_t tmp;
    void *p;
    size_t i;

    if (!package || (size && !script) || (argc && !argv)) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow(package->scripts, &package->cap_scripts,
                package->nscripts + 1, sizeof(*package->scripts));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    package->scripts = (packlib_script_t *)p;

    memset(&tmp, 0, sizeof(tmp));
    tmp.stage = stage;
    tmp.flags = flags;
    tmp.size = size;
    tmp.interpreter = pk_strdup(interpreter ? interpreter : "");
    tmp.cwd = pk_strdup(cwd ? cwd : "");
    if ((interpreter && !tmp.interpreter) || (cwd && !tmp.cwd)) {
        goto fail;
    }
    if (size) {
        tmp.script = (char *)malloc(size);
        if (!tmp.script) {
            goto fail;
        }
        memcpy(tmp.script, script, size);
    }
    if (argc) {
        tmp.argv = (char **)calloc(argc, sizeof(*tmp.argv));
        if (!tmp.argv) {
            goto fail;
        }
        for (i = 0; i < argc; i++) {
            tmp.argv[i] = pk_strdup(argv[i] ? argv[i] : "");
            if (!tmp.argv[i]) {
                goto fail;
            }
            tmp.argc++;
        }
    }

    package->scripts[package->nscripts++] = tmp;
    return PACKLIB_OK;

fail:
    pk_script_free(&tmp);
    return PACKLIB_ERR_NOMEM;
}

int packlib_package_script_count(const package_t *package,
                                 packlib_script_stage_t stage, size_t *count)
{
    size_t i;
    size_t n = 0;

    if (!package || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < package->nscripts; i++) {
        if (package->scripts[i].stage == stage) {
            n++;
        }
    }
    *count = n;
    return PACKLIB_OK;
}

int packlib_package_script_list(const package_t *package,
                                packlib_script_stage_t stage,
                                packlib_script_t **scripts, size_t *count)
{
    packlib_script_t *out;
    size_t i;
    size_t total = 0;
    size_t n = 0;

    if (!package || !scripts || !count) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    (void)packlib_package_script_count(package, stage, &total);
    out = total ? (packlib_script_t *)calloc(total, sizeof(*out)) : NULL;
    if (total && !out) {
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < package->nscripts; i++) {
        if (package->scripts[i].stage != stage) {
            continue;
        }
        if (pk_script_copy(&package->scripts[i], &out[n]) != PACKLIB_OK) {
            packlib_package_script_list_free(out, n);
            return PACKLIB_ERR_NOMEM;
        }
        n++;
    }
    *scripts = out;
    *count = n;
    return PACKLIB_OK;
}

void packlib_script_free(packlib_script_t *script)
{
    pk_script_free(script);
}

void packlib_package_script_list_free(packlib_script_t *scripts, size_t count)
{
    size_t i;

    if (!scripts) {
        return;
    }
    for (i = 0; i < count; i++) {
        pk_script_free(&scripts[i]);
    }
    free(scripts);
}

int packlib_package_script_remove(package_t *package,
                                  packlib_script_stage_t stage, size_t index)
{
    size_t i;
    size_t seen = 0;

    if (!package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    for (i = 0; i < package->nscripts; i++) {
        if (package->scripts[i].stage != stage) {
            continue;
        }
        if (seen == index) {
            pk_script_free(&package->scripts[i]);
            memmove(&package->scripts[i], &package->scripts[i + 1],
                    (package->nscripts - i - 1) * sizeof(*package->scripts));
            package->nscripts--;
            return PACKLIB_OK;
        }
        seen++;
    }
    return PACKLIB_ERR_NOT_FOUND;
}

void packlib_package_script_clear(package_t *package)
{
    size_t i;

    if (!package) {
        return;
    }
    for (i = 0; i < package->nscripts; i++) {
        pk_script_free(&package->scripts[i]);
    }
    free(package->scripts);
    package->scripts = NULL;
    package->nscripts = 0;
    package->cap_scripts = 0;
}
