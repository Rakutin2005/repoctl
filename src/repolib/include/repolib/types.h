#ifndef REPOLIB_TYPES_H
#define REPOLIB_TYPES_H

#include <stddef.h>

#include "packlib/types.h"

/*
 * repolib state lives only in objects created explicitly by the caller.
 * There is no registry of repositories, no cache and no static storage.
 */

typedef enum repolib_error {
    REPOLIB_OK = 0,
    REPOLIB_ERR_NOT_IMPLEMENTED = -1,
    REPOLIB_ERR_INVALID_ARG = -2,
    REPOLIB_ERR_NOT_FOUND = -3,
    REPOLIB_ERR_NOMEM = -4,
    REPOLIB_ERR_IO = -5,
    REPOLIB_ERR_PARSE = -6,
    REPOLIB_ERR_UNSUPPORTED = -7,
    REPOLIB_ERR_CONFLICT = -8,
    REPOLIB_ERR_CYCLE = -9
} repolib_error_t;

typedef enum repolib_entry_flag {
    REPOLIB_ENTRY_NONE = 0,
    /* The node keeps the given package_t pointer; caller owns its lifetime. */
    REPOLIB_ENTRY_BORROW_PACKAGE = 1u << 0,
    /* The node clones package_t through packlib and owns the clone. */
    REPOLIB_ENTRY_CLONE_PACKAGE = 1u << 1
} repolib_entry_flag_t;

/* One version in a record's singly linked version line. */
typedef struct repolib_version_node {
    char *key;                         /* owned formatted version */
    package_meta_ver_t version;        /* owned copy */
    package_architecture_t arch;
    const package_t *package;          /* borrowed or cloned per flags */
    unsigned flags;
    struct repolib_version_node *next; /* next older version */
} repolib_version_node_t;

/* One package name in the repository register. */
typedef struct repolib_package_record {
    char *name;                        /* owned */
    repolib_version_node_t *head;      /* singly linked version line */
    struct repolib_package_record *next; /* next record in the register */
} repolib_package_record_t;

/* Opaque owners; their internals are allocated/freed only by explicit calls. */
typedef struct repolib_repository repolib_repository_t;
typedef struct repolib_dependency_graph repolib_dependency_graph_t;
typedef struct repolib_summary repolib_summary_t;

#endif /* REPOLIB_TYPES_H */
