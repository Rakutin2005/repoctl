#define _GNU_SOURCE
#include "deb.h"
#include "deb_internal.h"

#include "repoctl_mc.h"

#include "packlib/attr.h"
#include "packlib/dependency.h"
#include "packlib/metadata/arch.h"
#include "packlib/metadata/version.h"
#include "repolib/storage.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------------ */
/* RFC 822 paragraphs                                                  */
/* ------------------------------------------------------------------ */

void deb_paragraph_free(deb_paragraph_t *p)
{
    size_t i;

    if (!p) {
        return;
    }
    for (i = 0; i < p->count; i++) {
        free(p->fields[i].name);
        free(p->fields[i].value);
    }
    free(p->fields);
    memset(p, 0, sizeof(*p));
}

const char *deb_paragraph_get(const deb_paragraph_t *p, const char *name)
{
    size_t i;

    for (i = 0; p && i < p->count; i++) {
        if (!strcasecmp(p->fields[i].name, name)) {
            return p->fields[i].value;
        }
    }
    return NULL;
}

static char *deb_strndup(const char *s, size_t n)
{
    char *out = (char *)malloc(n + 1);

    if (out) {
        memcpy(out, s, n);
        out[n] = '\0';
    }
    return out;
}

static int deb_field_push(deb_paragraph_t *p, const char *name, size_t nlen,
                          const char *value, size_t vlen)
{
    deb_field_t *f;

    if (p->count == p->cap) {
        size_t cap = p->cap ? p->cap * 2 : 16;
        void *grown = realloc(p->fields, cap * sizeof(*p->fields));
        if (!grown) {
            return -1;
        }
        p->fields = (deb_field_t *)grown;
        p->cap = cap;
    }
    f = &p->fields[p->count];
    f->name = deb_strndup(name, nlen);
    f->value = deb_strndup(value, vlen);
    if (!f->name || !f->value) {
        free(f->name);
        free(f->value);
        return -1;
    }
    p->count++;
    return 0;
}

static int deb_field_append(deb_field_t *f, const char *line, size_t len)
{
    size_t old = strlen(f->value);
    char *grown = (char *)realloc(f->value, old + len + 2);

    if (!grown) {
        return -1;
    }
    grown[old] = '\n';
    memcpy(grown + old + 1, line, len);
    grown[old + 1 + len] = '\0';
    f->value = grown;
    return 0;
}

int deb_paragraph_parse(const char **text, const char *end, deb_paragraph_t *out)
{
    const char *p = *text;
    int started = 0;

    memset(out, 0, sizeof(*out));
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = eol ? eol : end;
        const char *next = eol ? eol + 1 : end;
        size_t len = (size_t)(line_end - p);

        if (len && p[len - 1] == '\r') {
            len--;
        }
        /* blank line (only whitespace) terminates a paragraph */
        {
            size_t k = 0;
            while (k < len && (p[k] == ' ' || p[k] == '\t')) {
                k++;
            }
            if (k == len) {
                if (started) {
                    *text = next;
                    return 1;
                }
                p = next;
                continue;
            }
        }
        if (p[0] == '#') {
            p = next;
            continue;
        }
        if (p[0] == ' ' || p[0] == '\t') {
            if (!out->count) {
                deb_paragraph_free(out);
                return -1;
            }
            /* continuation: keep the leading space, as dpkg stores it */
            if (deb_field_append(&out->fields[out->count - 1], p, len)) {
                deb_paragraph_free(out);
                return -1;
            }
        } else {
            const char *colon = memchr(p, ':', len);
            const char *v;
            const char *vend = p + len;

            if (!colon || colon == p) {
                deb_paragraph_free(out);
                return -1;
            }
            v = colon + 1;
            while (v < vend && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t')) {
                vend--;
            }
            if (deb_field_push(out, p, (size_t)(colon - p), v, (size_t)(vend - v))) {
                deb_paragraph_free(out);
                return -1;
            }
            started = 1;
        }
        p = next;
    }
    *text = end;
    return started ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* dpkg version comparison                                             */
/* ------------------------------------------------------------------ */

static int deb_order(int c)
{
    if (isdigit(c)) {
        return 0;
    }
    if (isalpha(c)) {
        return c;
    }
    if (c == '~') {
        return -1;
    }
    if (c) {
        return c + 256;
    }
    return 0;
}

static int deb_verrevcmp(const char *a, const char *ae, const char *b, const char *be)
{
    while (a < ae || b < be) {
        int first_diff = 0;

        while ((a < ae && !isdigit((unsigned char)*a)) ||
               (b < be && !isdigit((unsigned char)*b))) {
            int ac = a < ae ? deb_order((unsigned char)*a) : 0;
            int bc = b < be ? deb_order((unsigned char)*b) : 0;

            if (ac != bc) {
                return ac - bc;
            }
            a++;
            b++;
        }
        while (a < ae && *a == '0') {
            a++;
        }
        while (b < be && *b == '0') {
            b++;
        }
        while (a < ae && b < be && isdigit((unsigned char)*a) &&
               isdigit((unsigned char)*b)) {
            if (!first_diff) {
                first_diff = *a - *b;
            }
            a++;
            b++;
        }
        if (a < ae && isdigit((unsigned char)*a)) {
            return 1;
        }
        if (b < be && isdigit((unsigned char)*b)) {
            return -1;
        }
        if (first_diff) {
            return first_diff;
        }
    }
    return 0;
}

static void deb_split(const char *v, unsigned long long *epoch, const char **up,
                      const char **upe, const char **rev, const char **reve)
{
    const char *colon = strchr(v, ':');
    const char *end = v + strlen(v);
    const char *dash;

    *epoch = 0;
    if (colon) {
        *epoch = strtoull(v, NULL, 10);
        v = colon + 1;
    }
    dash = strrchr(v, '-');
    *up = v;
    if (dash) {
        *upe = dash;
        *rev = dash + 1;
    } else {
        *upe = end;
        *rev = end;
    }
    *reve = end;
}

int deb_version_compare(const char *a, const char *b)
{
    unsigned long long ea;
    unsigned long long eb;
    const char *ua, *uae, *ra, *rae;
    const char *ub, *ube, *rb, *rbe;
    int r;

    deb_split(a ? a : "", &ea, &ua, &uae, &ra, &rae);
    deb_split(b ? b : "", &eb, &ub, &ube, &rb, &rbe);
    if (ea != eb) {
        return ea < eb ? -1 : 1;
    }
    r = deb_verrevcmp(ua, uae, ub, ube);
    if (r) {
        return r < 0 ? -1 : 1;
    }
    r = deb_verrevcmp(ra, rae, rb, rbe);
    return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

/* ------------------------------------------------------------------ */
/* architectures                                                       */
/* ------------------------------------------------------------------ */

static const char *deb_arch_from_packlib(package_architecture_t a)
{
    switch (a) {
    case PACKAGE_ARCH_GENERIC: return "all";
    case PACKAGE_ARCH_X86: return "i386";
    case PACKAGE_ARCH_X86_64: return "amd64";
    case PACKAGE_ARCH_ARM: return "armhf";
    case PACKAGE_ARCH_ARM64: return "arm64";
    case PACKAGE_ARCH_PPC64: return "ppc64";
    case PACKAGE_ARCH_PPC64LE: return "ppc64el";
    case PACKAGE_ARCH_RISCV64: return "riscv64";
    case PACKAGE_ARCH_S390X: return "s390x";
    case PACKAGE_ARCH_MIPS: return "mips";
    case PACKAGE_ARCH_MIPS64: return "mips64el";
    case PACKAGE_ARCH_UNKNOWN: break;
    }
    return "all";
}

static package_architecture_t deb_arch_to_packlib(const char *s)
{
    if (!s) {
        return PACKAGE_ARCH_UNKNOWN;
    }
    if (!strcmp(s, "armhf") || !strcmp(s, "armel")) {
        return PACKAGE_ARCH_ARM;
    }
    if (!strcmp(s, "ppc64el")) {
        return PACKAGE_ARCH_PPC64LE;
    }
    if (!strcmp(s, "mipsel")) {
        return PACKAGE_ARCH_MIPS;
    }
    if (!strcmp(s, "mips64el")) {
        return PACKAGE_ARCH_MIPS64;
    }
    return packlib_arch_parse(s);
}

const char *deb_arch_name(const package_t *pkg)
{
    const char *a = packlib_package_attr_get(pkg, "deb.arch");

    return a && *a ? a : deb_arch_from_packlib(pkg->arch);
}

/* ------------------------------------------------------------------ */
/* relations                                                           */
/* ------------------------------------------------------------------ */

static const char *deb_skip_ws(const char *p, const char *e)
{
    while (p < e && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

/* Parse one atom "name[:qual] [(op ver)] [[archs]] [<profiles>]". */
static int deb_atom_add(package_t *pkg, packlib_dep_kind_t kind, unsigned flags,
                        const char *p, const char *e)
{
    const char *name_start;
    const char *name_end;
    char *name;
    char *range = NULL;
    int rc;

    p = deb_skip_ws(p, e);
    while (e > p && isspace((unsigned char)e[-1])) {
        e--;
    }
    if (p >= e) {
        return PACKLIB_OK;
    }
    name_start = p;
    while (p < e && !isspace((unsigned char)*p) && *p != '(' && *p != '[' && *p != '<') {
        p++;
    }
    name_end = p;
    {
        /* strip ":any" / ":native" style qualifiers */
        const char *q = memchr(name_start, ':', (size_t)(name_end - name_start));
        if (q) {
            name_end = q;
        }
    }
    if (name_end == name_start) {
        return PACKLIB_ERR_PARSE;
    }
    name = deb_strndup(name_start, (size_t)(name_end - name_start));
    if (!name) {
        return PACKLIB_ERR_NOMEM;
    }
    p = deb_skip_ws(p, e);
    if (p < e && *p == '(') {
        const char *close = memchr(p, ')', (size_t)(e - p));
        const char *q;
        const char *op;
        const char *ver_start;
        const char *ver_end;
        mc_buf_t b;

        if (!close) {
            free(name);
            return PACKLIB_ERR_PARSE;
        }
        q = deb_skip_ws(p + 1, close);
        if (close - q >= 2 && !strncmp(q, ">>", 2)) {
            op = ">";
            q += 2;
        } else if (close - q >= 2 && !strncmp(q, "<<", 2)) {
            op = "<";
            q += 2;
        } else if (close - q >= 2 && !strncmp(q, ">=", 2)) {
            op = ">=";
            q += 2;
        } else if (close - q >= 2 && !strncmp(q, "<=", 2)) {
            op = "<=";
            q += 2;
        } else if (q < close && *q == '=') {
            op = "=";
            q++;
        } else if (q < close && *q == '>') {
            op = ">="; /* obsolete form means >= */
            q++;
        } else if (q < close && *q == '<') {
            op = "<="; /* obsolete form means <= */
            q++;
        } else {
            op = "=";
        }
        ver_start = deb_skip_ws(q, close);
        ver_end = close;
        while (ver_end > ver_start && isspace((unsigned char)ver_end[-1])) {
            ver_end--;
        }
        mc_buf_init(&b);
        mc_buf_printf(&b, "%s %.*s", op, (int)(ver_end - ver_start), ver_start);
        range = mc_buf_take(&b, NULL);
        if (!range) {
            free(name);
            return PACKLIB_ERR_NOMEM;
        }
    }
    rc = packlib_package_relation_add(pkg, kind, name, range ? range : "",
                                      PACKAGE_ARCH_UNKNOWN, flags);
    free(name);
    free(range);
    return rc;
}

static int deb_relations_add(package_t *pkg, packlib_dep_kind_t kind, unsigned flags,
                             const char *value)
{
    const char *p = value;
    const char *end;

    if (!value) {
        return PACKLIB_OK;
    }
    end = value + strlen(value);
    while (p < end) {
        const char *comma = memchr(p, ',', (size_t)(end - p));
        const char *group_end = comma ? comma : end;
        const char *q = p;
        int first = 1;

        while (q < group_end) {
            const char *bar = memchr(q, '|', (size_t)(group_end - q));
            const char *atom_end = bar ? bar : group_end;
            const char *t = deb_skip_ws(q, atom_end);
            int rc;

            if (t < atom_end) {
                rc = deb_atom_add(pkg, kind,
                                  flags | (first ? 0u : (unsigned)PACKLIB_DEP_FLAG_ALTERNATIVE),
                                  q, atom_end);
                if (rc != PACKLIB_OK) {
                    return rc;
                }
                first = 0;
            }
            q = bar ? bar + 1 : group_end;
        }
        p = comma ? comma + 1 : end;
    }
    return PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* control -> package                                                  */
/* ------------------------------------------------------------------ */

static int deb_set(char **slot, const char *value)
{
    char *copy = strdup(value ? value : "");

    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    free(*slot);
    *slot = copy;
    return PACKLIB_OK;
}

/* Long description: continuation lines with one leading space removed, " ." -> "" */
static char *deb_long_description(const char *value)
{
    const char *nl = value ? strchr(value, '\n') : NULL;
    mc_buf_t b;
    int first = 1;

    mc_buf_init(&b);
    while (nl) {
        const char *line = nl + 1;
        const char *next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) : strlen(line);

        if (len && (*line == ' ' || *line == '\t')) {
            line++;
            len--;
        }
        if (!first) {
            mc_buf_puts(&b, "\n");
        }
        first = 0;
        if (!(len == 1 && line[0] == '.')) {
            mc_buf_put(&b, line, len);
        }
        nl = next;
    }
    return mc_buf_take(&b, NULL);
}

int deb_package_from_control(package_t *pkg, const deb_paragraph_t *p,
                             const char *raw, size_t rawlen)
{
    const char *name = deb_paragraph_get(p, "Package");
    const char *version = deb_paragraph_get(p, "Version");
    const char *arch = deb_paragraph_get(p, "Architecture");
    const char *desc = deb_paragraph_get(p, "Description");
    const char *v;
    char *canon;
    int rc;

    if (!name || !*name || !version || !*version) {
        return PACKLIB_ERR_PARSE;
    }
    if (!repolib_storage_name_valid(name)) {
        return PACKLIB_ERR_PARSE;
    }
    rc = deb_set(&pkg->name, name);
    if (rc == PACKLIB_OK) {
        rc = packlib_meta_ver_parse(version, &pkg->version);
    }
    if (rc != PACKLIB_OK) {
        return rc;
    }
    pkg->arch = deb_arch_to_packlib(arch);
    if (desc) {
        const char *nl = strchr(desc, '\n');
        char *summary = deb_strndup(desc, nl ? (size_t)(nl - desc) : strlen(desc));
        char *longd = deb_long_description(desc);

        if (!summary || !longd) {
            free(summary);
            free(longd);
            return PACKLIB_ERR_NOMEM;
        }
        free(pkg->summary);
        pkg->summary = summary;
        packlib_package_attr_set(pkg, "description", *longd ? longd : summary);
        free(longd);
    }
    deb_set(&pkg->license, "");
    v = deb_paragraph_get(p, "Origin");
    deb_set(&pkg->vendor, v ? v : "");

    packlib_package_attr_set(pkg, "deb.arch", arch ? arch : "all");
    if ((v = deb_paragraph_get(p, "Maintainer")) != NULL) {
        packlib_package_attr_set(pkg, "maintainer", v);
        packlib_package_attr_set(pkg, "packager", v);
    }
    if ((v = deb_paragraph_get(p, "Homepage")) != NULL) {
        packlib_package_attr_set(pkg, "url", v);
    }
    if ((v = deb_paragraph_get(p, "Section")) != NULL) {
        packlib_package_attr_set(pkg, "section", v);
    }
    if ((v = deb_paragraph_get(p, "Priority")) != NULL) {
        packlib_package_attr_set(pkg, "priority", v);
    }
    if ((v = deb_paragraph_get(p, "Source")) != NULL) {
        packlib_package_attr_set(pkg, "deb.source", v);
    }
    if ((v = deb_paragraph_get(p, "Multi-Arch")) != NULL) {
        packlib_package_attr_set(pkg, "deb.multiarch", v);
    }
    if ((v = deb_paragraph_get(p, "Installed-Size")) != NULL) {
        char *endp = NULL;
        unsigned long long kib = strtoull(v, &endp, 10);
        mc_buf_t b;
        char *text;

        packlib_package_attr_set(pkg, "deb.installed_size", v);
        if (endp != v && kib <= UINT64_MAX / 1024) {
            mc_buf_init(&b);
            mc_buf_printf(&b, "%llu", kib * 1024ULL);
            text = mc_buf_take(&b, NULL);
            if (text) {
                packlib_package_attr_set(pkg, "installed.size", text);
                free(text);
            }
        }
    }

    {
        struct { const char *field; packlib_dep_kind_t kind; unsigned flags; } rel[] = {
            { "Pre-Depends", PACKLIB_DEP_REQUIRES, PACKLIB_DEP_FLAG_PRE },
            { "Depends", PACKLIB_DEP_REQUIRES, 0 },
            { "Recommends", PACKLIB_DEP_RECOMMENDS, 0 },
            { "Suggests", PACKLIB_DEP_SUGGESTS, 0 },
            { "Enhances", PACKLIB_DEP_ENHANCES, 0 },
            { "Breaks", PACKLIB_DEP_BREAKS, 0 },
            { "Conflicts", PACKLIB_DEP_CONFLICTS, 0 },
            { "Replaces", PACKLIB_DEP_REPLACES, 0 },
            { "Provides", PACKLIB_DEP_PROVIDES, 0 }
        };
        size_t i;

        for (i = 0; i < sizeof(rel) / sizeof(rel[0]); i++) {
            rc = deb_relations_add(pkg, rel[i].kind, rel[i].flags,
                                   deb_paragraph_get(p, rel[i].field));
            if (rc != PACKLIB_OK) {
                return rc;
            }
        }
    }

    if (raw) {
        char *copy = deb_strndup(raw, rawlen);
        size_t len;

        if (!copy) {
            return PACKLIB_ERR_NOMEM;
        }
        len = strlen(copy);
        while (len && (copy[len - 1] == '\n' || copy[len - 1] == '\r')) {
            copy[--len] = '\0';
        }
        packlib_package_attr_set(pkg, "deb.control", copy);
        free(copy);
    }

    {
        mc_buf_t b;
        const char *up = strchr(version, ':');

        mc_buf_init(&b);
        mc_buf_printf(&b, "%s_%s_%s.deb", name, up ? up + 1 : version,
                      arch ? arch : "all");
        canon = mc_buf_take(&b, NULL);
        if (!canon) {
            return PACKLIB_ERR_NOMEM;
        }
        packlib_package_attr_set(pkg, "canonical.filename", canon);
        free(canon);
    }
    return PACKLIB_OK;
}

/* ------------------------------------------------------------------ */
/* package -> control                                                  */
/* ------------------------------------------------------------------ */

static const char *deb_kind_field(packlib_dep_kind_t kind, unsigned flags)
{
    switch (kind) {
    case PACKLIB_DEP_REQUIRES:
        return (flags & PACKLIB_DEP_FLAG_PRE) ? "Pre-Depends" : "Depends";
    case PACKLIB_DEP_RECOMMENDS: return "Recommends";
    case PACKLIB_DEP_SUGGESTS: return "Suggests";
    case PACKLIB_DEP_ENHANCES: return "Enhances";
    case PACKLIB_DEP_BREAKS: return "Breaks";
    case PACKLIB_DEP_CONFLICTS: return "Conflicts";
    case PACKLIB_DEP_REPLACES: return "Replaces";
    case PACKLIB_DEP_PROVIDES: return "Provides";
    default: return NULL;
    }
}

static void deb_put_relation(mc_buf_t *b, const package_dependency_t *d)
{
    int op;
    const char *ver;

    mc_buf_puts(b, d->name);
    packlib_dependency_range_split(d->version_range, &op, &ver);
    if (op && ver && *ver) {
        const char *ops[] = { "", "=", ">=", "<=", ">>", "<<" };
        mc_buf_printf(b, " (%s %s)", ops[op], ver);
    }
}

static void deb_put_relations(mc_buf_t *b, const package_t *pkg, const char *field)
{
    size_t i;
    int any = 0;

    for (i = 0; i < pkg->ndeps; i++) {
        const package_dependency_t *d = &pkg->deps[i];
        const char *f = deb_kind_field(d->kind, d->flags);

        if (!f || strcmp(f, field)) {
            continue;
        }
        if (!any) {
            mc_buf_printf(b, "%s: ", field);
        } else if (d->flags & PACKLIB_DEP_FLAG_ALTERNATIVE) {
            mc_buf_puts(b, " | ");
        } else {
            mc_buf_puts(b, ", ");
        }
        deb_put_relation(b, d);
        any = 1;
    }
    if (any) {
        mc_buf_puts(b, "\n");
    }
}

static void deb_put_long(mc_buf_t *b, const char *text)
{
    const char *p = text;

    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);

        if (!len) {
            mc_buf_puts(b, " .\n");
        } else {
            mc_buf_puts(b, " ");
            mc_buf_put(b, p, len);
            mc_buf_puts(b, "\n");
        }
        p = nl ? nl + 1 : NULL;
    }
}

char *deb_control_generate(const package_t *pkg)
{
    mc_buf_t b;
    char *evr = mc_evr(&pkg->version);
    const char *v;
    const char *fields[] = { "Pre-Depends", "Depends", "Recommends", "Suggests",
                             "Enhances", "Breaks", "Conflicts", "Replaces", "Provides" };
    size_t i;

    if (!evr) {
        return NULL;
    }
    mc_buf_init(&b);
    mc_buf_printf(&b, "Package: %s\nVersion: %s\nArchitecture: %s\n",
                  pkg->name ? pkg->name : "", evr, deb_arch_name(pkg));
    free(evr);
    v = packlib_package_attr_get(pkg, "maintainer");
    if (!v) {
        v = packlib_package_attr_get(pkg, "packager");
    }
    mc_buf_printf(&b, "Maintainer: %s\n", v && *v ? v : "unknown <unknown@localhost>");
    if ((v = packlib_package_attr_get(pkg, "deb.installed_size")) != NULL) {
        mc_buf_printf(&b, "Installed-Size: %s\n", v);
    } else if ((v = packlib_package_attr_get(pkg, "installed.size")) != NULL) {
        mc_buf_printf(&b, "Installed-Size: %llu\n", (strtoull(v, NULL, 10) + 1023) / 1024);
    }
    if ((v = packlib_package_attr_get(pkg, "section")) != NULL) {
        mc_buf_printf(&b, "Section: %s\n", v);
    }
    if ((v = packlib_package_attr_get(pkg, "priority")) != NULL) {
        mc_buf_printf(&b, "Priority: %s\n", v);
    }
    if ((v = packlib_package_attr_get(pkg, "deb.multiarch")) != NULL) {
        mc_buf_printf(&b, "Multi-Arch: %s\n", v);
    }
    if ((v = packlib_package_attr_get(pkg, "url")) != NULL && *v) {
        mc_buf_printf(&b, "Homepage: %s\n", v);
    }
    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        deb_put_relations(&b, pkg, fields[i]);
    }
    mc_buf_printf(&b, "Description: %s\n",
                  pkg->summary && *pkg->summary ? pkg->summary : (pkg->name ? pkg->name : ""));
    v = packlib_package_attr_get(pkg, "description");
    if (v && *v && (!pkg->summary || strcmp(v, pkg->summary))) {
        deb_put_long(&b, v);
    }
    return mc_buf_take(&b, NULL);
}
