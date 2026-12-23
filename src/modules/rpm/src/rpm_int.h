#ifndef RPM_INT_H
#define RPM_INT_H

/* Internal interfaces of the rpm module. Nothing here is exported. */

#include <stddef.h>
#include <stdint.h>

#include "packlib/types.h"
#include "repolib/types.h"
#include "repolib/bundle.h"

/* ------------------------------------------------------------------ */
/* on-disk constants                                                   */
/* ------------------------------------------------------------------ */

#define RPM_LEAD_SIZE 96
#define RPM_HDR_INTRO 16
#define RPM_HDR_MAX_IL 0xffffu
#define RPM_HDR_MAX_DL 0x0fffffffu

enum {
    RPM_T_NULL = 0, RPM_T_CHAR = 1, RPM_T_INT8 = 2, RPM_T_INT16 = 3,
    RPM_T_INT32 = 4, RPM_T_INT64 = 5, RPM_T_STRING = 6, RPM_T_BIN = 7,
    RPM_T_STRING_ARRAY = 8, RPM_T_I18NSTRING = 9
};

enum {
    RPMTAG_HEADERSIGNATURES = 62,
    RPMTAG_HEADERIMMUTABLE = 63,
    RPMTAG_HEADERI18NTABLE = 100,
    RPMSIGTAG_LONGSIZE = 270,
    RPMSIGTAG_LONGARCHIVESIZE = 271,
    RPMSIGTAG_SHA1 = 269,
    RPMSIGTAG_SHA256 = 273,
    RPMSIGTAG_SIZE = 1000,
    RPMSIGTAG_MD5 = 1004,
    RPMSIGTAG_PAYLOADSIZE = 1007,

    RPMTAG_NAME = 1000, RPMTAG_VERSION = 1001, RPMTAG_RELEASE = 1002,
    RPMTAG_EPOCH = 1003, RPMTAG_SUMMARY = 1004, RPMTAG_DESCRIPTION = 1005,
    RPMTAG_BUILDTIME = 1006, RPMTAG_BUILDHOST = 1007, RPMTAG_SIZE = 1009,
    RPMTAG_VENDOR = 1011, RPMTAG_LICENSE = 1014, RPMTAG_PACKAGER = 1015,
    RPMTAG_GROUP = 1016, RPMTAG_URL = 1020, RPMTAG_OS = 1021, RPMTAG_ARCH = 1022,
    RPMTAG_OLDFILENAMES = 1027, RPMTAG_FILESIZES = 1028, RPMTAG_FILEMODES = 1030,
    RPMTAG_FILERDEVS = 1033, RPMTAG_FILEMTIMES = 1034, RPMTAG_FILEDIGESTS = 1035,
    RPMTAG_FILELINKTOS = 1036, RPMTAG_FILEFLAGS = 1037, RPMTAG_FILEUSERNAME = 1039,
    RPMTAG_FILEGROUPNAME = 1040, RPMTAG_SOURCERPM = 1044, RPMTAG_FILEVERIFYFLAGS = 1045,
    RPMTAG_ARCHIVESIZE = 1046, RPMTAG_PROVIDENAME = 1047, RPMTAG_REQUIREFLAGS = 1048,
    RPMTAG_REQUIRENAME = 1049, RPMTAG_REQUIREVERSION = 1050,
    RPMTAG_CONFLICTFLAGS = 1053, RPMTAG_CONFLICTNAME = 1054, RPMTAG_CONFLICTVERSION = 1055,
    RPMTAG_CHANGELOGTIME = 1080, RPMTAG_CHANGELOGNAME = 1081, RPMTAG_CHANGELOGTEXT = 1082,
    RPMTAG_OBSOLETENAME = 1090, RPMTAG_FILEDEVICES = 1095, RPMTAG_FILEINODES = 1096,
    RPMTAG_FILELANGS = 1097, RPMTAG_SOURCEPACKAGE = 1106,
    RPMTAG_PROVIDEFLAGS = 1112, RPMTAG_PROVIDEVERSION = 1113,
    RPMTAG_OBSOLETEFLAGS = 1114, RPMTAG_OBSOLETEVERSION = 1115,
    RPMTAG_DIRINDEXES = 1116, RPMTAG_BASENAMES = 1117, RPMTAG_DIRNAMES = 1118,
    RPMTAG_PAYLOADFORMAT = 1124, RPMTAG_PAYLOADCOMPRESSOR = 1125,
    RPMTAG_PAYLOADFLAGS = 1126,
    RPMTAG_LONGFILESIZES = 5008, RPMTAG_LONGSIZE = 5009,
    RPMTAG_FILEDIGESTALGO = 5011,
    RPMTAG_RECOMMENDNAME = 5046, RPMTAG_RECOMMENDVERSION = 5047, RPMTAG_RECOMMENDFLAGS = 5048,
    RPMTAG_SUGGESTNAME = 5049, RPMTAG_SUGGESTVERSION = 5050, RPMTAG_SUGGESTFLAGS = 5051,
    RPMTAG_SUPPLEMENTNAME = 5052, RPMTAG_SUPPLEMENTVERSION = 5053,
    RPMTAG_SUPPLEMENTFLAGS = 5054,
    RPMTAG_ENHANCENAME = 5055, RPMTAG_ENHANCEVERSION = 5056, RPMTAG_ENHANCEFLAGS = 5057,
    RPMTAG_PAYLOADDIGEST = 5092, RPMTAG_PAYLOADDIGESTALGO = 5093
};

/* RPMSENSE_* flag bits */
#define RPMSENSE_LESS (1u << 1)
#define RPMSENSE_GREATER (1u << 2)
#define RPMSENSE_EQUAL (1u << 3)
#define RPMSENSE_POSTTRANS (1u << 5)
#define RPMSENSE_PREREQ (1u << 6)
#define RPMSENSE_PRETRANS (1u << 7)
#define RPMSENSE_SCRIPT_PRE (1u << 9)
#define RPMSENSE_SCRIPT_POST (1u << 10)
#define RPMSENSE_RPMLIB (1u << 24)
#define RPMSENSE_PRE_MASK (RPMSENSE_PREREQ | RPMSENSE_PRETRANS | RPMSENSE_POSTTRANS | \
                           RPMSENSE_SCRIPT_PRE | RPMSENSE_SCRIPT_POST)

#define RPMFILE_CONFIG (1u << 0)
#define RPMFILE_GHOST (1u << 6)

/* ------------------------------------------------------------------ */
/* header blobs                                                        */
/* ------------------------------------------------------------------ */

typedef struct rpm_hdr {
    const unsigned char *index;   /* il * 16 bytes */
    uint32_t il;
    const unsigned char *data;    /* dl bytes */
    uint32_t dl;
} rpm_hdr_t;

typedef struct rpm_layout {
    rpm_hdr_t sig;
    rpm_hdr_t hdr;
    size_t hdr_start;   /* file offset of the main header */
    size_t hdr_end;     /* first byte after the main header (payload start) */
    int source;         /* lead type 1: source package */
} rpm_layout_t;

/* Validate lead + signature + main header contained in buf[0..len). */
int rpm_layout_parse(const unsigned char *buf, size_t len, rpm_layout_t *out);
/* Read lead + both headers of a file (not the payload) into *buf. */
int rpm_read_headers(const char *path, unsigned char **buf, size_t *len);

int rpm_hdr_has(const rpm_hdr_t *h, uint32_t tag);
/* First string of STRING / I18NSTRING / STRING_ARRAY (malloc()ed) or NULL. */
char *rpm_hdr_string(const rpm_hdr_t *h, uint32_t tag);
/* All strings of a STRING_ARRAY / I18NSTRING / STRING tag. */
int rpm_hdr_strings(const rpm_hdr_t *h, uint32_t tag, char ***out, size_t *count);
void rpm_strings_free(char **list, size_t count);
/* Integer array of any width; *count 0 when absent. */
int rpm_hdr_ints(const rpm_hdr_t *h, uint32_t tag, uint64_t **out, size_t *count);
/* First integer of a tag or `def`. */
uint64_t rpm_hdr_int(const rpm_hdr_t *h, uint32_t tag, uint64_t def);

/* Fill a package from parsed headers (no file attributes). */
int rpm_fill_package(const rpm_layout_t *layout, package_t *pkg);
/* Parse a file: headers + file attributes + canonical file name. */
int rpm_parse_file(const package_parser_t *parser, const char *path, package_t *pkg);

/* Map RPMSENSE flags <-> packlib "<op> <evr>" ranges. */
char *rpm_range_from_flags(uint32_t flags, const char *evr);
uint32_t rpm_flags_from_range(const char *range, const char **evr);

/* "<name>-<version>-<release>.<arch>.rpm" */
char *rpm_canonical_name(const package_t *pkg);
/* rpm arch name of a package (attr rpm.arch, else packlib name mapping). */
const char *rpm_pkg_arch(const package_t *pkg);

/* Repository rendering into a bundle. */
int rpm_render_bundle(const package_parser_t *parser, const repolib_repository_t *repo,
                      repolib_bundle_t *bundle);
/* ------------------------------------------------------------------ */
/* incremental metadata (index + segment reuse)                        */
/* ------------------------------------------------------------------ */

#define RPM_PART_PRIMARY 0
#define RPM_PART_FILELISTS 1
#define RPM_PART_OTHER 2
#define RPM_PARTS 3

/* One "<package pkgid=...>...</package>\n" fragment of filelists/other. */
typedef struct rpm_seg_entry {
    char *pkgid;
    unsigned long long offset;
    unsigned long long length;
} rpm_seg_entry_t;

typedef struct rpm_seg_table {
    rpm_seg_entry_t *items;   /* sorted by pkgid */
    size_t count;
} rpm_seg_table_t;

/* Segment context for rpm_primary_parse(): which parts the beacons name. */
typedef struct rpm_index_ctx {
    const char *part[RPM_PARTS];                 /* hrefs from repomd.xml */
    const rpm_seg_table_t *table[RPM_PARTS];     /* filelists, other */
} rpm_index_ctx_t;

/*
 * Locations of primary/filelists/other from <dir>/repodata/repomd.xml.
 * hrefs[i] malloc()ed (NULL when absent). REPOLIB_ERR_NOT_FOUND without repomd.
 */
int rpm_repomd_parts(const char *dir, char *hrefs[RPM_PARTS]);
void rpm_parts_free(char *hrefs[RPM_PARTS]);
/* Beacons of every package fragment in decompressed filelists/other content. */
int rpm_seg_table_build(const char *plain, size_t len, rpm_seg_table_t *out);
const rpm_seg_entry_t *rpm_seg_table_find(const rpm_seg_table_t *t, const char *pkgid);
void rpm_seg_table_free(rpm_seg_table_t *t);
/*
 * Parse decompressed primary.xml into `repo`. With `ix` every package gets
 * "segment" attributes for the three parts (its own fragment offsets).
 */
int rpm_primary_parse(const package_parser_t *parser, const char *plain, size_t len,
                      const rpm_index_ctx_t *ix, repolib_repository_t *repo);

/* Parse primary.xml (optionally compressed) into a repository. */
int rpm_primary_load(const package_parser_t *parser, const char *data, size_t size,
                     repolib_repository_t **out);
/* Build a new .rpm from a package whose content tree carries data. */
int rpm_build_package(const package_t *pkg, char **data, size_t *size);
int rpm_write_package(const package_t *pkg, const char *path);

/* ------------------------------------------------------------------ */
/* header builder (writer.c), shared with rewrite.c                    */
/* ------------------------------------------------------------------ */

typedef struct rw_tag {
    uint32_t tag;
    uint32_t type;
    uint32_t count;
    unsigned char *data;
    size_t len;
} rw_tag_t;

typedef struct rw_hdr {
    rw_tag_t *tags;
    size_t n;
    size_t cap;
    int failed;
} rw_hdr_t;

typedef struct rw_rel {
    char **names;
    char **vers;
    uint32_t *flags;
    size_t n;
    size_t cap;
    int failed;
} rw_rel_t;

void rw_free(rw_hdr_t *h);
void rw_add(rw_hdr_t *h, uint32_t tag, uint32_t type, uint32_t count, const void *data,
            size_t len);
void rw_str(rw_hdr_t *h, uint32_t tag, uint32_t type, const char *s);
void rw_strs(rw_hdr_t *h, uint32_t tag, char **list, size_t n);
void rw_i32s(rw_hdr_t *h, uint32_t tag, const uint32_t *v, size_t n);
void rw_i32(rw_hdr_t *h, uint32_t tag, uint32_t v);
/* Serialize with an immutable region `region` (62 or 63) as first entry. */
int rw_build(rw_hdr_t *h, uint32_t region, unsigned char **out, size_t *outlen);
void rw_rel_add(rw_rel_t *r, const char *name, const char *ver, uint32_t flags);
void rw_rel_free(rw_rel_t *r);
void rw_rel_from(rw_rel_t *r, const package_t *p, packlib_dep_kind_t kind);
void rw_rel_emit(rw_hdr_t *h, rw_rel_t *r, uint32_t tname, uint32_t tflags, uint32_t tver);
int rw_has(const rw_rel_t *r, const char *name);
int rw_hex_to_bin(const char *hex, unsigned char *out, size_t n);

#endif /* RPM_INT_H */
