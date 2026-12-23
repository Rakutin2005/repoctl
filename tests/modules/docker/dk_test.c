/*
 * Test driver for the docker module. Everything goes through the public
 * packlib/repolib entry points, which dispatch into the loaded module.
 *
 *   dk_test <module.so> inspect <image.tar>
 *   dk_test <module.so> render  <repo_dir> [name=alias ...]
 *   dk_test <module.so> build   <out.tar> <name> <tag> <file-in-image> <content>
 *   dk_test <module.so> mload   <index.json>
 *   dk_test <module.so> memory  <image.tar>
 *   dk_test <module.so> import  <repo_dir> <image.tar> [force]   (layer storage)
 *   dk_test <module.so> sync    <repo_dir>   index + pool sync + incremental render
 *   dk_test <module.so> index   <repo_dir>   what the rendered v2/ tree describes
 *   dk_test <module.so> export  <manifest.json> <out.tar>
 */
#define _GNU_SOURCE
#include "packlib.h"
#include "repolib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *what, int rc)
{
    fprintf(stderr, "FAIL: %s (%d)\n", what, rc);
    return 1;
}

static void print_package(const package_t *p)
{
    size_t i;
    char *v = packlib_meta_ver_str(&p->version);

    printf("name=%s\nversion=%s\ntag=%s\narch=%s\nsummary=%s\n", p->name ? p->name : "",
           v ? v : "", p->version.version ? p->version.version : "",
           packlib_arch_str(p->arch), p->summary ? p->summary : "");
    packlib_meta_ver_free(v);
    for (i = 0; i < p->ndeps; i++) {
        printf("rel.%s=%s %s\n", packlib_dep_kind_str(p->deps[i].kind), p->deps[i].name,
               p->deps[i].version_range);
    }
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k;
        const char *val;
        packlib_package_attr_at(p, i, &k, &val);
        if (!strcmp(k, "docker.manifest")) {
            printf("attr.%s=<%zu bytes>\n", k, strlen(val));
        } else {
            printf("attr.%s=%s\n", k, val);
        }
    }
    printf("content.nodes=%zu\n", packlib_package_content_count(p));
}

static int read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
        if (f) {
            fclose(f);
        }
        return -1;
    }
    *data = malloc((size_t)n + 1);
    if (!*data || fread(*data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    (*data)[n] = '\0';
    *size = (size_t)n;
    fclose(f);
    return 0;
}

/* aliases -> attr "alias" on the aliased version (what repoctld does) */
static int alias_visit(void *ctx, const char *name, const char *alias, const char *version)
{
    repolib_package_record_t *rec = NULL;
    const repolib_version_node_t *v;

    if (repolib_repository_record_find((repolib_repository_t *)ctx, name, &rec) != REPOLIB_OK ||
        !rec) {
        return 0;
    }
    for (v = rec->head; v; v = v->next) {
        const char *key = v->package->version.version;
        if (key && !strcmp(key, version)) { /* docker: tag = version, no release */
            size_t k;
            int have = 0;
            for (k = 0; packlib_package_attr_nth(v->package, "alias", k); k++) {
                have |= !strcmp(packlib_package_attr_nth(v->package, "alias", k), alias);
            }
            if (!have) {
                packlib_package_attr_add((package_t *)v->package, "alias", alias);
            }
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    package_parser_t *parser;
    int rc = 0;

    if (argc < 4) {
        fprintf(stderr, "usage: dk_test <module.so> <mode> <args...>\n");
        return 2;
    }
    parser = packlib_module_fload(argv[1]);
    if (!parser) {
        return fail("packlib_module_fload", -1);
    }
    if (strcmp(packlib_module_name(parser), "docker")) {
        return fail("module name", -1);
    }

    if (!strcmp(argv[2], "inspect")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        if (!p.name || !*p.name) {
            rc = fail("fload", -1);
        } else {
            print_package(&p);
        }
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[2], "memory")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        size_t size = 0;
        char *data = NULL;
        package_t q;
        int r = packlib_package_mflush(parser, &p, &size, &data);
        if (r != PACKLIB_OK) {
            rc = fail("mflush", r);
        } else {
            q = packlib_package_mload(parser, data);
            if (!q.name || strcmp(q.name, p.name) ||
                strcmp(packlib_package_attr_get(&q, "docker.manifest.digest"),
                       packlib_package_attr_get(&p, "docker.manifest.digest"))) {
                rc = fail("mload roundtrip", -1);
            } else {
                printf("memory roundtrip ok (%zu bytes)\n", size);
            }
            packlib_package_destroy(&q);
            packlib_package_mflush_free(data);
        }
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[2], "render")) {
        repolib_repository_t *repo = NULL;
        repolib_bundle_t *bundle = NULL;
        repolib_dependency_graph_t *graph = NULL;
        repolib_summary_t *summary = NULL;
        size_t size = 0;
        size_t written = 0;
        char *data = NULL;
        int i;
        int r = repolib_repository_fload(parser, argv[3], &repo);

        if (r != REPOLIB_OK) {
            return fail("repolib_repository_fload", r);
        }
        /* aliases as repoctld would pass them */
        for (i = 4; i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            repolib_package_record_t *rec = NULL;
            if (!eq) {
                continue;
            }
            *eq = '\0';
            if (repolib_repository_record_find(repo, argv[i], &rec) == REPOLIB_OK && rec &&
                rec->head) {
                packlib_package_attr_add((package_t *)rec->head->package, "alias", eq + 1);
            }
        }
        r = repolib_repository_render(parser, repo, NULL, &size, &data);
        if (r != REPOLIB_OK) {
            return fail("repolib_repository_render", r);
        }
        r = repolib_bundle_mload(data, size, &bundle);
        if (r != REPOLIB_OK) {
            return fail("repolib_bundle_mload", r);
        }
        r = repolib_bundle_fflush(bundle, argv[3], 0, &written);
        if (r != REPOLIB_OK) {
            return fail("repolib_bundle_fflush", r);
        }
        printf("bundle entries=%zu written=%zu\n", repolib_bundle_count(bundle), written);
        repolib_bundle_destroy(bundle);
        repolib_render_free(data);

        r = repolib_registry_render(parser, repo, NULL, &size, &data);
        if (r == REPOLIB_OK) {
            fputs(data, stdout);
            repolib_render_free(data);
        }
        if (repolib_graph_build(repo, &graph) == REPOLIB_OK &&
            repolib_graph_render(parser, graph, "text", &size, &data) == REPOLIB_OK) {
            printf("graph:\n%s", data);
            repolib_render_free(data);
        }
        if (graph && repolib_summary_build(repo, graph, &summary) == REPOLIB_OK &&
            repolib_summary_render(parser, summary, NULL, &size, &data) == REPOLIB_OK) {
            fputs(data, stdout);
            repolib_render_free(data);
        }
        repolib_summary_destroy(summary);
        repolib_graph_destroy(graph);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "build") && argc >= 8) {
        package_t p = packlib_package_create(parser);
        package_metadata_t meta;
        packlib_stat_t st;
        package_t back;
        int r;

        memset(&meta, 0, sizeof(meta));
        meta.name = argv[4];
        meta.version.version = argv[5];
        meta.version.release = "";
        meta.arch = PACKAGE_ARCH_X86_64;
        meta.summary = "built by repoctl test";
        meta.license = "MIT";
        meta.vendor = "repoctl";
        packlib_package_meta_set(&p, &meta);
        memset(&st, 0, sizeof(st));
        st.type = PACKLIB_CONTENT_TYPE_FILE;
        st.mode = 0644;
        r = packlib_package_content_import(&p, argv[6], &st, argv[7], strlen(argv[7]));
        if (r != PACKLIB_OK) {
            return fail("content_import", r);
        }
        r = packlib_package_fflush(parser, &p, argv[3]);
        if (r != PACKLIB_OK) {
            return fail("fflush(build)", r);
        }
        back = packlib_package_fload(parser, argv[3]);
        if (!back.name || strcmp(back.name, argv[4]) || strcmp(back.version.version, argv[5])) {
            rc = fail("reload built image", -1);
        } else {
            printf("built %s:%s digest %s\n", back.name, back.version.version,
                   packlib_package_attr_get(&back, "docker.manifest.digest"));
        }
        packlib_package_destroy(&back);
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[2], "mload")) {
        char *data = NULL;
        size_t size = 0;
        repolib_repository_t *repo = NULL;
        int r;

        if (read_file(argv[3], &data, &size)) {
            return fail("read", -1);
        }
        r = repolib_repository_mload(parser, data, size, &repo);
        free(data);
        if (r != REPOLIB_OK) {
            return fail("repolib_repository_mload", r);
        }
        r = repolib_registry_render(parser, repo, NULL, &size, &data);
        if (r == REPOLIB_OK) {
            fputs(data, stdout);
            repolib_render_free(data);
        }
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "import") && argc >= 5) {
        package_t p = packlib_package_fload(parser, argv[4]);
        char *ver = NULL;
        char *loc = NULL;
        int r;

        if (!p.name || !*p.name) {
            return fail("fload upload", -1);
        }
        /* repoctld version key: version[-release] */
        if (asprintf(&ver, "%s%s%s", p.version.version,
                     p.version.release && *p.version.release ? "-" : "",
                     p.version.release ? p.version.release : "") < 0) {
            return fail("asprintf", -1);
        }
        r = repolib_repository_import(parser, argv[3], argv[4], &p, ver,
                                      argc > 5 && !strcmp(argv[5], "force")
                                          ? REPOLIB_IMPORT_FORCE : REPOLIB_IMPORT_NONE,
                                      &loc);
        if (r != REPOLIB_OK) {
            rc = fail("repolib_repository_import", r);
        } else {
            printf("imported %s %s -> %s\n", p.name, ver, loc);
        }
        repolib_string_free(loc);
        free(ver);
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[2], "sync")) {
        repolib_repository_t *repo = NULL;
        repolib_sync_stats_t st;
        repolib_bundle_t *bundle = NULL;
        size_t size = 0;
        size_t written = 0;
        char *data = NULL;
        int r = repolib_repository_sync(parser, argv[3], REPOLIB_SYNC_NONE, &repo, &st);

        if (r != REPOLIB_OK) {
            return fail("repolib_repository_sync", r);
        }
        /* aliases as repoctld passes them: attr "alias" from pool symlinks */
        r = repolib_storage_aliases(argv[3], alias_visit, repo);
        r = repolib_repository_render(parser, repo, NULL, &size, &data);
        if (r == REPOLIB_OK) {
            r = repolib_bundle_mload(data, size, &bundle);
        }
        if (r == REPOLIB_OK) {
            r = repolib_bundle_fflush(bundle, argv[3], 0, &written);
        }
        if (r != REPOLIB_OK) {
            rc = fail("sync render", r);
        } else {
            printf("sync files=%zu indexed=%zu parsed=%zu stale=%zu changed=%d written=%zu\n",
                   st.files, st.indexed, st.parsed, st.stale, st.changed, written);
        }
        repolib_bundle_destroy(bundle);
        repolib_render_free(data);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "index")) {
        repolib_repository_t *repo = NULL;
        repolib_package_record_t **recs = NULL;
        size_t n = 0;
        size_t i;
        int r = repolib_repository_index(parser, argv[3], &repo);

        if (r != REPOLIB_OK) {
            return fail("repolib_repository_index", r);
        }
        repolib_repository_records(repo, &recs, &n);
        for (i = 0; i < n; i++) {
            const repolib_version_node_t *v;
            for (v = recs[i]->head; v; v = v->next) {
                size_t k;
                printf("%s %s %s %s size=%s", v->package->name, v->key,
                       packlib_arch_str(v->package->arch),
                       packlib_package_attr_get(v->package, "location"),
                       packlib_package_attr_get(v->package, "file.size"));
                for (k = 0; packlib_package_attr_nth(v->package, "alias", k); k++) {
                    printf(" alias=%s", packlib_package_attr_nth(v->package, "alias", k));
                }
                printf("\n");
            }
        }
        repolib_repository_records_free(recs);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "export") && argc >= 5) {
        package_t p = packlib_package_fload(parser, argv[3]);
        int r;

        if (!p.name || !*p.name) {
            return fail("fload manifest", -1);
        }
        r = packlib_package_fflush(parser, &p, argv[4]);
        if (r != PACKLIB_OK) {
            rc = fail("export", r);
        } else {
            printf("exported %s\n", argv[4]);
        }
        packlib_package_destroy(&p);
    } else {
        rc = fail("unknown mode", -1);
    }
    packlib_module_unload(parser);
    return rc;
}
