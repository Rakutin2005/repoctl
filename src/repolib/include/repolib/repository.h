#ifndef REPOLIB_REPOSITORY_H
#define REPOLIB_REPOSITORY_H

#include "repolib/types.h"

int repolib_repository_create(const char *name, repolib_repository_t **out);
void repolib_repository_destroy(repolib_repository_t *repository);
int repolib_repository_clone(const repolib_repository_t *source,
                             repolib_repository_t **out);

int repolib_repository_set_name(repolib_repository_t *repository, const char *name);
int repolib_repository_name(const repolib_repository_t *repository, char **out);

int repolib_repository_set_parser(repolib_repository_t *repository,
                                  const package_parser_t *parser);
const package_parser_t *repolib_repository_parser(const repolib_repository_t *repository);

int repolib_repository_stats(const repolib_repository_t *repository,
                             size_t *records, size_t *versions, size_t *dependencies);

/* Register: records are singly linked; returned pointers are borrowed. */
int repolib_repository_record_add(repolib_repository_t *repository,
                                  const char *name,
                                  repolib_package_record_t **out);
int repolib_repository_record_find(const repolib_repository_t *repository,
                                   const char *name,
                                   repolib_package_record_t **out);
int repolib_repository_record_remove(repolib_repository_t *repository,
                                     const char *name,
                                     repolib_package_record_t **out);
int repolib_repository_records(const repolib_repository_t *repository,
                               repolib_package_record_t ***out, size_t *count);
void repolib_repository_records_free(repolib_package_record_t **records);
void repolib_package_record_free(repolib_package_record_t *record);

void repolib_string_free(char *text);

/*
 * Repository attributes: ordered, repeatable key/value text pairs. Callers
 * (e.g. repoctld) pass configuration to the rendering module through them:
 * distribution, component, origin, label, base url, ...
 * Returned pointers are borrowed from the repository object.
 */
int repolib_repository_attr_set(repolib_repository_t *repository, const char *key,
                                const char *value);
int repolib_repository_attr_add(repolib_repository_t *repository, const char *key,
                                const char *value);
const char *repolib_repository_attr_get(const repolib_repository_t *repository,
                                        const char *key);
const char *repolib_repository_attr_nth(const repolib_repository_t *repository,
                                        const char *key, size_t n);
size_t repolib_repository_attr_total(const repolib_repository_t *repository);
int repolib_repository_attr_at(const repolib_repository_t *repository, size_t index,
                               const char **key, const char **value);

#endif /* REPOLIB_REPOSITORY_H */
