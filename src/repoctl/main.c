#define _GNU_SOURCE
/*
 * repoctl -- CLI client for repoctld and local package utility.
 *
 * Remote commands talk to the repoctld UNIX socket. Local commands
 * (inspect, index, render-local, build, modules) load the format modules
 * listed in the configuration and never touch the socket.
 */

#include "packlib.h"
#include "repolib.h"
#include "rc_conf.h"
#include "rc_proto.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define REPOCTL_VERSION "1.8.1"

typedef struct cli_module {
    char *name;
    char *path;
} cli_module_t;

typedef struct cli {
    const char *config_path;
    char *socket;
    cli_module_t *modules;
    size_t nmodules;
    int raw;
    int quiet;
} cli_t;

/* ------------------------------------------------------------------ */
/* configuration                                                       */
/* ------------------------------------------------------------------ */

static int cli_load_config(cli_t *c, int required)
{
    rc_conf_node_t *root = NULL;
    char *error = NULL;
    const rc_conf_node_t *mods;
    const rc_conf_node_t *daemon;
    const rc_conf_node_t *client;
    size_t i;

    if (rc_conf_load(c->config_path, &root, &error) != 0) {
        if (required || (error && !strstr(error, "No such file"))) {
            fprintf(stderr, "repoctl: %s\n", error ? error : c->config_path);
            free(error);
            return -1;
        }
        free(error);
        return 0;
    }
    daemon = rc_conf_child(root, "daemon");
    client = rc_conf_child(root, "client");
    if (!c->socket) {
        const char *s = rc_conf_value(client, "socket", rc_conf_value(daemon, "socket", NULL));
        if (s) {
            c->socket = strdup(s);
        }
    }
    mods = rc_conf_child(root, "modules");
    for (i = 0; mods && i < mods->nchildren; i++) {
        const rc_conf_node_t *m = mods->children[i];
        cli_module_t *grown;

        if (m->nargs != 1) {
            continue;
        }
        grown = (cli_module_t *)realloc(c->modules, (c->nmodules + 1) * sizeof(*grown));
        if (!grown) {
            break;
        }
        c->modules = grown;
        grown[c->nmodules].name = strdup(m->name);
        grown[c->nmodules].path = strdup(m->args[0]);
        c->nmodules++;
    }
    rc_conf_free(root);
    return 0;
}

static package_parser_t *cli_module(cli_t *c, const char *name)
{
    size_t i;

    for (i = 0; i < c->nmodules; i++) {
        if (!strcmp(c->modules[i].name, name)) {
            package_parser_t *p = packlib_module_fload(c->modules[i].path);
            if (!p) {
                fprintf(stderr, "repoctl: cannot load module %s (%s)\n", name,
                        c->modules[i].path);
            }
            return p;
        }
    }
    /* allow a direct path to a module */
    if (strchr(name, '/')) {
        package_parser_t *p = packlib_module_fload(name);
        if (!p) {
            fprintf(stderr, "repoctl: cannot load module %s\n", name);
        }
        return p;
    }
    fprintf(stderr, "repoctl: unknown format \"%s\" (not in the modules block of %s)\n", name,
            c->config_path);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* output formatting                                                   */
/* ------------------------------------------------------------------ */

typedef struct cli_table {
    char **lines;
    size_t n;
} cli_table_t;

static void cli_print_table(char **lines, size_t n, int header)
{
    size_t widths[32];
    size_t ncols = 0;
    size_t i;

    memset(widths, 0, sizeof(widths));
    for (i = 0; i < n; i++) {
        const char *p = lines[i] + (lines[i][0] == '#' ? 1 : 0);
        size_t col = 0;
        size_t w = 0;

        for (;; p++) {
            if (*p == '\t' || !*p) {
                if (col < 32 && w > widths[col]) {
                    widths[col] = w;
                }
                col++;
                w = 0;
                if (!*p) {
                    break;
                }
            } else {
                w++;
            }
        }
        if (col > ncols) {
            ncols = col;
        }
    }
    for (i = 0; i < n; i++) {
        int is_header = lines[i][0] == '#';
        const char *p = lines[i] + (is_header ? 1 : 0);
        size_t col = 0;
        size_t w = 0;

        if (is_header && !header) {
            continue;
        }
        for (;; p++) {
            if (*p == '\t' || !*p) {
                if (!*p) {
                    break;
                }
                if (col < 32 && col + 1 < ncols) {
                    while (w < widths[col] + 2) {
                        putchar(' ');
                        w++;
                    }
                } else {
                    putchar(' ');
                }
                col++;
                w = 0;
            } else {
                putchar(is_header ? (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p) : *p);
                w++;
            }
        }
        putchar('\n');
    }
}

/* Print a repoctld response; returns the process exit code. */
static int cli_print_response(cli_t *c, int fd)
{
    char *line = NULL;
    char **body = NULL;
    size_t nbody = 0;
    int r;
    int rc = 0;
    int tabular = 0;
    size_t i;

    r = rc_read_line(fd, &line, RC_PROTO_MAX_LINE);
    if (r <= 0) {
        fprintf(stderr, "repoctl: no response from repoctld\n");
        return 3;
    }
    if (!strncmp(line, "ERR ", 4)) {
        char *code = line + 4;
        char *msg = strchr(code, ' ');
        if (msg) {
            *msg++ = '\0';
        }
        fprintf(stderr, "repoctl: %s (%s)\n", msg ? msg : "error", code);
        rc = !strcmp(code, "ENOENT") ? 4 : !strcmp(code, "EPERM") ? 5 :
             !strcmp(code, "EEXIST") ? 6 : 1;
        free(line);
        return rc;
    }
    if (strncmp(line, "OK", 2)) {
        fprintf(stderr, "repoctl: unexpected response: %s\n", line);
        free(line);
        return 3;
    }
    if (c->raw) {
        printf("%s\n", line);
    }
    for (;;) {
        char *l = NULL;
        char **grown;

        r = rc_read_line(fd, &l, RC_PROTO_MAX_LINE);
        if (r <= 0) {
            break;
        }
        grown = (char **)realloc(body, (nbody + 1) * sizeof(*body));
        if (!grown) {
            free(l);
            break;
        }
        body = grown;
        body[nbody++] = l;
        if (nbody == 1 && l[0] == '#') {
            tabular = 1;
        }
    }
    if (c->quiet && !c->raw) {
        /* -q: exit status only */
    } else if (c->raw || !tabular) {
        for (i = 0; i < nbody; i++) {
            printf("%s\n", body[i]);
        }
        if (!nbody && !c->quiet && !c->raw && line[2] == ' ') {
            printf("%s\n", line + 3);
        }
    } else {
        int keyvalue = !strcmp(body[0], "#key\tvalue");
        cli_print_table(body, nbody, !keyvalue);
    }
    for (i = 0; i < nbody; i++) {
        free(body[i]);
    }
    free(body);
    free(line);
    return 0;
}

static int cli_connect(cli_t *c)
{
    const char *path = c->socket ? c->socket : "/run/repoctld.sock";
    int fd = rc_unix_connect(path);

    if (fd < 0) {
        fprintf(stderr, "repoctl: cannot connect to %s: %s\n", path, strerror(errno));
    }
    return fd;
}

static int cli_remote(cli_t *c, const char *verb, int argc, char **argv)
{
    const char **args = (const char **)calloc((size_t)argc + 1, sizeof(char *));
    char *req;
    int fd;
    int rc;
    int i;

    if (!args) {
        return 1;
    }
    args[0] = verb;
    for (i = 0; i < argc; i++) {
        args[i + 1] = argv[i];
    }
    req = rc_request_build((size_t)argc + 1, args);
    free(args);
    if (!req) {
        return 1;
    }
    fd = cli_connect(c);
    if (fd < 0) {
        free(req);
        return 3;
    }
    if (rc_write_all(fd, req, strlen(req)) != 0) {
        fprintf(stderr, "repoctl: cannot send request\n");
        free(req);
        close(fd);
        return 3;
    }
    free(req);
    shutdown(fd, SHUT_WR);
    rc = cli_print_response(c, fd);
    close(fd);
    return rc;
}

/*
 * Option words become protocol flags (--async -> async). "list <repo>"
 * lists packages -- one row per NAME with its version count; "list <repo>
 * <name>" or "list <repo> --files" lists versions/files.
 */
static int cli_remote_args(cli_t *c, const char *verb, int argc, char **argv)
{
    static const char *const flags[] = { "--async", "--full", "--force", "--purge", "--wait",
                                         "--move" };
    char **args = (char **)calloc((size_t)argc + 4, sizeof(char *));
    const char *pattern = NULL;
    const char *offset = NULL;
    const char *limit = NULL;
    const char *group = NULL;
    int files = 0;
    int n = 0;
    int i;
    int rc;
    size_t k;

    if (!args) {
        return 1;
    }
    for (i = 0; i < argc; i++) {
        int flag = 0;
        if (!strcmp(verb, "LIST") && i + 1 < argc &&
            (!strcmp(argv[i], "--pattern") || !strcmp(argv[i], "--offset") ||
             !strcmp(argv[i], "--limit") || !strcmp(argv[i], "--group"))) {
            if (!strcmp(argv[i], "--group")) {
                group = argv[i + 1];
            } else if (!strcmp(argv[i], "--pattern")) {
                pattern = argv[i + 1];
            } else if (!strcmp(argv[i], "--offset")) {
                offset = argv[i + 1];
            } else {
                limit = argv[i + 1];
            }
            i++;
            continue;
        }
        if (!strcmp(verb, "LIST") && !strcmp(argv[i], "--files")) {
            files = 1;
            continue;
        }
        for (k = 0; k < sizeof(flags) / sizeof(flags[0]); k++) {
            if (!strcmp(argv[i], flags[k])) {
                args[n++] = argv[i] + 2;
                flag = 1;
            }
        }
        if (!flag) {
            args[n++] = argv[i];
        }
    }
    if (!strcmp(verb, "LIST") && n == 1 && !files) {
        args[1] = (char *)(pattern ? pattern : "*");
        args[2] = (char *)(offset ? offset : "0");
        args[3] = (char *)(limit ? limit : "0");
        n = 4;
        if (group) {
            args[n++] = (char *)group;
        }
        rc = cli_remote(c, "NAMES", n, args);
    } else {
        rc = cli_remote(c, verb, n, args);
    }
    free(args);
    return rc;
}

static int cli_upload(cli_t *c, int argc, char **argv)
{
    struct stat st;
    int in;
    int fd;
    int rc;
    char *size = NULL;
    const char *args[6];
    size_t nargs = 4;
    int i;
    char *req;
    const char *base;

    if (argc < 2) {
        fprintf(stderr, "usage: repoctl upload <repo> <file> [--force] [--async]\n");
        return 2;
    }
    in = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (in < 0 || fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "repoctl: cannot read %s\n", argv[1]);
        if (in >= 0) {
            close(in);
        }
        return 1;
    }
    if (asprintf(&size, "%lld", (long long)st.st_size) < 0) {
        close(in);
        return 1;
    }
    base = strrchr(argv[1], '/');
    args[0] = "UPLOAD";
    args[1] = argv[0];
    args[2] = base ? base + 1 : argv[1];
    args[3] = size;
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--force") || !strcmp(argv[i], "force")) {
            args[nargs++] = "force";
        } else if (!strcmp(argv[i], "--async") || !strcmp(argv[i], "async")) {
            /* registration continues in the daemon; poll with `repoctl job <id>` */
            args[nargs++] = "async";
        } else {
            fprintf(stderr, "repoctl: unknown upload option %s\n", argv[i]);
            free(size);
            close(in);
            return 2;
        }
        if (nargs == 6) {
            break;
        }
    }
    req = rc_request_build(nargs, args);
    free(size);
    fd = req ? cli_connect(c) : -1;
    if (fd < 0) {
        free(req);
        close(in);
        return 3;
    }
    if (rc_write_all(fd, req, strlen(req)) != 0 ||
        rc_copy_fd(in, fd, (unsigned long long)st.st_size) != 0) {
        fprintf(stderr, "repoctl: upload failed while sending\n");
        /* the daemon may still have answered (e.g. ETOOBIG) */
    }
    free(req);
    close(in);
    shutdown(fd, SHUT_WR);
    rc = cli_print_response(c, fd);
    close(fd);
    return rc;
}

/* ------------------------------------------------------------------ */
/* local commands                                                      */
/* ------------------------------------------------------------------ */

static int cli_files_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    const char *type = st->type == PACKLIB_CONTENT_TYPE_DIR       ? "d"
                       : st->type == PACKLIB_CONTENT_TYPE_SYMLINK ? "l"
                                                                  : "-";
    (void)ctx;
    (void)size;
    printf("  %s %04o %s%s%s\n", type, st->mode & 07777, path,
           st->symlink_target ? " -> " : "", st->symlink_target ? st->symlink_target : "");
    return 0;
}

static void cli_print_package(const package_t *p, const char *format, int files)
{
    char *ver = NULL;
    size_t i;
    const char *vv = p->version.version ? p->version.version : "";
    const char *vr = p->version.release ? p->version.release : "";

    if (p->version.epoch) {
        if (asprintf(&ver, "%llu:%s%s%s", p->version.epoch, vv, *vr ? "-" : "", vr) < 0) {
            ver = NULL;
        }
    } else if (asprintf(&ver, "%s%s%s", vv, *vr ? "-" : "", vr) < 0) {
        ver = NULL;
    }

    printf("format:      %s\n", format);
    printf("name:        %s\n", p->name ? p->name : "");
    printf("version:     %s\n", ver ? ver : "");
    printf("arch:        %s\n", packlib_arch_str(p->arch));
    printf("summary:     %s\n", p->summary ? p->summary : "");
    printf("license:     %s\n", p->license ? p->license : "");
    printf("vendor:      %s\n", p->vendor ? p->vendor : "");
    printf("files:       %zu\n", packlib_package_content_count(p));
    free(ver);
    for (i = 0; i < p->ndeps; i++) {
        const package_dependency_t *d = &p->deps[i];
        printf("%-12s %s%s%s%s\n", packlib_dep_kind_str(d->kind), d->name,
               d->version_range && *d->version_range ? " " : "",
               d->version_range ? d->version_range : "",
               (d->flags & PACKLIB_DEP_FLAG_PRE) ? " (pre)" : "");
    }
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k = NULL;
        const char *v = NULL;
        packlib_package_attr_at(p, i, &k, &v);
        if (strchr(v, '\n')) {
            printf("attr %s:\n    %s\n", k, v);
        } else {
            printf("attr %s: %s\n", k, v);
        }
    }
    if (files) {
        printf("content:\n");
        packlib_package_content_walk(p, cli_files_visit, NULL);
    }
}

static int cli_inspect(cli_t *c, int argc, char **argv)
{
    const char *format = NULL;
    const char *file = NULL;
    int files = 0;
    int i;
    size_t k;

    for (i = 0; i < argc; i++) {
        if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--format")) && i + 1 < argc) {
            format = argv[++i];
        } else if (!strcmp(argv[i], "--files")) {
            files = 1;
        } else {
            file = argv[i];
        }
    }
    if (!file) {
        fprintf(stderr, "usage: repoctl inspect <file> [-f format] [--files]\n");
        return 2;
    }
    if (access(file, R_OK) != 0) {
        fprintf(stderr, "repoctl: cannot read %s: %s\n", file, strerror(errno));
        return 1;
    }
    for (k = 0; k < c->nmodules || (format && k == 0); k++) {
        const char *name = format ? format : c->modules[k].name;
        package_parser_t *parser = cli_module(c, name);
        package_t pkg;

        if (!parser) {
            if (format) {
                return 1;
            }
            continue;
        }
        pkg = packlib_package_fload(parser, file);
        if (pkg.name && *pkg.name) {
            cli_print_package(&pkg, name, files);
            packlib_package_destroy(&pkg);
            packlib_module_unload(parser);
            return 0;
        }
        packlib_package_destroy(&pkg);
        packlib_module_unload(parser);
        if (format) {
            break;
        }
    }
    fprintf(stderr, "repoctl: %s is not recognised by %s\n", file,
            format ? format : "any configured module");
    return 1;
}

static int cli_read_file(const char *path, char **data, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;

    if (!f) {
        return -1;
    }
    for (;;) {
        size_t n;
        if (len + 65536 > cap) {
            char *grown = (char *)realloc(buf, cap ? cap * 2 : 131072);
            if (!grown) {
                free(buf);
                fclose(f);
                return -1;
            }
            buf = grown;
            cap = cap ? cap * 2 : 131072;
        }
        n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (!n) {
            break;
        }
    }
    fclose(f);
    *data = buf;
    *size = len;
    return 0;
}

static int cli_index(cli_t *c, int argc, char **argv)
{
    package_parser_t *parser;
    repolib_repository_t *repo = NULL;
    char *data = NULL;
    size_t size = 0;
    char *out = NULL;
    size_t outsize = 0;
    int rc;

    if (argc < 2) {
        fprintf(stderr, "usage: repoctl index <format> <metadata-file>\n");
        return 2;
    }
    parser = cli_module(c, argv[0]);
    if (!parser) {
        return 1;
    }
    if (cli_read_file(argv[1], &data, &size) != 0) {
        fprintf(stderr, "repoctl: cannot read %s\n", argv[1]);
        packlib_module_unload(parser);
        return 1;
    }
    rc = repolib_repository_mload(parser, data, size, &repo);
    if (rc == REPOLIB_OK) {
        rc = repolib_registry_render(parser, repo, NULL, &outsize, &out);
    }
    if (rc != REPOLIB_OK) {
        fprintf(stderr, "repoctl: %s: %s\n", argv[1], repolib_strerror(rc));
    } else {
        fwrite(out, 1, outsize, stdout);
    }
    repolib_render_free(out);
    repolib_repository_destroy(repo);
    free(data);
    packlib_module_unload(parser);
    return rc == REPOLIB_OK ? 0 : 1;
}

/*
 * Incremental local render (same logic as repoctld): the register is rebuilt
 * from the rendered metadata, only new/changed package files are parsed and
 * unchanged fragments of the index files are reused. --full parses every
 * package file and renders from scratch.
 */
static int cli_render_local(cli_t *c, int argc, char **argv)
{
    package_parser_t *parser;
    repolib_repository_t *repo = NULL;
    repolib_sync_stats_t st;
    unsigned flags = REPOLIB_SYNC_NONE;
    int check = 0;
    const char *fmt = NULL;
    const char *dir = NULL;
    size_t records = 0;
    size_t versions = 0;
    size_t written = 0;
    char *data = NULL;
    size_t size = 0;
    repolib_bundle_t *bundle = NULL;
    int rc;
    int i;

    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--full")) {
            flags |= REPOLIB_SYNC_FULL;
        } else if (!strcmp(argv[i], "--check")) {
            check = 1;
        } else if (!fmt) {
            fmt = argv[i];
        } else if (!dir) {
            dir = argv[i];
        } else if (!strchr(argv[i], '=')) {
            fprintf(stderr, "repoctl: \"%s\" is not key=value\n", argv[i]);
            return 2;
        }
    }
    if (!fmt || !dir) {
        fprintf(stderr, "usage: repoctl render-local <format> <repo-dir> [--full] [--check] "
                        "[key=value...]\n");
        return 2;
    }
    parser = cli_module(c, fmt);
    if (!parser) {
        return 1;
    }
    rc = repolib_repository_sync(parser, dir, flags, &repo, &st);
    for (i = 0; rc == REPOLIB_OK && i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq || argv[i][0] == '-') {
            continue;
        }
        *eq = '\0';
        rc = repolib_repository_attr_set(repo, argv[i], eq + 1);
        *eq = '=';
    }
    if (rc == REPOLIB_OK && (flags & REPOLIB_SYNC_FULL)) {
        /* nothing to reuse: render every fragment from package data */
        rc = repolib_repository_attr_set(repo, REPOLIB_ATTR_RENDER_BASE, "");
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_render(parser, repo, NULL, &size, &data);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_mload(data, size, &bundle);
    }
    if (rc == REPOLIB_OK) {
        rc = repolib_bundle_fflush(bundle, dir, check ? REPOLIB_BUNDLE_FLAG_DRY_RUN : 0,
                                   &written);
    }
    if (rc == REPOLIB_OK) {
        repolib_repository_stats(repo, &records, &versions, NULL);
        printf("%s %s: %zu packages, %zu versions; %zu from metadata, %zu parsed, "
               "%zu stale, %zu invalid; %zu files %s\n",
               check ? "checked" : "rendered", dir, records, versions, st.indexed, st.parsed,
               st.stale, st.invalid, written, check ? "would change" : "changed");
    } else {
        fprintf(stderr, "repoctl: render-local failed: %s\n", repolib_strerror(rc));
    }
    repolib_bundle_destroy(bundle);
    repolib_render_free(data);
    repolib_repository_destroy(repo);
    packlib_module_unload(parser);
    if (rc != REPOLIB_OK) {
        return 1;
    }
    return check && written ? 3 : 0;
}

/* Print what the rendered metadata of a directory says (no package files read). */
static int cli_index_dir(cli_t *c, int argc, char **argv)
{
    package_parser_t *parser;
    repolib_repository_t *repo = NULL;
    repolib_package_record_t **records = NULL;
    size_t count = 0;
    size_t i;
    int rc;

    if (argc < 2) {
        fprintf(stderr, "usage: repoctl index-dir <format> <repo-dir>\n");
        return 2;
    }
    parser = cli_module(c, argv[0]);
    if (!parser) {
        return 1;
    }
    rc = repolib_repository_index(parser, argv[1], &repo);
    if (rc == REPOLIB_OK) {
        rc = repolib_repository_records(repo, &records, &count);
    }
    if (rc != REPOLIB_OK) {
        fprintf(stderr, "repoctl: %s: %s\n", argv[1], repolib_strerror(rc));
    } else {
        printf("#name\tversion\tarch\tlocation\tsize\tsegments\n");
        for (i = 0; i < count; i++) {
            const repolib_version_node_t *v;
            for (v = records[i]->head; v; v = v->next) {
                const package_t *p = v->package;
                size_t k;
                size_t nseg;

                if (!p) {
                    continue;
                }
                nseg = packlib_package_attr_count(p, REPOLIB_ATTR_SEGMENT);
                printf("%s\t%s\t%s\t%s\t%s\t", p->name, v->key, packlib_arch_str(p->arch),
                       packlib_package_attr_get(p, REPOLIB_ATTR_LOCATION)
                           ? packlib_package_attr_get(p, REPOLIB_ATTR_LOCATION) : "-",
                       packlib_package_attr_get(p, REPOLIB_ATTR_FILE_SIZE)
                           ? packlib_package_attr_get(p, REPOLIB_ATTR_FILE_SIZE) : "-");
                for (k = 0; k < nseg; k++) {
                    printf("%s%s", k ? "; " : "",
                           packlib_package_attr_nth(p, REPOLIB_ATTR_SEGMENT, k));
                }
                printf("\n");
            }
        }
    }
    repolib_repository_records_free(records);
    repolib_repository_destroy(repo);
    packlib_module_unload(parser);
    return rc == REPOLIB_OK ? 0 : 1;
}

/*
 * Directories shared by the whole system (FHS). A package that "owns" them
 * conflicts with the distribution's base packages (rpm: filesystem), so
 * `build --own-dirs auto` (default) leaves them unowned.
 */
static int cli_system_dir(const char *path)
{
    const char *const dirs[] = {
        "/bin", "/boot", "/dev", "/etc", "/home", "/lib", "/lib32", "/lib64", "/media", "/mnt",
        "/opt", "/proc", "/root", "/run", "/sbin", "/srv", "/sys", "/tmp", "/usr", "/var",
        "/etc/cron.d", "/etc/default", "/etc/logrotate.d", "/etc/profile.d", "/etc/sudoers.d",
        "/etc/sysconfig", "/etc/systemd", "/etc/systemd/system", "/etc/security",
        "/etc/pki", "/etc/ssl", "/etc/init.d", "/etc/xdg", "/etc/X11", "/etc/ld.so.conf.d",
        "/usr/bin", "/usr/sbin", "/usr/lib", "/usr/lib32", "/usr/lib64", "/usr/libexec",
        "/usr/include", "/usr/src", "/usr/games", "/usr/local", "/usr/local/bin",
        "/usr/local/sbin", "/usr/local/lib", "/usr/local/lib64", "/usr/local/include",
        "/usr/local/share", "/usr/local/etc", "/usr/share", "/usr/share/doc",
        "/usr/share/licenses", "/usr/share/man", "/usr/share/info", "/usr/share/locale",
        "/usr/share/applications", "/usr/share/icons", "/usr/share/pixmaps",
        "/usr/share/bash-completion", "/usr/share/bash-completion/completions",
        "/usr/share/zsh", "/usr/share/zsh/site-functions", "/usr/share/fish",
        "/usr/share/pkgconfig", "/usr/lib/pkgconfig", "/usr/lib64/pkgconfig",
        "/usr/lib/systemd", "/usr/lib/systemd/system", "/usr/lib/systemd/user",
        "/usr/lib/tmpfiles.d", "/usr/lib/sysusers.d", "/usr/lib/udev", "/usr/lib/udev/rules.d",
        "/usr/lib/python3", "/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
        "/var/lib", "/var/log", "/var/cache", "/var/spool", "/var/tmp", "/var/opt", "/var/www",
        "/var/run", "/var/lock", NULL
    };
    size_t i;

    for (i = 0; dirs[i]; i++) {
        if (!strcmp(dirs[i], path)) {
            return 1;
        }
    }
    /* /usr/share/man/man1 .. /usr/share/man/man9 and similar */
    return !strncmp(path, "/usr/share/man/", 15) && !strchr(path + 15, '/');
}

typedef enum cli_own { CLI_OWN_AUTO, CLI_OWN_ALL, CLI_OWN_NONE } cli_own_t;

/* Import a staging directory (with file data) into the content tree. */
static int cli_import_dir(package_t *pkg, const char *base, const char *rel, cli_own_t own)
{
    char *abs = NULL;
    DIR *dir;
    struct dirent *ent;
    int rc = 0;

    if (asprintf(&abs, "%s%s%s", base, *rel ? "/" : "", rel) < 0) {
        return -1;
    }
    dir = opendir(abs);
    if (!dir) {
        free(abs);
        return -1;
    }
    while (rc == 0 && (ent = readdir(dir)) != NULL) {
        char *child_rel = NULL;
        char *child_abs = NULL;
        char *path = NULL;
        struct stat st;
        packlib_stat_t ps;

        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) {
            continue;
        }
        if (asprintf(&child_rel, "%s%s%s", rel, *rel ? "/" : "", ent->d_name) < 0 ||
            asprintf(&child_abs, "%s/%s", base, child_rel) < 0 ||
            asprintf(&path, "/%s", child_rel) < 0 || lstat(child_abs, &st) != 0) {
            free(child_rel);
            free(child_abs);
            free(path);
            rc = -1;
            break;
        }
        memset(&ps, 0, sizeof(ps));
        ps.mode = st.st_mode & 07777;
        ps.mtime = (long long)st.st_mtime;
        if (S_ISDIR(st.st_mode)) {
            /*
             * S_IFDIR marks a directory the package owns (rpm %dir); without
             * it the directory is only an implicit parent of its files.
             */
            int owned = own == CLI_OWN_ALL || (own == CLI_OWN_AUTO && !cli_system_dir(path));
            ps.mode = (unsigned)(st.st_mode & (owned ? (S_IFMT | 07777) : 07777));
            ps.type = PACKLIB_CONTENT_TYPE_DIR;
            rc = packlib_package_content_import(pkg, path, &ps, NULL, 0);
            if (rc == 0) {
                rc = cli_import_dir(pkg, base, child_rel, own);
            }
        } else if (S_ISLNK(st.st_mode)) {
            char *target = (char *)calloc(1, (size_t)st.st_size + 1);
            if (target && readlink(child_abs, target, (size_t)st.st_size) >= 0) {
                ps.type = PACKLIB_CONTENT_TYPE_SYMLINK;
                ps.symlink_target = target;
                rc = packlib_package_content_import(pkg, path, &ps, NULL, 0);
            } else {
                rc = -1;
            }
            free(target);
        } else if (S_ISREG(st.st_mode)) {
            char *data = NULL;
            size_t size = 0;
            if (cli_read_file(child_abs, &data, &size) != 0) {
                rc = -1;
            } else {
                ps.type = PACKLIB_CONTENT_TYPE_FILE;
                rc = packlib_package_content_import(pkg, path, &ps, data, size);
            }
            free(data);
        }
        free(child_rel);
        free(child_abs);
        free(path);
    }
    closedir(dir);
    free(abs);
    return rc;
}

static int cli_build(cli_t *c, int argc, char **argv)
{
    static const struct option opts[] = {
        { "output", required_argument, NULL, 'o' },
        { "name", required_argument, NULL, 'n' },
        { "version", required_argument, NULL, 'v' },
        { "arch", required_argument, NULL, 'a' },
        { "summary", required_argument, NULL, 's' },
        { "license", required_argument, NULL, 'l' },
        { "vendor", required_argument, NULL, 'V' },
        { "description", required_argument, NULL, 'd' },
        { "url", required_argument, NULL, 'u' },
        { "requires", required_argument, NULL, 'R' },
        { "provides", required_argument, NULL, 'P' },
        { "conflicts", required_argument, NULL, 'C' },
        { "attr", required_argument, NULL, 'A' },
        { "own-dirs", required_argument, NULL, 'D' },
        { NULL, 0, NULL, 0 }
    };
    package_parser_t *parser;
    package_t pkg;
    const char *output = NULL;
    const char *format;
    cli_own_t own = CLI_OWN_AUTO;
    int opt;
    int rc = 0;

    if (argc < 2) {
        fprintf(stderr,
                "usage: repoctl build <format> <staging-dir> -o <file> --name N --version V\n"
                "       [--arch A] [--summary S] [--license L] [--vendor V] [--description D]\n"
                "       [--url U] [--requires \"dep [op ver]\"]... [--provides ...]...\n"
                "       [--conflicts ...]... [--attr key=value]...\n"
                "       [--own-dirs auto|all|none]   (auto: never own FHS system dirs)\n");
        return 2;
    }
    format = argv[0];
    parser = cli_module(c, format);
    if (!parser) {
        return 1;
    }
    pkg = packlib_package_create(parser);
    optind = 2;
    while (rc == 0 && (opt = getopt_long(argc, argv, "o:", opts, NULL)) != -1) {
        switch (opt) {
        case 'o': output = optarg; break;
        case 'n': free(pkg.name); pkg.name = strdup(optarg); break;
        case 'v': rc = packlib_meta_ver_parse(optarg, &pkg.version); break;
        case 'a': pkg.arch = packlib_arch_parse(optarg); break;
        case 's': free(pkg.summary); pkg.summary = strdup(optarg); break;
        case 'l': free(pkg.license); pkg.license = strdup(optarg); break;
        case 'V': free(pkg.vendor); pkg.vendor = strdup(optarg); break;
        case 'd': rc = packlib_package_attr_set(&pkg, "description", optarg); break;
        case 'u': rc = packlib_package_attr_set(&pkg, "url", optarg); break;
        case 'R':
        case 'P':
        case 'C': {
            char *copy = strdup(optarg);
            char *sp = copy ? strchr(copy, ' ') : NULL;
            packlib_dep_kind_t kind = opt == 'R' ? PACKLIB_DEP_REQUIRES
                                      : opt == 'P' ? PACKLIB_DEP_PROVIDES
                                                   : PACKLIB_DEP_CONFLICTS;
            if (sp) {
                *sp++ = '\0';
            }
            rc = copy ? packlib_package_relation_add(&pkg, kind, copy, sp ? sp : "",
                                                     PACKAGE_ARCH_UNKNOWN, 0)
                      : PACKLIB_ERR_NOMEM;
            free(copy);
            break;
        }
        case 'D':
            if (!strcmp(optarg, "auto")) {
                own = CLI_OWN_AUTO;
            } else if (!strcmp(optarg, "all")) {
                own = CLI_OWN_ALL;
            } else if (!strcmp(optarg, "none")) {
                own = CLI_OWN_NONE;
            } else {
                fprintf(stderr, "repoctl: --own-dirs expects auto|all|none\n");
                rc = PACKLIB_ERR_INVALID_ARG;
            }
            break;
        case 'A': {
            char *eq = strchr(optarg, '=');
            if (!eq) {
                fprintf(stderr, "repoctl: --attr expects key=value\n");
                rc = PACKLIB_ERR_INVALID_ARG;
                break;
            }
            *eq = '\0';
            rc = packlib_package_attr_add(&pkg, optarg, eq + 1);
            break;
        }
        default:
            rc = PACKLIB_ERR_INVALID_ARG;
            break;
        }
    }
    if (rc == 0 && (!output || !pkg.name || !*pkg.name || !pkg.version.version ||
                    !*pkg.version.version)) {
        fprintf(stderr, "repoctl: build needs -o, --name and --version\n");
        rc = PACKLIB_ERR_INVALID_ARG;
    }
    if (rc == 0 && cli_import_dir(&pkg, argv[1], "", own) != 0) {
        fprintf(stderr, "repoctl: cannot read staging directory %s\n", argv[1]);
        rc = PACKLIB_ERR_IO;
    }
    if (rc == 0) {
        rc = packlib_package_fflush(parser, &pkg, output);
        if (rc != 0) {
            fprintf(stderr, "repoctl: %s cannot build a package: %s\n", format,
                    packlib_strerror(rc));
        } else {
            printf("built %s\n", output);
        }
    }
    packlib_package_destroy(&pkg);
    packlib_module_unload(parser);
    return rc == 0 ? 0 : 1;
}

static int cli_modules(cli_t *c)
{
    size_t i;
    int rc = 0;

    for (i = 0; i < c->nmodules; i++) {
        package_parser_t *p = packlib_module_fload(c->modules[i].path);
        printf("%-10s %-40s %s\n", c->modules[i].name, c->modules[i].path,
               p ? "ok" : "FAILED");
        if (!p) {
            rc = 1;
        }
        packlib_module_unload(p);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

static void cli_usage(FILE *out)
{
    fprintf(out,
        "repoctl %s -- client for repoctld and local package utility\n\n"
        "usage: repoctl [-c config] [-s socket] [-r] <command> [args]\n\n"
        "repository commands (via the repoctld socket):\n"
        "  ping | status | info | help | repos | repo <repo>\n"
        "  usage [repo]                      disk space: per repository and free\n"
        "  list <repo> [--pattern P] [--offset N] [--limit N] [--group G]\n"
        "                                    packages (one row per name)\n"
        "  list <repo> <name> | list <repo> --files             versions / stored files\n"
        "  show <repo> <name> [version|alias] [file]   files <repo> <name> [version]\n"
        "  upload <repo> <file> [--force] [--async]\n"
        "  delete <repo> <name> [version]    disable|enable <repo> <name> <version>\n"
        "  alias <repo> <name> <alias> <version>   unalias <repo> <name> <alias>\n"
        "  edit <repo> <name> <version> key=value... [--async]\n"
        "                                    rewrite metadata (summary, description, version,\n"
        "                                    license, url, requires, provides, ...)\n"
        "  groups <repo>                     package groups (meta / semantic)\n"
        "  group-set <repo> <id> [type=meta|semantic] [name=..] [description=..]\n"
        "            [packages=\"a b\"] [add=\"a b\"] [remove=\"a b\"] [version=..]\n"
        "  group-delete <repo> <id>\n"
        "  migrate <src> <dst> <name> [version|alias|*] [--move] [--force]\n"
        "                                    copy (--move: move) versions between repositories\n"
        "  increment <repo> <name> [major|minor|patch|release|auto]\n"
        "  search <repo|*> <pattern>         deps <repo> <name> [version]\n"
        "  rdeps <repo> <name>               graph <repo> [dot|text]\n"
        "  summary <repo>                    render [repo|*] [--full] [--async]\n"
        "  jobs [repo]                       job <id> [--wait]\n"
        "  reload                            repo-create <name> <format> [key=value...]\n"
        "  repo-delete <name> [--purge]\n"
        "  load [repo|*] [auto|metadata|pool] [--async]   re-read a repository now\n"
        "      (metadata: from rendered metadata only; pool: parse every package file)\n\n"
        "local commands (no daemon needed):\n"
        "  inspect <file> [-f format] [--files]   parse a package file\n"
        "  index <format> <metadata-file>          parse repository metadata\n"
        "  render-local <format> <dir> [--full] [--check] [k=v...]\n"
        "                                          (re)generate metadata incrementally\n"
        "  index-dir <format> <dir>                what the rendered metadata describes\n"
        "  build <format> <staging-dir> -o <file> --name N --version V [...]\n"
        "  modules                                 check configured modules\n\n"
        "options:\n"
        "  -c FILE  configuration (default $REPOCTL_CONFIG or /etc/repoctl/repoctld.conf)\n"
        "  -s PATH  repoctld socket (overrides the configuration)\n"
        "  -r       raw protocol output\n"
        "  -q       quiet\n", REPOCTL_VERSION);
}

int main(int argc, char **argv)
{
    cli_t c;
    const char *cmd;
    int opt;
    int rc;
    size_t i;
    static const char *const remote[] = {
        "ping", "status", "info", "help", "repos", "repo", "list", "names", "show", "files",
        "delete", "disable", "enable", "alias", "unalias", "migrate", "edit", "groups", "usage",
        "group-set", "group-delete", "increment", "search", "deps",
        "rdeps", "graph", "summary", "render", "load", "jobs", "job", "reload", "repo-create",
        "repo-delete"
    };

    memset(&c, 0, sizeof(c));
    c.config_path = getenv("REPOCTL_CONFIG");
    if (!c.config_path) {
        c.config_path = "/etc/repoctl/repoctld.conf";
    }
    while ((opt = getopt(argc, argv, "+c:s:rqhV")) != -1) {
        switch (opt) {
        case 'c': c.config_path = optarg; break;
        case 's': c.socket = strdup(optarg); break;
        case 'r': c.raw = 1; break;
        case 'q': c.quiet = 1; break;
        case 'V': printf("repoctl %s\n", REPOCTL_VERSION); return 0;
        case 'h': cli_usage(stdout); return 0;
        default: cli_usage(stderr); return 2;
        }
    }
    if (optind >= argc) {
        cli_usage(stderr);
        return 2;
    }
    cmd = argv[optind];
    argc -= optind + 1;
    argv += optind + 1;

    if (!strcmp(cmd, "inspect") || !strcmp(cmd, "index") || !strcmp(cmd, "render-local") ||
        !strcmp(cmd, "index-dir") ||
        !strcmp(cmd, "build") || !strcmp(cmd, "modules")) {
        if (cli_load_config(&c, 1) != 0) {
            return 1;
        }
        if (!strcmp(cmd, "inspect")) {
            rc = cli_inspect(&c, argc, argv);
        } else if (!strcmp(cmd, "index")) {
            rc = cli_index(&c, argc, argv);
        } else if (!strcmp(cmd, "render-local")) {
            rc = cli_render_local(&c, argc, argv);
        } else if (!strcmp(cmd, "index-dir")) {
            rc = cli_index_dir(&c, argc, argv);
        } else if (!strcmp(cmd, "build")) {
            rc = cli_build(&c, argc, argv);
        } else {
            rc = cli_modules(&c);
        }
    } else if (!strcmp(cmd, "upload")) {
        if (cli_load_config(&c, 0) != 0) {
            return 1;
        }
        rc = cli_upload(&c, argc, argv);
    } else {
        rc = -1;
        for (i = 0; i < sizeof(remote) / sizeof(remote[0]); i++) {
            if (!strcasecmp(cmd, remote[i])) {
                char *verb = strdup(remote[i]);
                char *p;
                if (cli_load_config(&c, 0) != 0) {
                    free(verb);
                    return 1;
                }
                for (p = verb; p && *p; p++) {
                    *p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
                }
                rc = cli_remote_args(&c, verb, argc, argv);
                free(verb);
                break;
            }
        }
        if (rc == -1) {
            fprintf(stderr, "repoctl: unknown command \"%s\"\n", cmd);
            cli_usage(stderr);
            rc = 2;
        }
    }
    for (i = 0; i < c.nmodules; i++) {
        free(c.modules[i].name);
        free(c.modules[i].path);
    }
    free(c.modules);
    free(c.socket);
    return rc;
}
