#ifndef PACKLIB_MODULE_H
#define PACKLIB_MODULE_H

#include "packlib/types.h"

package_parser_t *packlib_module_fload(const char *path);
package_parser_t *packlib_module_probe(const char *path);
const char *packlib_module_name(const package_parser_t *parser);

/*
 * Explicit symbol lookup in the very same dlopen instance that backs parser.
 * No registry, no fallback: the caller asks for a concrete symbol by name.
 * Used by sibling libraries (e.g. repolib) to pull their own entry points
 * from the same format module without a second loader or hidden state.
 */
void *packlib_module_symbol(const package_parser_t *parser, const char *name);

void packlib_module_unload(package_parser_t *parser);

#endif /* PACKLIB_MODULE_H */
