#ifndef REPOLIB_SEGMENT_H
#define REPOLIB_SEGMENT_H

#include <stddef.h>

#include "repolib/types.h"

/*
 * Segments ("beacons") and the composer.
 *
 * A segment names the bytes one package contributes to one index file
 * (part): offset and length inside the part's decompressed content. Modules
 * report segments from repolib_repository_index() as package attributes
 * "segment" = "<part> <offset> <length>" and reuse them on the next render:
 *
 *     repolib_composer_create(old_part_bytes, old_size, &c);
 *     put(header)
 *     for each package:
 *         if (segment found && repolib_composer_reuse(c, &seg, "<package ", loc) == OK)
 *             continue;                        // copied, nothing re-rendered
 *         put(render_fragment(package));       // new or changed package
 *     put(footer)
 *     repolib_composer_take(c, &data, &size);
 *
 * Everything is explicit: the composer owns only the output it builds and
 * borrows the old content for its lifetime.
 */

typedef struct repolib_segment {
    unsigned long long offset;
    unsigned long long length;
} repolib_segment_t;

/* Package attribute helpers (attr "segment"). */
int repolib_segment_add(package_t *package, const char *part,
                        unsigned long long offset, unsigned long long length);
/* REPOLIB_ERR_NOT_FOUND when the package has no segment for `part`. */
int repolib_segment_get(const package_t *package, const char *part,
                        repolib_segment_t *out);
size_t repolib_segment_clear(package_t *package);
/* Parse "<part> <offset> <length>"; *part is malloc()ed. */
int repolib_segment_parse(const char *value, char **part, repolib_segment_t *out);

typedef struct repolib_composer repolib_composer_t;

/* `old` may be NULL (nothing to reuse). It is borrowed, not copied. */
int repolib_composer_create(const char *old, size_t old_size, repolib_composer_t **out);
void repolib_composer_destroy(repolib_composer_t *composer);

int repolib_composer_put(repolib_composer_t *composer, const void *data, size_t size);
int repolib_composer_puts(repolib_composer_t *composer, const char *text);
/*
 * Copy old[offset, offset+length) to the output. The segment is accepted
 * only when it lies inside the old content, starts with `beacon` (if not
 * NULL) and contains `needle` (if not NULL). REPOLIB_ERR_CONFLICT otherwise;
 * the output is unchanged and the caller renders the fragment instead.
 */
int repolib_composer_reuse(repolib_composer_t *composer, const repolib_segment_t *segment,
                           const char *beacon, const char *needle);
/* Current output length: the offset the next fragment will start at. */
unsigned long long repolib_composer_offset(const repolib_composer_t *composer);
/* Counters for logs/tests: fragments reused and bytes written by put(). */
size_t repolib_composer_reused(const repolib_composer_t *composer);
unsigned long long repolib_composer_fresh_bytes(const repolib_composer_t *composer);
/* Detach the output (NUL-terminated, free with free()); composer is emptied. */
int repolib_composer_take(repolib_composer_t *composer, char **data, size_t *size);

#endif /* REPOLIB_SEGMENT_H */
