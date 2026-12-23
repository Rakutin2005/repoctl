#ifndef PACKLIB_SCRIPT_H
#define PACKLIB_SCRIPT_H

#include "packlib/types.h"

/* Scripts are data attached to a package. The library never executes them. */

int packlib_package_script_add(package_t *package,
                               packlib_script_stage_t stage,
                               const char *interpreter,
                               const char *script, size_t size,
                               const char *const *argv, size_t argc,
                               const char *cwd, unsigned flags);

int packlib_package_script_count(const package_t *package,
                                 packlib_script_stage_t stage, size_t *count);

int packlib_package_script_list(const package_t *package,
                                packlib_script_stage_t stage,
                                packlib_script_t **scripts, size_t *count);

void packlib_script_free(packlib_script_t *script);
void packlib_package_script_list_free(packlib_script_t *scripts, size_t count);

int packlib_package_script_remove(package_t *package,
                                  packlib_script_stage_t stage, size_t index);

void packlib_package_script_clear(package_t *package);

const char *packlib_script_stage_str(packlib_script_stage_t stage);
packlib_script_stage_t packlib_script_stage_parse(const char *text);

#endif /* PACKLIB_SCRIPT_H */
