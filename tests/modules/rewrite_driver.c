/*
 * Metadata editing test driver (packlib_package_rewrite), format-agnostic.
 * The symbol is looked up exactly like repoctld does it:
 * packlib_module_symbol(parser, "packlib_package_rewrite").
 *
 *   rewrite_driver <module.so> <src> <dst> [edit...]
 *       edit: summary=S description=D license=L vendor=V url=U packager=P
 *             group=G section=S version=[E:]V[-R]
 *             +requires="name [op ver]"  -requires=name  (also provides,
 *             conflicts, obsoletes, recommends, suggests, replaces, breaks)
 *   rewrite_driver <module.so> --dump <file>
 *   rewrite_driver <module.so> --has-symbol
 */
#define _GNU_SOURCE
#include "packlib.h"
#include "packlib/package/rewrite.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int kind_of(const char *s, packlib_dep_kind_t *k)
{
    const struct { const char *n; packlib_dep_kind_t k; } t[] = {
        { "requires", PACKLIB_DEP_REQUIRES }, { "provides", PACKLIB_DEP_PROVIDES },
        { "conflicts", PACKLIB_DEP_CONFLICTS }, { "obsoletes", PACKLIB_DEP_OBSOLETES },
        { "recommends", PACKLIB_DEP_RECOMMENDS }, { "suggests", PACKLIB_DEP_SUGGESTS },
        { "replaces", PACKLIB_DEP_REPLACES }, { "breaks", PACKLIB_DEP_BREAKS }
    };
    size_t i;

    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (!strcmp(s, t[i].n)) {
            *k = t[i].k;
            return 0;
        }
    }
    return -1;
}

static int count_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    (void)size;
    if (getenv("DUMP_FILES")) {
        printf("file %d %s\n", (int)st->type, path);
    }
    (*(size_t *)ctx)++;
    return 0;
}

static void dump(const package_t *p)
{
    char *v = packlib_meta_ver_str(&p->version);
    const char *keys[] = { "description", "url", "packager", "maintainer", "group",
                           "section", "file.sha256" };
    size_t files = 0;
    size_t i;

    printf("name=%s\nevr=%s\narch=%s\nsummary=%s\nlicense=%s\nvendor=%s\n",
           p->name ? p->name : "", v ? v : "", packlib_arch_str(p->arch),
           p->summary ? p->summary : "", p->license ? p->license : "",
           p->vendor ? p->vendor : "");
    packlib_meta_ver_free(v);
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const char *a = packlib_package_attr_get(p, keys[i]);
        if (a) {
            printf("%s=%s\n", keys[i], a);
        }
    }
    for (i = 0; i < p->ndeps; i++) {
        printf("rel %s %s%s%s\n", packlib_dep_kind_str(p->deps[i].kind), p->deps[i].name,
               p->deps[i].version_range && *p->deps[i].version_range ? " " : "",
               p->deps[i].version_range ? p->deps[i].version_range : "");
    }
    packlib_package_content_walk(p, count_visit, &files);
    printf("files=%zu\n", files);
}

static int set_text(char **slot, const char *v)
{
    char *c = strdup(v);
    if (!c) {
        return -1;
    }
    free(*slot);
    *slot = c;
    return 0;
}

static int apply(package_t *p, const char *edit)
{
    const char *eq = strchr(edit, '=');
    char *key;
    const char *val;
    int rc = 0;

    if (!eq) {
        return -1;
    }
    key = strndup(edit, (size_t)(eq - edit));
    val = eq + 1;
    if (!key) {
        return -1;
    }
    if (!strcmp(key, "summary")) {
        rc = set_text(&p->summary, val);
    } else if (!strcmp(key, "license")) {
        rc = set_text(&p->license, val);
    } else if (!strcmp(key, "vendor")) {
        rc = set_text(&p->vendor, val);
    } else if (!strcmp(key, "version")) {
        package_meta_ver_t v;
        memset(&v, 0, sizeof(v));
        rc = packlib_meta_ver_parse(val, &v) == PACKLIB_OK ? 0 : -1;
        if (!rc) {
            free(p->version.version);
            free(p->version.release);
            p->version = v;
        }
    } else if (key[0] == '+' || key[0] == '-') {
        packlib_dep_kind_t k;
        if (kind_of(key + 1, &k)) {
            rc = -1;
        } else if (key[0] == '+') {
            char *copy = strdup(val);
            char *sp = copy ? strchr(copy, ' ') : NULL;
            if (sp) {
                *sp++ = '\0';
            }
            rc = copy && packlib_package_relation_add(p, k, copy, sp ? sp : "",
                                                      PACKAGE_ARCH_UNKNOWN, 0) == PACKLIB_OK
                     ? 0
                     : -1;
            free(copy);
        } else {
            size_t i;
            size_t j = 0;
            for (i = 0; i < p->ndeps; i++) {
                if (p->deps[i].kind == k && !strcmp(p->deps[i].name, val)) {
                    free(p->deps[i].name);
                    free(p->deps[i].version_range);
                    continue;
                }
                p->deps[j++] = p->deps[i];
            }
            p->ndeps = j;
        }
    } else {
        rc = packlib_package_attr_set(p, key, val) == PACKLIB_OK ? 0 : -1;
    }
    free(key);
    return rc;
}

int main(int argc, char **argv)
{
    package_parser_t *parser;
    packlib_package_rewrite_fn rewrite;
    package_t p;
    int i;
    int rc;

    if (argc < 3) {
        fprintf(stderr, "usage: rewrite_driver <module.so> <src> <dst> [edit...]\n");
        return 2;
    }
    parser = packlib_module_fload(argv[1]);
    if (!parser) {
        fprintf(stderr, "cannot load %s\n", argv[1]);
        return 2;
    }
    *(void **)&rewrite = packlib_module_symbol(parser, "packlib_package_rewrite");
    if (!strcmp(argv[2], "--has-symbol")) {
        printf("%s\n", rewrite ? "yes" : "no");
        packlib_module_unload(parser);
        return 0;
    }
    if (!strcmp(argv[2], "--dump") && argc >= 4) {
        p = packlib_package_fload(parser, argv[3]);
        if (!p.name || !*p.name) {
            fprintf(stderr, "not a package: %s\n", argv[3]);
            packlib_package_destroy(&p);
            packlib_module_unload(parser);
            return 1;
        }
        dump(&p);
        packlib_package_destroy(&p);
        packlib_module_unload(parser);
        return 0;
    }
    if (argc < 4 || !rewrite) {
        fprintf(stderr, "rewrite unsupported or bad arguments\n");
        packlib_module_unload(parser);
        return 2;
    }
    p = packlib_package_fload(parser, argv[2]);
    if (!p.name || !*p.name) {
        fprintf(stderr, "not a package: %s\n", argv[2]);
        return 1;
    }
    for (i = 4; i < argc; i++) {
        if (apply(&p, argv[i])) {
            fprintf(stderr, "bad edit: %s\n", argv[i]);
            return 2;
        }
    }
    rc = rewrite(parser, &p, argv[2], argv[3]);
    packlib_package_destroy(&p);
    if (rc != PACKLIB_OK) {
        fprintf(stderr, "rewrite failed: %d\n", rc);
        packlib_module_unload(parser);
        return 1;
    }
    p = packlib_package_fload(parser, argv[3]);
    printf("rewrite OK\n");
    dump(&p);
    packlib_package_destroy(&p);
    packlib_module_unload(parser);
    return 0;
}
