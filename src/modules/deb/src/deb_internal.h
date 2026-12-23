#ifndef DEB_INTERNAL_H
#define DEB_INTERNAL_H

#include "packlib/types.h"
#include "repolib/types.h"
#include "repolib/bundle.h"

#include <stddef.h>

/* Module-internal API: never exported from libdeb.so. */
#pragma GCC visibility push(hidden)

/* One RFC 822 field of a control paragraph. Values keep continuation lines. */
typedef struct deb_field {
    char *name;
    char *value;
} deb_field_t;

typedef struct deb_paragraph {
    deb_field_t *fields;
    size_t count;
    size_t cap;
} deb_paragraph_t;

/*
 * Parse one paragraph starting at *text (blank lines before it are skipped).
 * On return *text points after the paragraph. Returns 1 if a paragraph was
 * parsed, 0 at end of input, <0 on error.
 */
int deb_paragraph_parse(const char **text, const char *end, deb_paragraph_t *out);
void deb_paragraph_free(deb_paragraph_t *p);
const char *deb_paragraph_get(const deb_paragraph_t *p, const char *name);

/* Fill package metadata/relations/attributes from a control paragraph. */
int deb_package_from_control(package_t *pkg, const deb_paragraph_t *p,
                             const char *raw, size_t rawlen);

/* Debian architecture name for a package (attr deb.arch or mapped). */
const char *deb_arch_name(const package_t *pkg);

/* Generate a control paragraph text from the package model. */
char *deb_control_generate(const package_t *pkg);

/* Parse .deb bytes: from fd (whole file) or memory. */
int deb_parse_fd(const package_parser_t *parser, int fd, package_t *pkg);
int deb_parse_memory(const package_parser_t *parser, const unsigned char *data,
                     size_t size, package_t *pkg);
int deb_parse_file(const package_parser_t *parser, const char *path, package_t *out);

/* Build a .deb from a package with content data. */
int deb_build(const package_t *pkg, char **data, size_t *size);

int deb_render_bundle(const package_parser_t *parser,
                      const repolib_repository_t *repository,
                      repolib_bundle_t *bundle);

#pragma GCC visibility pop

#endif /* DEB_INTERNAL_H */
