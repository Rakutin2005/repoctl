/*
 * Test driver for the deb module. Everything goes through packlib/repolib
 * exactly like repoctld does: packlib_module_fload + library dispatchers.
 *
 *   deb_driver <libdeb.so> inspect <file.deb>
 *   deb_driver <libdeb.so> roundtrip <file.deb>
 *   deb_driver <libdeb.so> render <repo-dir> [key=value ...]
 *   deb_driver <libdeb.so> mload <Packages[.gz]>
 *   deb_driver <libdeb.so> index <repo-dir>
 *   deb_driver <libdeb.so> sync <repo-dir> [full] [key=value ...]
 *   deb_driver <libdeb.so> build <out.deb>
 *   deb_driver <libdeb.so> missing-symbol
 */
#define _GNU_SOURCE
#include "packlib.h"
#include "repolib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int dump_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    (void)size;
    (*(size_t *)ctx)++;
    if (getenv("DUMP_FILES")) {
        printf("file %d %s%s%s\n", (int)st->type, path,
               st->type == PACKLIB_CONTENT_TYPE_SYMLINK ? " -> " : "",
               st->type == PACKLIB_CONTENT_TYPE_SYMLINK ? st->symlink_target : "");
    }
    return 0;
}

static void dump(const package_t *p)
{
    size_t i;
    size_t files = 0;
    char *v = packlib_meta_ver_str(&p->version);

    printf("name=%s\n", p->name ? p->name : "");
    printf("epoch=%llu\nversion=%s\nrelease=%s\nevr=%s\n", p->version.epoch,
           p->version.version, p->version.release, v ? v : "");
    packlib_meta_ver_free(v);
    printf("arch=%s\nsummary=%s\n", packlib_arch_str(p->arch), p->summary ? p->summary : "");
    for (i = 0; i < p->ndeps; i++) {
        printf("rel %s %s [%s]%s%s\n", packlib_dep_kind_str(p->deps[i].kind), p->deps[i].name,
               p->deps[i].version_range,
               (p->deps[i].flags & PACKLIB_DEP_FLAG_PRE) ? " pre" : "",
               (p->deps[i].flags & PACKLIB_DEP_FLAG_ALTERNATIVE) ? " alt" : "");
    }
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k;
        const char *val;
        packlib_package_attr_at(p, i, &k, &val);
        if (strcmp(k, "deb.control") && strcmp(k, "description")) {
            printf("attr %s=%s\n", k, val);
        }
    }
    packlib_package_content_walk(p, dump_visit, &files);
    printf("files=%zu\n", files);
}

static int cmd_build(const package_parser_t *parser, const char *out)
{
    package_t p = packlib_package_create(parser);
    packlib_stat_t st;
    const char *script = "#!/bin/sh\necho built-by-repoctl\n";
    const char *conf = "key=value\n";
    int rc;

    p.name = strdup("repoctl-built");
    packlib_meta_ver_parse("1:2.0~rc1-3", &p.version);
    p.arch = PACKAGE_ARCH_GENERIC;
    free(p.summary);
    p.summary = strdup("package built from the packlib model");
    packlib_package_attr_set(&p, "description", "Long line one.\n\nSecond paragraph.");
    packlib_package_attr_set(&p, "maintainer", "CI <ci@example.invalid>");
    packlib_package_attr_set(&p, "section", "misc");
    packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "libc6", ">= 2.17", 0, 0);
    packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "bash", "", 0, 0);
    packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "dash", "", 0,
                                 PACKLIB_DEP_FLAG_ALTERNATIVE);
    packlib_package_relation_add(&p, PACKLIB_DEP_PROVIDES, "repoctl-virtual", "= 2.0", 0, 0);
    memset(&st, 0, sizeof(st));
    st.type = PACKLIB_CONTENT_TYPE_FILE;
    st.mode = 0755;
    packlib_package_content_import(&p, "/usr/bin/repoctl-built", &st, script, strlen(script));
    st.mode = 0644;
    packlib_package_content_import(&p, "/etc/repoctl-built.conf", &st, conf, strlen(conf));
    st.type = PACKLIB_CONTENT_TYPE_SYMLINK;
    st.mode = 0777;
    st.symlink_target = (char *)"repoctl-built";
    packlib_package_content_import(&p, "/usr/bin/rb", &st, NULL, 0);
    rc = packlib_package_fflush(parser, &p, out);
    printf("build rc=%d (%s)\n", rc, packlib_strerror(rc));
    packlib_package_destroy(&p);
    return rc == PACKLIB_OK ? 0 : 1;
}

int main(int argc, char **argv)
{
    package_parser_t *parser;
    int status = 0;

    if (argc < 3) {
        fprintf(stderr, "usage: %s <module.so> <command> [args]\n", argv[0]);
        return 2;
    }
    parser = packlib_module_fload(argv[1]);
    if (!parser) {
        fprintf(stderr, "cannot load module %s\n", argv[1]);
        return 2;
    }
    if (!strcmp(argv[2], "inspect") && argc >= 4) {
        package_t p = packlib_package_fload(parser, argv[3]);
        if (!p.name || !*p.name) {
            fprintf(stderr, "parse failed\n");
            status = 1;
        } else {
            printf("module=%s\n", packlib_module_name(parser));
            dump(&p);
        }
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[2], "roundtrip") && argc >= 4) {
        package_t p = packlib_package_fload(parser, argv[3]);
        size_t size = 0;
        char *data = NULL;
        int rc = packlib_package_mflush(parser, &p, &size, &data);
        package_t q = packlib_package_mload(parser, data);
        int ok = rc == PACKLIB_OK && q.name && p.name && !strcmp(q.name, p.name) &&
                 !packlib_meta_ver_cmp(&p.version, &q.version) &&
                 !strcmp(packlib_package_attr_get(&p, "file.sha256"),
                         packlib_package_attr_get(&q, "file.sha256")) &&
                 p.ndeps == q.ndeps;
        printf("roundtrip %s\n", ok ? "OK" : "FAIL");
        status = ok ? 0 : 1;
        packlib_package_mflush_free(data);
        packlib_package_destroy(&p);
        packlib_package_destroy(&q);
    } else if (!strcmp(argv[2], "render") && argc >= 4) {
        repolib_repository_t *repo = NULL;
        int rc = repolib_repository_fload(parser, argv[3], &repo);
        int i;
        if (rc == REPOLIB_OK) {
            for (i = 4; i < argc; i++) {
                char *eq = strchr(argv[i], '=');
                if (eq) {
                    *eq = '\0';
                    repolib_repository_attr_set(repo, argv[i], eq + 1);
                }
            }
            rc = repolib_repository_fflush(parser, repo, argv[3]);
        }
        if (rc == REPOLIB_OK) {
            repolib_dependency_graph_t *g = NULL;
            repolib_summary_t *s = NULL;
            size_t size = 0;
            char *out = NULL;
            repolib_graph_build(repo, &g);
            repolib_summary_build(repo, g, &s);
            if (repolib_summary_render(parser, s, NULL, &size, &out) == REPOLIB_OK) {
                fputs(out, stdout);
                repolib_render_free(out);
            }
            if (repolib_graph_render(parser, g, "text", &size, &out) == REPOLIB_OK) {
                fputs(out, stdout);
                repolib_render_free(out);
            }
            if (repolib_registry_render(parser, repo, NULL, &size, &out) == REPOLIB_OK) {
                fputs(out, stdout);
                repolib_render_free(out);
            }
            repolib_summary_destroy(s);
            repolib_graph_destroy(g);
        }
        printf("render rc=%d (%s)\n", rc, repolib_strerror(rc));
        status = rc == REPOLIB_OK ? 0 : 1;
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "mload") && argc >= 4) {
        FILE *f = fopen(argv[3], "rb");
        char *buf = NULL;
        size_t len = 0;
        repolib_repository_t *repo = NULL;
        int rc;
        if (!f) {
            return 2;
        }
        {
            size_t cap = 0;
            size_t n;
            do {
                if (len + 65536 > cap) {
                    cap = cap ? cap * 2 : 131072;
                    buf = realloc(buf, cap);
                }
                n = fread(buf + len, 1, cap - len, f);
                len += n;
            } while (n);
        }
        fclose(f);
        rc = repolib_repository_mload(parser, buf, len, &repo);
        if (rc == REPOLIB_OK) {
            size_t size = 0;
            char *out = NULL;
            repolib_registry_render(parser, repo, NULL, &size, &out);
            fputs(out ? out : "", stdout);
            repolib_render_free(out);
        }
        printf("mload rc=%d (%s)\n", rc, repolib_strerror(rc));
        status = rc == REPOLIB_OK ? 0 : 1;
        free(buf);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "index") && argc >= 4) {
        repolib_repository_t *repo = NULL;
        repolib_package_record_t **recs = NULL;
        size_t n = 0;
        size_t i;
        int rc = repolib_repository_index(parser, argv[3], &repo);
        if (rc == REPOLIB_OK) {
            rc = repolib_repository_records(repo, &recs, &n);
        }
        for (i = 0; rc == REPOLIB_OK && i < n; i++) {
            const repolib_version_node_t *v;
            for (v = recs[i]->head; v; v = v->next) {
                const package_t *p = v->package;
                size_t k;
                printf("pkg %s %s loc=%s size=%s deps=%zu seg=", p->name, v->key,
                       packlib_package_attr_get(p, "location"),
                       packlib_package_attr_get(p, "file.size"), p->ndeps);
                for (k = 0; k < packlib_package_attr_count(p, "segment"); k++) {
                    printf("%s%s", k ? ";" : "", packlib_package_attr_nth(p, "segment", k));
                }
                printf("\n");
            }
        }
        repolib_repository_records_free(recs);
        printf("index rc=%d (%s)\n", rc, repolib_strerror(rc));
        status = rc == REPOLIB_OK ? 0 : 1;
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "sync") && argc >= 4) {
        repolib_repository_t *repo = NULL;
        repolib_sync_stats_t st;
        repolib_bundle_t *bundle = NULL;
        char *data = NULL;
        size_t size = 0;
        size_t written = 0;
        int full = argc >= 5 && !strcmp(argv[4], "full");
        int rc = repolib_repository_sync(parser, argv[3], full ? REPOLIB_SYNC_FULL : 0, &repo,
                                         &st);
        int i;
        for (i = 4; rc == REPOLIB_OK && i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            if (eq) {
                *eq = '\0';
                repolib_repository_attr_set(repo, argv[i], eq + 1);
                *eq = '=';
            }
        }
        if (rc == REPOLIB_OK && full) {
            rc = repolib_repository_attr_set(repo, "render.base", "");
        }
        if (rc == REPOLIB_OK) {
            rc = repolib_repository_render(parser, repo, NULL, &size, &data);
        }
        if (rc == REPOLIB_OK) {
            rc = repolib_bundle_mload(data, size, &bundle);
        }
        if (rc == REPOLIB_OK) {
            rc = repolib_bundle_fflush(bundle, argv[3], 0, &written);
        }
        printf("files=%zu indexed=%zu parsed=%zu stale=%zu invalid=%zu has_index=%d "
               "changed=%d written=%zu\n", st.files, st.indexed, st.parsed, st.stale,
               st.invalid, st.has_index, st.changed, written);
        printf("sync rc=%d (%s)\n", rc, repolib_strerror(rc));
        status = rc == REPOLIB_OK ? 0 : 1;
        repolib_bundle_destroy(bundle);
        repolib_render_free(data);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[2], "build") && argc >= 4) {
        status = cmd_build(parser, argv[3]);
    } else {
        fprintf(stderr, "unknown command\n");
        status = 2;
    }
    packlib_module_unload(parser);
    return status;
}
