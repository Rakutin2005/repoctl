#ifndef PACKLIB_MODEL_H
#define PACKLIB_MODEL_H

#include "packlib/types.h"

/* In-memory model helpers. No parsing, no registry, no global state. */

char *pk_strdup(const char *s);
void *pk_grow(void *arr, size_t *cap, size_t need, size_t elem);

package_t *pk_pkg_new(void);
void pk_pkg_clear(package_t *pkg);
void pk_pkg_free(package_t *pkg);
package_t pk_pkg_clone(const package_t *src);
void pk_pkg_stamp(package_t *pkg, const package_parser_t *parser);

void pk_ver_free(package_meta_ver_t *v);
int pk_ver_copy(const package_meta_ver_t *src, package_meta_ver_t *dst);
int pk_ver_parse(const char *text, package_meta_ver_t *v);
int pk_ver_cmp(const package_meta_ver_t *a, const package_meta_ver_t *b);
char *pk_ver_format(const package_meta_ver_t *v);

const char *pk_arch_name(package_architecture_t a);
package_architecture_t pk_arch_value(const char *s);

pk_node_t *pk_node_new(packlib_content_type_t type, const char *name);
void pk_node_free(pk_node_t *n);
int pk_node_add(pk_node_t *dir, pk_node_t *child);
pk_node_t *pk_node_find(const pk_node_t *dir, const char *name);
int pk_node_remove(pk_node_t *dir, const char *name, pk_node_t **out);
pk_node_t *pk_node_clone(const pk_node_t *src);
pk_node_t *pk_node_mkdirs(pk_node_t *root, const char *path);
char *pk_node_path(const pk_node_t *n);
int pk_node_import(pk_node_t *root, packlib_content_type_t type, const char *path,
                   unsigned mode, unsigned long long uid, unsigned long long gid,
                   long long mtime, const unsigned char *data, size_t size,
                   const char *target);

package_content_dir_t *pk_dir_handle(package_t *pkg, pk_node_t *node);
package_content_file_t *pk_file_handle(package_t *pkg, pk_node_t *node);

int pk_dep_add(package_t *pkg, const char *name, const char *range,
               package_architecture_t arch);
int pk_dep_add_ex(package_t *pkg, packlib_dep_kind_t kind, const char *name,
                  const char *range, package_architecture_t arch, unsigned flags);
void pk_dep_clear(package_t *pkg);
int pk_range_split(const char *range, int *op, const char **version);

int pk_attr_add(package_t *pkg, const char *key, const char *value);
size_t pk_attr_remove(package_t *pkg, const char *key);
void pk_attr_clear(package_t *pkg);
int pk_dep_satisfied(const package_t *pkg, const package_dependency_t *dep);

void pk_script_free(packlib_script_t *script);
int pk_script_copy(const packlib_script_t *src, packlib_script_t *dst);
void pk_diff_free(packlib_diff_t *diff);
int pk_diff_copy(const packlib_diff_t *src, packlib_diff_t *dst);

int pk_path_join(const char *root, const char *rel, char **out);
int pk_install_files(const package_t *pkg, const package_install_dst_t *dst, int check_only);
int pk_remove_files(const package_t *pkg, const package_install_dst_t *dst);
int pk_verify_files(const package_t *pkg, const package_install_dst_t *dst);

#endif /* PACKLIB_MODEL_H */
