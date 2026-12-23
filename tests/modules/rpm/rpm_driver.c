/*
 * Test driver for the rpm module. Everything goes through the public
 * packlib/repolib entry points, i.e. through the explicitly loaded module.
 *
 *   rpm_driver info      <module.so> <file.rpm>
 *   rpm_driver render    <module.so> <repo-dir>
 *   rpm_driver mload     <module.so> <primary.xml[.gz]>
 *   rpm_driver build     <module.so> <out.rpm>
 *   rpm_driver roundtrip <module.so> <file.rpm>
 *   rpm_driver graph     <module.so> <repo-dir>
 *   rpm_driver index     <module.so> <repo-dir>
 *       repolib_repository_index: "name<TAB>location<TAB>size<TAB>segment;segment..."
 *   rpm_driver sync      <module.so> <repo-dir> [full]
 *       repolib_repository_sync + incremental render; $RPM_TAMPER_CMD (if set)
 *       runs between the sync and the render
 */
#define _GNU_SOURCE
#include "packlib.h"
#include "repolib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    (void)ctx;
    (void)size;
    if (st->type == PACKLIB_CONTENT_TYPE_DIR && (st->mode & S_IFMT) != S_IFDIR) {
        return 0;
    }
    printf("file=%s\n", path);
    return 0;
}

static void print_pkg(const package_t *p)
{
    size_t i;
    const char *a;

    printf("name=%s\nepoch=%llu\nversion=%s\nrelease=%s\n", p->name, p->version.epoch,
           p->version.version, p->version.release);
    a = packlib_package_attr_get(p, "rpm.arch");
    printf("arch=%s\nsummary=%s\nlicense=%s\nvendor=%s\n", a ? a : "", p->summary,
           p->license, p->vendor);
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k;
        const char *v;
        packlib_package_attr_at(p, i, &k, &v);
        if (!strcmp(k, "rpm.changelog")) {
            printf("attr.%s=%.*s\n", k, (int)strcspn(v, "\n"), v);
        } else if (strcmp(k, "file.source") && strcmp(k, "file.mtime")) {
            printf("attr.%s=%s\n", k, v);
        }
    }
    for (i = 0; i < p->ndeps; i++) {
        const package_dependency_t *d = &p->deps[i];
        printf("%s=%s%s%s%s\n", packlib_dep_kind_str(d->kind), d->name,
               *d->version_range ? " " : "", d->version_range,
               (d->flags & PACKLIB_DEP_FLAG_PRE) ? " [pre]" : "");
    }
    packlib_package_content_walk(p, visit, NULL);
}

static int import(package_t *p, const char *path, packlib_content_type_t t, unsigned mode,
                  const char *data, const char *target)
{
    packlib_stat_t st;

    memset(&st, 0, sizeof(st));
    st.type = t;
    st.mode = mode;
    st.mtime = 1700000000;
    st.symlink_target = (char *)target;
    return packlib_package_content_import(p, path, &st, data, data ? strlen(data) : 0);
}

int main(int argc, char **argv)
{
    package_parser_t *parser;
    int rc = 0;

    if (argc < 4) {
        fprintf(stderr, "usage: %s <cmd> <module.so> <arg>\n", argv[0]);
        return 2;
    }
    parser = packlib_module_fload(argv[2]);
    if (!parser) {
        fprintf(stderr, "cannot load module %s\n", argv[2]);
        return 1;
    }
    if (strcmp(packlib_module_name(parser), "rpm")) {
        fprintf(stderr, "unexpected module name\n");
        return 1;
    }

    if (!strcmp(argv[1], "info")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        if (!p.name || !*p.name) {
            fprintf(stderr, "parse failed\n");
            rc = 1;
        } else {
            print_pkg(&p);
        }
        packlib_package_destroy(&p);
    } else if (!strcmp(argv[1], "render") || !strcmp(argv[1], "graph")) {
        repolib_repository_t *repo = NULL;
        rc = repolib_repository_fload(parser, argv[3], &repo);
        if (rc == REPOLIB_OK && !strcmp(argv[1], "render")) {
            rc = repolib_repository_fflush(parser, repo, argv[3]);
            printf("render rc=%d\n", rc);
        } else if (rc == REPOLIB_OK) {
            repolib_dependency_graph_t *g = NULL;
            repolib_summary_t *s = NULL;
            size_t size;
            char *data = NULL;

            repolib_graph_build(repo, &g);
            repolib_summary_build(repo, g, &s);
            if (repolib_graph_render(parser, g, "text", &size, &data) == REPOLIB_OK) {
                fputs(data, stdout);
                repolib_render_free(data);
            }
            if (repolib_summary_render(parser, s, NULL, &size, &data) == REPOLIB_OK) {
                fputs(data, stdout);
                repolib_render_free(data);
            }
            if (repolib_registry_render(parser, repo, NULL, &size, &data) == REPOLIB_OK) {
                fputs(data, stdout);
                repolib_render_free(data);
            }
            repolib_summary_destroy(s);
            repolib_graph_destroy(g);
        }
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[1], "mload")) {
        FILE *f = fopen(argv[3], "rb");
        char *buf = NULL;
        size_t len = 0;
        size_t cap = 0;
        size_t n;
        repolib_repository_t *repo = NULL;

        if (!f) {
            return 1;
        }
        do {
            if (len + 65536 > cap) {
                cap = cap ? cap * 2 : 1 << 20;
                buf = realloc(buf, cap);
            }
            n = fread(buf + len, 1, cap - len, f);
            len += n;
        } while (n);
        fclose(f);
        rc = repolib_repository_mload(parser, buf, len, &repo);
        if (rc == REPOLIB_OK) {
            size_t size;
            char *data = NULL;
            repolib_registry_render(parser, repo, NULL, &size, &data);
            fputs(data, stdout);
            repolib_render_free(data);
            /* re-render from the parsed index must reproduce identical primary */
            if (repolib_repository_render(parser, repo, NULL, &size, &data) == REPOLIB_OK) {
                printf("rerender bytes=%zu\n", size);
                repolib_render_free(data);
            }
        }
        free(buf);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[1], "build")) {
        package_t p = packlib_package_create(parser);
        p.name = strdup("built");
        packlib_meta_ver_parse("3:2.5-7", &p.version);
        p.arch = PACKAGE_ARCH_X86_64;
        free(p.summary);
        p.summary = strdup("Package built by packlib");
        free(p.license);
        p.license = strdup("MIT");
        packlib_package_attr_set(&p, "rpm.arch", "x86_64");
        packlib_package_attr_set(&p, "description", "Built from the packlib model.");
        packlib_package_attr_set(&p, "build.time", "1700000000");
        packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "beta", ">= 0.9",
                                     PACKAGE_ARCH_UNKNOWN, 0);
        packlib_package_relation_add(&p, PACKLIB_DEP_REQUIRES, "/bin/sh", "",
                                     PACKAGE_ARCH_UNKNOWN, PACKLIB_DEP_FLAG_PRE);
        packlib_package_relation_add(&p, PACKLIB_DEP_PROVIDES, "built-api", "= 2",
                                     PACKAGE_ARCH_UNKNOWN, 0);
        import(&p, "/usr/bin/built", PACKLIB_CONTENT_TYPE_FILE, S_IFREG | 0755,
               "#!/bin/sh\necho built\n", NULL);
        import(&p, "/etc/built.conf", PACKLIB_CONTENT_TYPE_FILE, S_IFREG | 0644,
               "key=value\n", NULL);
        import(&p, "/usr/share/built", PACKLIB_CONTENT_TYPE_DIR, S_IFDIR | 0755, NULL, NULL);
        import(&p, "/usr/share/built/data.txt", PACKLIB_CONTENT_TYPE_FILE, S_IFREG | 0644,
               "abc", NULL);
        import(&p, "/usr/bin/built-link", PACKLIB_CONTENT_TYPE_SYMLINK, S_IFLNK | 0777, NULL,
               "built");
        rc = packlib_package_fflush(parser, &p, argv[3]);
        printf("build rc=%d (%s)\n", rc, packlib_strerror(rc));
        packlib_package_destroy(&p);
        if (rc == PACKLIB_OK) {
            p = packlib_package_fload(parser, argv[3]);
            print_pkg(&p);
            packlib_package_destroy(&p);
        }
    } else if (!strcmp(argv[1], "index")) {
        repolib_repository_t *repo = NULL;
        repolib_package_record_t **records = NULL;
        size_t count = 0;
        size_t i;

        rc = repolib_repository_index(parser, argv[3], &repo);
        if (rc == REPOLIB_OK) {
            rc = repolib_repository_records(repo, &records, &count);
        }
        for (i = 0; rc == REPOLIB_OK && i < count; i++) {
            const repolib_version_node_t *v;
            for (v = records[i]->head; v; v = v->next) {
                const package_t *p = v->package;
                size_t k;
                size_t n = packlib_package_attr_count(p, "segment");
                printf("%s\t%s\t%s\t", p->name, packlib_package_attr_get(p, "location"),
                       packlib_package_attr_get(p, "file.size"));
                for (k = 0; k < n; k++) {
                    printf("%s%s", k ? ";" : "", packlib_package_attr_nth(p, "segment", k));
                }
                printf("\n");
            }
        }
        if (rc != REPOLIB_OK) {
            printf("index rc=%d\n", rc);
        }
        repolib_repository_records_free(records);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[1], "sync")) {
        repolib_repository_t *repo = NULL;
        repolib_sync_stats_t st;
        repolib_bundle_t *bundle = NULL;
        char *data = NULL;
        size_t size = 0;
        size_t written = 0;
        int full = argc > 4 && !strcmp(argv[4], "full");

        rc = repolib_repository_sync(parser, argv[3], full ? REPOLIB_SYNC_FULL : 0, &repo, &st);
        if (rc == REPOLIB_OK && full) {
            rc = repolib_repository_attr_set(repo, "render.base", "");
        }
        /* extra "key=value" arguments become repository attributes (groups) */
        for (int i = 4; rc == REPOLIB_OK && i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            if (eq) {
                *eq = '\0';
                rc = repolib_repository_attr_set(repo, argv[i], eq + 1);
            }
        }
        if (rc == REPOLIB_OK && getenv("RPM_TAMPER_CMD")) {
            rc = system(getenv("RPM_TAMPER_CMD")) == 0 ? REPOLIB_OK : REPOLIB_ERR_IO;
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
        printf("sync files=%zu indexed=%zu parsed=%zu stale=%zu invalid=%zu has_index=%d "
               "changed=%d written=%zu rc=%d\n", st.files, st.indexed, st.parsed, st.stale,
               st.invalid, st.has_index, st.changed, written, rc);
        repolib_bundle_destroy(bundle);
        repolib_render_free(data);
        repolib_repository_destroy(repo);
    } else if (!strcmp(argv[1], "roundtrip")) {
        package_t p = packlib_package_fload(parser, argv[3]);
        size_t size = 0;
        char *data = NULL;
        package_t q;

        rc = packlib_package_mflush(parser, &p, &size, &data);
        if (rc == PACKLIB_OK) {
            q = packlib_package_mload(parser, data);
            printf("mload name=%s sha=%s same=%d\n", q.name,
                   packlib_package_attr_get(&q, "file.sha256"),
                   !strcmp(packlib_package_attr_get(&q, "file.sha256"),
                           packlib_package_attr_get(&p, "file.sha256")));
            packlib_package_destroy(&q);
            packlib_package_mflush_free(data);
        }
        packlib_package_destroy(&p);
    } else {
        fprintf(stderr, "unknown command\n");
        rc = 2;
    }
    packlib_module_unload(parser);
    return rc ? 1 : 0;
}
