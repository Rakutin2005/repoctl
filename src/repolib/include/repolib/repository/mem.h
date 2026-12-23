#ifndef REPOLIB_REPOSITORY_MEM_H
#define REPOLIB_REPOSITORY_MEM_H

#include "repolib/types.h"

/* Dispatched to the same module instance that backs `parser`. */
int repolib_repository_mload(const package_parser_t *parser,
                             const char *data, size_t size,
                             repolib_repository_t **out);
int repolib_repository_mflush(const package_parser_t *parser,
                              repolib_repository_t *repository,
                              size_t *size, char **data);
void repolib_repository_mflush_free(char *data);

#endif /* REPOLIB_REPOSITORY_MEM_H */
