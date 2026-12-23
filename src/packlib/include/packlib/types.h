#ifndef PACKLIB_TYPES_H
#define PACKLIB_TYPES_H

#include <stddef.h>

/*
 * package_parser_t is one explicitly loaded .so instance:
 * _impl points at a private {dlopen handle, vtable} pair.
 * No registry, no global mutable state in the library.
 */

typedef struct package_parser {
    void *_impl;
} package_parser_t;

typedef enum packlib_error {
    PACKLIB_OK = 0,
    PACKLIB_ERR_NOT_IMPLEMENTED = -1,
    PACKLIB_ERR_INVALID_ARG = -2,
    PACKLIB_ERR_NOT_FOUND = -3,
    PACKLIB_ERR_NOMEM = -4,
    PACKLIB_ERR_IO = -5,
    PACKLIB_ERR_PARSE = -6,
    PACKLIB_ERR_UNSUPPORTED = -7
} packlib_error_t;

typedef enum package_architecture {
    PACKAGE_ARCH_UNKNOWN = 0,
    PACKAGE_ARCH_GENERIC,
    PACKAGE_ARCH_X86,
    PACKAGE_ARCH_X86_64,
    PACKAGE_ARCH_ARM,
    PACKAGE_ARCH_ARM64,
    PACKAGE_ARCH_PPC64,
    PACKAGE_ARCH_PPC64LE,
    PACKAGE_ARCH_RISCV64,
    PACKAGE_ARCH_S390X,
    PACKAGE_ARCH_MIPS,
    PACKAGE_ARCH_MIPS64
} package_architecture_t;

typedef enum packlib_content_type {
    PACKLIB_CONTENT_TYPE_UNKNOWN = 0,
    PACKLIB_CONTENT_TYPE_FILE,
    PACKLIB_CONTENT_TYPE_DIR,
    PACKLIB_CONTENT_TYPE_SYMLINK,
    PACKLIB_CONTENT_TYPE_FIFO,
    PACKLIB_CONTENT_TYPE_DEVICE
} packlib_content_type_t;

typedef struct packlib_stat {
    packlib_content_type_t type;
    unsigned mode;
    unsigned long long uid;
    unsigned long long gid;
    long long mtime;
    char *symlink_target;
} packlib_stat_t;

typedef struct pk_node {
    char *name;
    packlib_content_type_t type;
    struct pk_node *parent;
    struct pk_node **children;
    size_t nchildren;
    size_t cap_children;
    unsigned char *data;
    size_t size;
    char *target;
    unsigned mode;
    unsigned long long uid;
    unsigned long long gid;
    long long mtime;
} pk_node_t;

typedef struct package_content_dir {
    pk_node_t *node;
    const package_parser_t *_parser;
} package_content_dir_t;

typedef struct package_content_file {
    pk_node_t *node;
    const package_parser_t *_parser;
} package_content_file_t;

typedef struct package_meta_ver {
    unsigned long long epoch;
    char *version;
    char *release;
} package_meta_ver_t;

typedef struct package_metadata {
    char *name;
    package_meta_ver_t version;
    package_architecture_t arch;
    char *summary;
    char *license;
    char *vendor;
} package_metadata_t;

/*
 * Relation kind of a dependency entry. A package carries every relation
 * (requires, provides, ...) in one list; `kind` tells them apart.
 */
typedef enum packlib_dep_kind {
    PACKLIB_DEP_REQUIRES = 0,
    PACKLIB_DEP_PROVIDES,
    PACKLIB_DEP_CONFLICTS,
    PACKLIB_DEP_OBSOLETES,
    PACKLIB_DEP_RECOMMENDS,
    PACKLIB_DEP_SUGGESTS,
    PACKLIB_DEP_SUPPLEMENTS,
    PACKLIB_DEP_ENHANCES,
    PACKLIB_DEP_REPLACES,
    PACKLIB_DEP_BREAKS,
    PACKLIB_DEP_OPTIONAL,
    PACKLIB_DEP_BUILD_REQUIRES
} packlib_dep_kind_t;

typedef enum packlib_dep_flag {
    PACKLIB_DEP_FLAG_NONE = 0,
    /* Needed before installation scripts run (rpm "pre", deb Pre-Depends). */
    PACKLIB_DEP_FLAG_PRE = 1u << 0,
    /* Member of an alternative group with the previous entry (deb "a | b"). */
    PACKLIB_DEP_FLAG_ALTERNATIVE = 1u << 1
} packlib_dep_flag_t;

/*
 * version_range: "" (any) or "<op> <version>" where op is one of
 * = == >= <= > < >> << (whitespace between op and version is optional).
 */
typedef struct package_dependency {
    char *name;
    char *version_range;
    package_architecture_t arch;
    packlib_dep_kind_t kind;
    unsigned flags;
} package_dependency_t;

/*
 * Free-form textual attribute owned by a package. Keys may repeat; order is
 * preserved. Modules use attributes for format-specific metadata
 * (description, url, checksums, sizes, file location, ...).
 */
typedef struct packlib_attr {
    char *key;
    char *value;
} packlib_attr_t;

typedef enum packlib_script_stage {
    PACKLIB_SCRIPT_PRE_INSTALL = 0,
    PACKLIB_SCRIPT_POST_INSTALL,
    PACKLIB_SCRIPT_PRE_REMOVE,
    PACKLIB_SCRIPT_POST_REMOVE
} packlib_script_stage_t;

typedef enum packlib_script_flag {
    PACKLIB_SCRIPT_FLAG_NONE = 0,
    PACKLIB_SCRIPT_FLAG_PRIVILEGED = 1u << 0,
    PACKLIB_SCRIPT_FLAG_ABORT_ON_ERROR = 1u << 1
} packlib_script_flag_t;

typedef struct packlib_script {
    packlib_script_stage_t stage;
    char *interpreter;
    char *script;
    size_t size;
    char **argv;
    size_t argc;
    char *cwd;
    unsigned flags;
} packlib_script_t;

typedef enum packlib_diff_format {
    PACKLIB_DIFF_UNIFIED = 0,
    PACKLIB_DIFF_BINARY,
    PACKLIB_DIFF_OPAQUE
} packlib_diff_format_t;

typedef struct packlib_diff {
    char *from;
    char *to;
    char *target;
    packlib_diff_format_t format;
    unsigned char *data;
    size_t size;
    char *checksum;
} packlib_diff_t;

typedef struct package {
    char *name;
    package_meta_ver_t version;
    package_architecture_t arch;
    char *summary;
    char *license;
    char *vendor;
    package_dependency_t *deps;
    size_t ndeps;
    size_t cap_deps;
    packlib_script_t *scripts;
    size_t nscripts;
    size_t cap_scripts;
    packlib_diff_t *diffs;
    size_t ndiffs;
    size_t cap_diffs;
    pk_node_t *root;
    packlib_attr_t *attrs;
    size_t nattrs;
    size_t cap_attrs;
    const package_parser_t *_parser;
} package_t;

typedef enum packlib_install_flag {
    PACKLIB_INSTALL_FLAG_NONE = 0,
    PACKLIB_INSTALL_FLAG_DRY_RUN = 1u << 0,
    PACKLIB_INSTALL_FLAG_OVERWRITE = 1u << 1
} packlib_install_flag_t;

typedef struct package_install_dst {
    char *root;
    unsigned flags;
    const package_parser_t *_parser;
} package_install_dst_t;

typedef struct packlib_transaction {
    const package_t **pkgs;
    size_t n;
    size_t cap;
    const package_parser_t *_parser;
} packlib_transaction_t;

#endif /* PACKLIB_TYPES_H */
