/*
 * Test driver for the pacman module. Everything goes through
 * packlib_module_fload + the packlib/repolib dispatchers.
 *
 *   pacman_test inspect <module.so> <package>
 *   pacman_test render  <module.so> <repodir> <db_name> [arch...]
 *   pacman_test mload   <module.so> <db file>
 *   pacman_test build   <module.so> <out.pkg.tar.zst>
 *   pacman_test memory  <module.so> <package>
 *   pacman_test index   <module.so> <repodir>
 *   pacman_test sync    <module.so> <repodir> <mode> <db_name> [arch...]
 *       mode: inc    incremental (index + reuse)
 *             full   parse everything, no reuse
 *             tamper incremental, every segment offset shifted (beacons fail)
 *             slim   incremental, packages keep only location/file.size/segment
 */
#define _GNU_SOURCE
#include "packlib.h"
#include "repolib.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_pkg(const package_t *p)
{
    char *v = packlib_meta_ver_str(&p->version);
    size_t i;

    printf("name=%s\n", p->name ? p->name : "");
    printf("epoch=%llu\nversion=%s\nrelease=%s\n", p->version.epoch,
           p->version.version ? p->version.version : "",
           p->version.release ? p->version.release : "");
    printf("arch=%s\n", packlib_arch_str(p->arch));
    printf("summary=%s\nlicense=%s\nvendor=%s\n", p->summary ? p->summary : "",
           p->license ? p->license : "", p->vendor ? p->vendor : "");
    for (i = 0; i < p->ndeps; i++) {
        printf("rel=%s %s %s\n", packlib_dep_kind_str(p->deps[i].kind), p->deps[i].name,
               p->deps[i].version_range);
    }
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k;
        const char *val;
        packlib_package_attr_at(p, i, &k, &val);
        if (strcmp(k, "file.source") && strcmp(k, "file.mtime")) {
            printf("attr.%s=%s\n", k, val);
        }
    }
    printf("content.count=%zu\n", packlib_package_content_count(p));
    packlib_meta_ver_free(v);
}

static int read_all(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *data = malloc((size_t)n + 1);
    if (!*data || fread(*data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *size = (size_t)n;
    return 0;
}

static void slim_pkg(package_t *p, int tamper)
{
    size_t i = 0;

    while (i < p->nattrs) {
        const char *k = p->attrs[i].key;
        if (strcmp(k, "location") && strcmp(k, "file.size") && strcmp(k, "segment")) {
            packlib_package_attr_remove(p, k);
            i = 0;
            continue;
        }
        i++;
    }
    if (tamper) {
        size_t n = packlib_package_attr_count(p, "segment");
        char **vals = calloc(n + 1, sizeof(*vals));
        for (i = 0; i < n; i++) {
            char *part = NULL;
            repolib_segment_t seg;
            repolib_segment_parse(packlib_package_attr_nth(p, "segment", i), &part, &seg);
            if (asprintf(&vals[i], "%s %llu %llu", part, seg.offset + 512, seg.length) < 0) {
                vals[i] = NULL;
            }
            free(part);
        }
        repolib_segment_clear(p);
        for (i = 0; i < n; i++) {
            packlib_package_attr_add(p, "segment", vals[i]);
            free(vals[i]);
        }
        free(vals);
    }
}

static int do_sync(package_parser_t *parser, int argc, char **argv)
{
    const char *dir = argv[3];
    const char *mode = argv[4];
    repolib_repository_t *repo = NULL;
    repolib_sync_stats_t st;
    repolib_bundle_t *bundle = NULL;
    char *data = NULL;
    size_t size = 0;
    size_t written = 0;
    int full = !strcmp(mode, "full");
    /* reindex: records from the index, rendered without reuse (what repoctld
     * does after an attribute change, e.g. edited package groups) */
    int reindex = !strcmp(mode, "reindex");
    int rc;
    int i;

    rc = repolib_repository_sync(parser, dir, full ? REPOLIB_SYNC_FULL : 0, &repo, &st);
    if (rc == 0) {
        repolib_repository_attr_set(repo, "db_name", argv[5]);
        for (i = 6; i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            if (eq) { /* key=value: repository attribute (meta groups) */
                *eq = '\0';
                repolib_repository_attr_set(repo, argv[i], eq + 1);
            } else {
                repolib_repository_attr_add(repo, "architectures", argv[i]);
            }
        }
        if (full || reindex) {
            repolib_repository_attr_set(repo, "render.base", "");
        }
    }
    if (rc == 0 && (!strcmp(mode, "slim") || !strcmp(mode, "tamper"))) {
        repolib_package_record_t **recs = NULL;
        size_t n = 0;
        size_t k;
        repolib_repository_records(repo, &recs, &n);
        for (k = 0; k < n; k++) {
            repolib_version_node_t *v;
            for (v = recs[k]->head; v; v = v->next) {
                /* only packages taken from the index are slimmed, like repoctld does */
                if (packlib_package_attr_count(v->package, "segment") ||
                    !packlib_package_content_count(v->package)) {
                    slim_pkg((package_t *)(uintptr_t)v->package, !strcmp(mode, "tamper"));
                }
            }
        }
        repolib_repository_records_free(recs);
    }
    if (rc == 0) {
        rc = repolib_repository_render(parser, repo, NULL, &size, &data);
    }
    if (rc == 0) {
        rc = repolib_bundle_mload(data, size, &bundle);
    }
    if (rc == 0) {
        rc = repolib_bundle_fflush(bundle, dir, 0, &written);
    }
    printf("files=%zu indexed=%zu parsed=%zu stale=%zu invalid=%zu has_index=%d changed=%d "
           "written=%zu\n", st.files, st.indexed, st.parsed, st.stale, st.invalid,
           st.has_index, st.changed, written);
    if (rc) {
        fprintf(stderr, "sync failed: %s\n", repolib_strerror(rc));
    }
    repolib_bundle_destroy(bundle);
    repolib_render_free(data);
    repolib_repository_destroy(repo);
    return rc;
}

static int do_index(package_parser_t *parser, const char *dir)
{
    repolib_repository_t *repo = NULL;
    repolib_package_record_t **recs = NULL;
    size_t n = 0;
    size_t k;
    int rc = repolib_repository_index(parser, dir, &repo);

    if (rc) {
        printf("index=%s\n", repolib_strerror(rc));
        return rc == REPOLIB_ERR_NOT_FOUND ? 0 : rc;
    }
    repolib_repository_records(repo, &recs, &n);
    for (k = 0; k < n; k++) {
        repolib_version_node_t *v;
        for (v = recs[k]->head; v; v = v->next) {
            const package_t *p = v->package;
            size_t i;
            printf("pkg %s %s %s loc=%s size=%s deps=%zu", p->name, v->key,
                   packlib_arch_str(p->arch),
                   packlib_package_attr_get(p, "location") ? packlib_package_attr_get(p, "location") : "-",
                   packlib_package_attr_get(p, "file.size") ? packlib_package_attr_get(p, "file.size") : "-",
                   p->ndeps);
            for (i = 0; i < packlib_package_attr_count(p, "segment"); i++) {
                printf(" seg=[%s]", packlib_package_attr_nth(p, "segment", i));
            }
            printf("\n");
        }
    }
    repolib_repository_records_free(recs);
    repolib_repository_destroy(repo);
    return 0;
}

int main(int argc, char **argv)
{
    package_parser_t *parser;
    int rc = 0;

    if (argc < 4) {
        fprintf(stderr, "usage: see source\n");
        return 2;
    }
    parser = packlib_module_fload(argv[2]);
    if (!parser) {
        fprintf(stderr, "cannot load module %s\n", argv[2]);
        return 1;
    }
    if (strcmp(packlib_module_name(parser), "pacman")) {
        fprintf(stderr, "wrong module name\n");
        return 1;
    }
    if (!strcmp(argv[1], "index")) {
        rc = do_index(parser, argv[3]);
    } else if (!strcmp(argv[1], "sync") && argc >= 6) {
        rc = do_sync(parser, argc, argv);
    } else if (!strcmp(argv[1], "inspect")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        if (!p.name || !*p.name) {
            fprintf(stderr, "parse failed\n");
            rc = 1;
        } else {
            print_pkg(&p);
        }
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[1], "render") && argc >= 5) {
        repolib_repository_t *repo = NULL;
        int i;
        rc = repolib_repository_fload(parser, argv[3], &repo);
        if (rc == 0) {
            repolib_repository_attr_set(repo, "db_name", argv[4]);
            for (i = 5; i < argc; i++) {
                repolib_repository_attr_add(repo, "architectures", argv[i]);
            }
            rc = repolib_repository_fflush(parser, repo, argv[3]);
        }
        if (rc == 0) {
            size_t sz;
            char *d;
            repolib_dependency_graph_t *g = NULL;
            repolib_summary_t *s = NULL;
            if (repolib_registry_render(parser, repo, NULL, &sz, &d) == 0) {
                fwrite(d, 1, sz, stdout);
                repolib_render_free(d);
            }
            repolib_graph_build(repo, &g);
            if (g && repolib_graph_render(parser, g, "text", &sz, &d) == 0) {
                fwrite(d, 1, sz, stdout);
                repolib_render_free(d);
            }
            repolib_summary_build(repo, g, &s);
            if (s && repolib_summary_render(parser, s, NULL, &sz, &d) == 0) {
                fwrite(d, 1, sz, stdout);
                repolib_render_free(d);
            }
            repolib_summary_destroy(s);
            repolib_graph_destroy(g);
        }
        repolib_repository_destroy(repo);
        if (rc) {
            fprintf(stderr, "render failed: %s\n", repolib_strerror(rc));
        }
    } else if (!strcmp(argv[1], "mload")) {
        char *data;
        size_t size;
        repolib_repository_t *repo = NULL;
        if (read_all(argv[3], &data, &size) != 0) {
            return 1;
        }
        rc = repolib_repository_mload(parser, data, size, &repo);
        if (rc == 0) {
            size_t sz;
            char *d;
            repolib_package_record_t *rec = NULL;
            repolib_registry_render(parser, repo, NULL, &sz, &d);
            fwrite(d, 1, sz, stdout);
            repolib_render_free(d);
            if (repolib_repository_record_find(repo, "hello", &rec) == 0 && rec && rec->head) {
                print_pkg(rec->head->package);
            }
        } else {
            fprintf(stderr, "mload failed: %s\n", repolib_strerror(rc));
        }
        repolib_repository_destroy(repo);
        free(data);
    } else if (!strcmp(argv[1], "build")) {
        package_t p = packlib_package_create(parser);
        packlib_stat_t st;
        const char *script = "#!/bin/sh\necho built-by-repoctl\n";
        package_t back;

        p.name = strdup("built");
        packlib_meta_ver_parse("2:0.9-4", &p.version);
        p.arch = PACKAGE_ARCH_X86_64;
        p.summary = strdup("Package built from the packlib model");
        p.license = strdup("MIT");
        packlib_package_attr_set(&p, "url", "https://example.invalid/built");
        packlib_package_attr_set(&p, "build.time", "1700000000");
        packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "glibc", ">= 2.38",
                                     PACKAGE_ARCH_UNKNOWN, 0);
        memset(&st, 0, sizeof(st));
        st.type = PACKLIB_CONTENT_TYPE_DIR;
        st.mode = 0755;
        packlib_package_content_import(&p, "/usr/bin", &st, NULL, 0);
        st.type = PACKLIB_CONTENT_TYPE_FILE;
        st.mode = 0755;
        st.mtime = 1700000000;
        packlib_package_content_import(&p, "/usr/bin/built", &st, script, strlen(script));
        st.type = PACKLIB_CONTENT_TYPE_SYMLINK;
        st.mode = 0777;
        st.symlink_target = "built";
        packlib_package_content_import(&p, "/usr/bin/built-link", &st, NULL, 0);
        rc = packlib_package_fflush(parser, &p, argv[3]);
        packlib_package_destroy(&p);
        if (rc) {
            fprintf(stderr, "build failed: %s\n", packlib_strerror(rc));
            return 1;
        }
        back = packlib_package_fload(parser, argv[3]);
        print_pkg(&back);
        rc = back.name && !strcmp(back.name, "built") ? 0 : 1;
        packlib_package_destroy(&back);
    } else if (!strcmp(argv[1], "memory")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        size_t sz = 0;
        char *d = NULL;
        rc = packlib_package_mflush(parser, &p, &sz, &d);
        if (rc == 0) {
            package_t q = packlib_package_mload(parser, d);
            printf("mem.name=%s mem.size=%zu same=%d\n", q.name ? q.name : "", sz,
                   q.name && p.name && !strcmp(q.name, p.name) &&
                   !strcmp(packlib_package_attr_get(&q, "file.sha256"),
                           packlib_package_attr_get(&p, "file.sha256")));
            packlib_package_destroy(&q);
            packlib_package_mflush_free(d);
        }
        packlib_package_destroy(&p);
    } else {
        rc = 2;
    }
    packlib_module_unload(parser);
    return rc ? 1 : 0;
}
