#ifndef PACKLIB_PACKAGE_REWRITE_H
#define PACKLIB_PACKAGE_REWRITE_H

#include "packlib/types.h"

/*
 * Optional module symbol: metadata editing of a stored package file.
 *
 *   packlib_package_rewrite(parser, edited, src, dst)
 *
 * Writes `dst`: the package file `src` with its metadata replaced by the
 * metadata of `edited` (normally packlib_package_fload(src) + changes):
 *
 *   package fields   name, version (epoch/version/release), arch, summary,
 *                    license, vendor
 *   attributes       description, url, packager / maintainer,
 *                    group / section
 *   relations        every kind (requires, provides, conflicts, obsoletes,
 *                    recommends, suggests, supplements, enhances, replaces,
 *                    breaks, optional) -- the edited list replaces the old one
 *
 * Everything else (payload, file list, scripts, other native fields) is kept
 * from `src`; the payload is preserved byte for byte where the format allows
 * it (deb: data.tar member, rpm: compressed payload). Checksums/digests that
 * cover the rewritten parts are recomputed; signatures are dropped.
 *
 * The module looks the symbol up through packlib_module_symbol(); a missing
 * symbol means the format does not support editing (e.g. docker).
 * `dst` is written atomically (temp file + rename) and must differ from `src`.
 */
typedef int (*packlib_package_rewrite_fn)(const package_parser_t *parser,
                                          const package_t *edited, const char *src,
                                          const char *dst);

int packlib_package_rewrite(const package_parser_t *parser, const package_t *edited,
                            const char *src, const char *dst);

#endif /* PACKLIB_PACKAGE_REWRITE_H */
