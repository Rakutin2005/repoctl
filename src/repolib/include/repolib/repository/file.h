#ifndef REPOLIB_REPOSITORY_FILE_H
#define REPOLIB_REPOSITORY_FILE_H

#include "repolib/types.h"

/* Dispatched to the same module instance that backs `parser`. */
int repolib_repository_fload(const package_parser_t *parser, const char *path,
                             repolib_repository_t **out);
int repolib_repository_fflush(const package_parser_t *parser,
                              repolib_repository_t *repository,
                              const char *path);

#endif /* REPOLIB_REPOSITORY_FILE_H */
