#define _GNU_SOURCE
#include "repoctld.h"

#include "rc_proto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fts.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

/*
 * Client-thread side of the protocol. Read-only commands run here under the
 * repository read lock; every mutation is handed to the job runners and the
 * thread waits for the outcome (or returns the job id with "async").
 */

/* ------------------------------------------------------------------ */
/* response buffer                                                     */
/* ------------------------------------------------------------------ */

typedef struct rd_out {
    char *data;
    size_t len;
    size_t cap;
    int failed;
    int is_error;
} rd_out_t;

static void rd_out_printf(rd_out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void rd_out_printf(rd_out_t *o, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (o->failed) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        o->failed = 1;
        return;
    }
    if (o->len + (size_t)n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 4096;
        char *grown;
        while (cap < o->len + (size_t)n + 1) {
            cap *= 2;
        }
        grown = (char *)realloc(o->data, cap);
        if (!grown) {
            o->failed = 1;
            return;
        }
        o->data = grown;
        o->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(o->data + o->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    o->len += (size_t)n;
}

/* Table cells must not contain TAB/LF: replace them with spaces. */
static void rd_out_cell(rd_out_t *o, const char *text, int last)
{
    char *p;
    size_t start = o->len;

    rd_out_printf(o, "%s%s", text ? text : "", last ? "\n" : "\t");
    if (o->failed) {
        return;
    }
    for (p = o->data + start; p < o->data + o->len - 1; p++) {
        if (*p == '\t' || *p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }
}

static int rd_err(rd_out_t *o, const char *code, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int rd_err(rd_out_t *o, const char *code, const char *fmt, ...)
{
    va_list ap;
    char *msg = NULL;
    char *p;

    va_start(ap, fmt);
    if (vasprintf(&msg, fmt, ap) < 0) {
        msg = NULL;
    }
    va_end(ap);
    for (p = msg; p && *p; p++) {
        if (*p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }
    o->len = 0;
    o->failed = 0;
    o->is_error = 1;
    rd_out_printf(o, "ERR %s %s\n", code, msg ? msg : "error");
    free(msg);
    return -1;
}

/* ------------------------------------------------------------------ */
/* request context                                                     */
/* ------------------------------------------------------------------ */

typedef struct rd_req {
    rd_daemon_t *d;
    rd_config_t *cfg;           /* snapshot for this request */
    int fd;
    char **argv;
    size_t argc;
    uid_t uid;
    pid_t pid;
    char *peer;
    rd_repo_t *repo;            /* reference taken by rd_need_repo */
    int locked;                 /* repo read lock held */
} rd_req_t;

/* Look up argv[index], wait until it is loaded and take the read lock. */
static rd_repo_t *rd_need_repo(rd_req_t *q, rd_out_t *o, size_t index)
{
    rd_repo_t *repo;

    if (q->argc <= index) {
        rd_err(o, "EINVAL", "repository name expected");
        return NULL;
    }
    repo = rd_repo_get(q->d, q->argv[index]);
    if (!repo) {
        rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[index]);
        return NULL;
    }
    q->repo = repo;
    if (rd_repo_wait_ready(q->d, repo, q->cfg->timeout) != 0) {
        rd_err(o, "EBUSY", "repository \"%s\" is still loading", q->argv[index]);
        return NULL;
    }
    pthread_rwlock_rdlock(&repo->lock);
    q->locked = 1;
    return repo;
}

static void rd_release_repo(rd_req_t *q)
{
    if (q->repo && q->locked) {
        pthread_rwlock_unlock(&q->repo->lock);
    }
    q->locked = 0;
    rd_repo_put(q->d, q->repo);
    q->repo = NULL;
}

static const char *rd_state(const rd_entry_t *e)
{
    if (!e->valid) {
        return "invalid";
    }
    return e->disabled ? "disabled" : "enabled";
}

static const rd_entry_t *rd_find_entry(rd_repo_t *repo, const char *name, const char *version,
                                       const char *file)
{
    size_t i;
    const rd_entry_t *best = NULL;

    for (i = 0; i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];

        if (!e->valid || (strcmp(e->dir_name, name) && strcmp(e->pkg.name, name))) {
            continue;
        }
        if (version && strcmp(e->dir_version, version)) {
            /* an alias resolves to its version */
            size_t k;
            int via_alias = 0;
            for (k = 0; k < repo->naliases; k++) {
                if (!strcmp(repo->aliases[k].name, e->dir_name) &&
                    !strcmp(repo->aliases[k].alias, version) &&
                    !strcmp(repo->aliases[k].version, e->dir_version)) {
                    via_alias = 1;
                }
            }
            if (!via_alias) {
                continue;
            }
        }
        if (file && strcmp(e->file, file)) {
            continue;
        }
        if (!version) {
            if (e->disabled) {
                continue;
            }
            if (best && packlib_meta_ver_cmp(&best->pkg.version, &e->pkg.version) >= 0) {
                continue;
            }
        }
        if (!best) {
            best = e;
        } else if (version) {
            break;
        } else {
            best = e;
        }
    }
    return best;
}

/* Job outcome -> response. */
static int rd_reply_job(rd_req_t *q, rd_out_t *o, unsigned long long id, int async)
{
    int state = 0;
    char *code = NULL;
    char *message = NULL;
    char *body = NULL;
    int rc;

    if (!id) {
        return rd_err(o, "EBUSY", "daemon is stopping");
    }
    if (async) {
        rd_out_printf(o, "OK queued %llu\n#key\tvalue\njob\t%llu\nstate\tqueued\n", id, id);
        return 0;
    }
    rc = rd_job_wait(q->d, id, &state, &code, &message, &body);
    if (rc < 0) {
        rd_err(o, "EIO", "job %llu vanished", id);
    } else if (rc > 0) {
        rd_err(o, code ? code : "EIO", "%s", message ? message : "failed");
    } else {
        rd_out_printf(o, "OK %s\n%s", message ? message : "done", body ? body : "");
    }
    free(code);
    free(message);
    free(body);
    return rc == 0 ? 0 : -1;
}

static char **rd_args_dup(char *const *argv, size_t argc)
{
    char **out = (char **)calloc(argc ? argc : 1, sizeof(char *));
    size_t i;

    if (!out) {
        return NULL;
    }
    for (i = 0; i < argc; i++) {
        out[i] = strdup(argv[i]);
        if (!out[i]) {
            while (i--) {
                free(out[i]);
            }
            free(out);
            return NULL;
        }
    }
    return out;
}

/* Strip a trailing flag word ("async", "force", "full", ...) from argv. */
static int rd_take_flag(rd_req_t *q, size_t from, const char *flag)
{
    size_t i;

    for (i = from; i < q->argc; i++) {
        if (!strcmp(q->argv[i], flag)) {
            free(q->argv[i]);
            memmove(&q->argv[i], &q->argv[i + 1], (q->argc - i - 1) * sizeof(char *));
            q->argc--;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* informational commands                                              */
/* ------------------------------------------------------------------ */

static int cmd_ping(rd_req_t *q, rd_out_t *o)
{
    char *text = rd_status_text(q->d, 1);

    rd_out_printf(o, "%s", text ? text : "OK pong\n");
    free(text);
    return 0;
}

static int cmd_status(rd_req_t *q, rd_out_t *o)
{
    char *text = rd_status_text(q->d, 0);

    if (!text) {
        return rd_err(o, "EIO", "out of memory");
    }
    rd_out_printf(o, "%s", text);
    free(text);
    return 0;
}

static int cmd_info(rd_req_t *q, rd_out_t *o)
{
    size_t i;

    rd_out_printf(o, "OK\n#key\tvalue\n");
    rd_out_printf(o, "version\t%s\nroot\t%s\nsocket\t%s\nconfig\t%s\n", REPOCTLD_VERSION,
                  q->cfg->root, q->cfg->socket, q->cfg->file);
    rd_out_printf(o, "max_upload\t%llu\nworkers\t%u\nmax_clients\t%u\nrepositories\t%zu\n",
                  q->cfg->max_upload, q->cfg->workers, q->cfg->max_clients, q->cfg->nrepos);
    rd_out_printf(o, "uptime\t%lld\n", (rd_now_ms() - q->d->started) / 1000);
    for (i = 0; i < q->cfg->nmodules; i++) {
        rd_out_printf(o, "module\t%s\n", q->cfg->modules[i].name);
    }
    return 0;
}

static int cmd_repos(rd_req_t *q, rd_out_t *o)
{
    rd_daemon_t *d = q->d;
    size_t i;

    rd_out_printf(o, "OK\n#name\tformat\tpath\tpackages\tversions\tstate\tgroups\n");
    pthread_mutex_lock(&d->mu);
    for (i = 0; i < d->nrepos; i++) {
        rd_repo_t *repo = d->repos[i];
        rd_out_printf(o, "%s\t%s\t%s\t%zu\t%zu\t%s\t%zu\n", repo->cfg.name, repo->cfg.format,
                      repo->cfg.path, __atomic_load_n(&repo->count_names, __ATOMIC_RELAXED),
                      __atomic_load_n(&repo->count_files, __ATOMIC_RELAXED),
                      rd_repo_state_str(repo->state),
                      __atomic_load_n(&repo->count_groups, __ATOMIC_RELAXED));
    }
    pthread_mutex_unlock(&d->mu);
    return 0;
}

static int cmd_repo(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    size_t i;
    size_t enabled = 0;
    size_t disabled = 0;
    size_t invalid = 0;
    size_t unparsed = 0;
    size_t names = 0;
    rd_repo_state_t state;
    char *error;
    long long rendered_at;
    long long render_ms;
    size_t written;
    size_t reused;
    size_t parsed;
    unsigned long long renders;
    long long load_ms;
    int load_mode;

    if (!repo) {
        return -1;
    }
    for (i = 0; i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        if (!e->valid) {
            invalid++;
            continue;
        }
        unparsed += e->pending != 0;
        if (e->disabled) {
            disabled++;
        } else {
            enabled++;
        }
        if (i == 0 || strcmp(repo->entries[i - 1].dir_name, e->dir_name)) {
            names++;
        }
    }
    pthread_mutex_lock(&q->d->mu);
    state = repo->state;
    error = repo->error ? strdup(repo->error) : NULL;
    rendered_at = repo->rendered_at;
    render_ms = repo->render_ms;
    written = repo->render_written;
    reused = repo->render_reused;
    parsed = repo->render_parsed;
    renders = repo->renders;
    load_ms = repo->load_ms;
    load_mode = repo->load_mode;
    pthread_mutex_unlock(&q->d->mu);
    rd_out_printf(o, "OK\n#key\tvalue\n");
    rd_out_printf(o, "name\t%s\nformat\t%s\npath\t%s\nconfig\t%s\nstate\t%s\n", repo->cfg.name,
                  repo->cfg.format, repo->cfg.path, repo->cfg.origin, rd_repo_state_str(state));
    rd_out_printf(o, "packages\t%zu\nversions\t%zu\nenabled\t%zu\ndisabled\t%zu\ninvalid\t%zu\n"
                     "aliases\t%zu\n",
                  names, enabled + disabled, enabled, disabled, invalid, repo->naliases);
    {
        size_t meta = 0;
        for (i = 0; i < repo->cfg.ngroups; i++) {
            meta += repo->cfg.groups[i].meta ? 1u : 0u;
        }
        rd_out_printf(o, "groups\t%zu\ngroups.meta\t%zu\n", repo->cfg.ngroups, meta);
    }
    rd_out_printf(o, "loaded_from_metadata\t%zu\nloaded_parsed\t%zu\nrenders\t%llu\n", reused,
                  parsed, renders);
    rd_out_printf(o, "start_from\t%s\nloaded_mode\t%s\nload_ms\t%lld\nunparsed\t%zu\n",
                  rd_start_str(repo->cfg.start_from >= 0 ? repo->cfg.start_from
                                                         : q->cfg->start_from),
                  rd_start_str(load_mode), load_ms, unparsed);
    if (rendered_at) {
        rd_out_printf(o, "rendered_at\t%lld\nrender_ms\t%lld\nrender_written\t%zu\n",
                      rendered_at / 1000, render_ms, written);
    }
    if (error) {
        rd_out_cell(o, "error", 0);
        rd_out_cell(o, error, 1);
        free(error);
    }
    for (i = 0; i < repo->cfg.nattrs; i++) {
        rd_out_printf(o, "attr.%s\t", repo->cfg.keys[i]);
        rd_out_cell(o, repo->cfg.values[i], 1);
    }
    return 0;
}

static int cmd_list(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const char *only = q->argc > 2 ? q->argv[2] : NULL;
    size_t i;

    if (!repo) {
        return -1;
    }
    rd_out_printf(o, "OK\n#name\tversion\tarch\tstate\tfile\n");
    for (i = 0; i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        const char *name = e->valid ? e->pkg.name : e->dir_name;

        if (only && strcmp(e->dir_name, only) && strcmp(name, only)) {
            continue;
        }
        rd_out_cell(o, name, 0);
        rd_out_cell(o, e->dir_version, 0);
        rd_out_cell(o, e->valid ? packlib_arch_str(e->pkg.arch) : "-", 0);
        rd_out_cell(o, rd_state(e), 0);
        rd_out_cell(o, e->relpath, 1);
    }
    for (i = 0; i < repo->naliases; i++) {
        const rd_alias_t *a = &repo->aliases[i];
        char *target = NULL;

        if (only && strcmp(a->name, only)) {
            continue;
        }
        if (asprintf(&target, "alias:%s", a->version) < 0) {
            target = NULL;
        }
        rd_out_cell(o, a->name, 0);
        rd_out_cell(o, a->alias, 0);
        rd_out_cell(o, "-", 0);
        rd_out_cell(o, target ? target : "alias", 0);
        rd_out_cell(o, "-", 1);
        free(target);
    }
    return 0;
}

static int rd_name_match(const char *pattern, const char *name, const char *summary)
{
    if (!pattern || !*pattern || !strcmp(pattern, "*")) {
        return 1;
    }
    if (strpbrk(pattern, "*?[")) {
        return fnmatch(pattern, name, FNM_CASEFOLD) == 0;
    }
    return strcasestr(name, pattern) || (summary && strcasestr(summary, pattern));
}

/*
 * NAMES <repo> [pattern] [offset] [limit]: one row per package NAME (all its
 * versions together) -- a package is a name, versions are its files.
 */
static const rd_group_t *rd_group_find(const rd_repo_cfg_t *cfg, const char *id)
{
    size_t i;

    for (i = 0; i < cfg->ngroups; i++) {
        if (!strcmp(cfg->groups[i].id, id)) {
            return &cfg->groups[i];
        }
    }
    return NULL;
}

static int rd_group_has(const rd_group_t *g, const char *dir, const char *name)
{
    size_t k;

    for (k = 0; k < g->npackages; k++) {
        if (!strcmp(g->packages[k], dir) || (name && !strcmp(g->packages[k], name))) {
            return 1;
        }
    }
    return 0;
}

/* GROUPS <repo>: groups with their members and which members exist */
static int cmd_groups(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    size_t i;
    size_t k;
    size_t meta = 0;
    rd_out_t rows;

    if (!repo) {
        return -1;
    }
    memset(&rows, 0, sizeof(rows));
    for (i = 0; i < repo->cfg.ngroups; i++) {
        const rd_group_t *g = &repo->cfg.groups[i];
        char *members = NULL;
        char *missing = NULL;
        size_t ml = 0;
        size_t xl = 0;
        size_t present = 0;
        FILE *mf = open_memstream(&members, &ml);
        FILE *xf = open_memstream(&missing, &xl);

        meta += g->meta ? 1u : 0u;
        for (k = 0; mf && xf && k < g->npackages; k++) {
            size_t e;
            int found = 0;
            for (e = 0; e < repo->nentries && !found; e++) {
                found = repo->entries[e].valid &&
                        (!strcmp(repo->entries[e].dir_name, g->packages[k]) ||
                         !strcmp(repo->entries[e].pkg.name, g->packages[k]));
            }
            fprintf(mf, "%s%s", k ? " " : "", g->packages[k]);
            if (found) {
                present++;
            } else {
                fprintf(xf, "%s%s", ftell(xf) ? " " : "", g->packages[k]);
            }
        }
        if (mf) {
            fclose(mf);
        }
        if (xf) {
            fclose(xf);
        }
        rd_out_cell(&rows, g->id, 0);
        rd_out_printf(&rows, "%s\t", g->meta ? "meta" : "semantic");
        rd_out_cell(&rows, g->name && *g->name ? g->name : g->id, 0);
        rd_out_cell(&rows, g->version ? g->version : "1", 0);
        rd_out_printf(&rows, "%zu\t%zu\t", g->npackages, present);
        rd_out_cell(&rows, members ? members : "", 0);
        rd_out_cell(&rows, missing ? missing : "", 0);
        rd_out_cell(&rows, g->description ? g->description : "", 0);
        rd_out_printf(&rows, "%s\n", g->editable ? "yes" : "no");
        free(members);
        free(missing);
    }
    rd_out_printf(o, "OK total=%zu meta=%zu semantic=%zu\n"
                     "#id\ttype\tname\tversion\tsize\tpresent\tpackages\tmissing\tdescription\t"
                     "editable\n%.*s",
                  repo->cfg.ngroups, meta, repo->cfg.ngroups - meta, (int)rows.len,
                  rows.data ? rows.data : "");
    free(rows.data);
    return 0;
}

static int cmd_names(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const char *pattern = q->argc > 2 ? q->argv[2] : NULL;
    unsigned long long offset = 0;
    unsigned long long limit = 0;
    unsigned long long total = 0;
    unsigned long long shown = 0;
    rd_out_t rows;
    size_t i = 0;

    if (!repo) {
        return -1;
    }
    const rd_group_t *only = NULL;

    if ((q->argc > 3 && rc_parse_uint(q->argv[3], &offset) != 0) ||
        (q->argc > 4 && rc_parse_uint(q->argv[4], &limit) != 0)) {
        return rd_err(o, "EINVAL", "usage: NAMES <repo> [pattern] [offset] [limit] [group]");
    }
    if (q->argc > 5 && *q->argv[5]) {
        only = rd_group_find(&repo->cfg, q->argv[5]);
        if (!only) {
            return rd_err(o, "ENOENT", "no group \"%s\" in %s", q->argv[5], repo->cfg.name);
        }
    }
    memset(&rows, 0, sizeof(rows));
    while (i < repo->nentries) {
        const char *dir = repo->entries[i].dir_name;
        const rd_entry_t *latest = NULL;
        const rd_entry_t *any = NULL;
        size_t versions = 0;
        size_t enabled = 0;
        size_t disabled = 0;
        size_t aliases = 0;
        char *arches = NULL;
        const char *prev_version = NULL;
        size_t k;

        for (; i < repo->nentries && !strcmp(repo->entries[i].dir_name, dir); i++) {
            const rd_entry_t *e = &repo->entries[i];
            const char *arch;

            if (!e->valid) {
                continue;
            }
            any = any ? any : e;
            if (!prev_version || strcmp(prev_version, e->dir_version)) {
                versions++;
                if (e->disabled) {
                    disabled++;
                } else {
                    enabled++;
                }
                prev_version = e->dir_version;
            }
            if (!e->disabled &&
                (!latest || packlib_meta_ver_cmp(&latest->pkg.version, &e->pkg.version) < 0)) {
                latest = e;
            }
            arch = packlib_arch_str(e->pkg.arch);
            if (!arches) {
                arches = strdup(arch);
            } else if (!strstr(arches, arch)) {
                char *joined = NULL;
                if (asprintf(&joined, "%s,%s", arches, arch) >= 0) {
                    free(arches);
                    arches = joined;
                }
            }
        }
        if (!any) {
            free(arches);
            continue;
        }
        if (!latest) {
            latest = any;
        }
        if (!rd_name_match(pattern, latest->pkg.name, latest->pkg.summary) ||
            (only && !rd_group_has(only, dir, latest->pkg.name))) {
            free(arches);
            continue;
        }
        for (k = 0; k < repo->naliases; k++) {
            aliases += !strcmp(repo->aliases[k].name, dir);
        }
        total++;
        if (total > offset && (!limit || shown < limit)) {
            char *evr = rd_version_key(&latest->pkg);
            shown++;
            rd_out_cell(&rows, latest->pkg.name, 0);
            rd_out_printf(&rows, "%zu\t", versions);
            rd_out_cell(&rows, evr, 0);
            rd_out_cell(&rows, latest->dir_version, 0);
            rd_out_cell(&rows, arches, 0);
            rd_out_printf(&rows, "%zu\t%zu\t%zu\t", enabled, disabled, aliases);
            rd_out_cell(&rows, latest->pkg.summary, 0);
            {
                char *ids = NULL;
                size_t il = 0;
                FILE *f = open_memstream(&ids, &il);
                for (k = 0; f && k < repo->cfg.ngroups; k++) {
                    if (rd_group_has(&repo->cfg.groups[k], dir, latest->pkg.name)) {
                        fprintf(f, "%s%s", il || ftell(f) ? " " : "", repo->cfg.groups[k].id);
                    }
                }
                if (f) {
                    fclose(f);
                }
                rd_out_cell(&rows, ids ? ids : "", 1);
                free(ids);
            }
            free(evr);
        }
        free(arches);
    }
    rd_out_printf(o, "OK total=%llu offset=%llu limit=%llu\n"
                     "#name\tversions\tlatest\tlatest_dir\tarch\tenabled\tdisabled\taliases\t"
                     "summary\tgroups\n%.*s",
                  total, offset, limit, (int)rows.len, rows.data ? rows.data : "");
    if (rows.failed) {
        o->failed = 1;
    }
    free(rows.data);
    return 0;
}

static void rd_show_package(rd_out_t *o, const rd_entry_t *e, const package_t *p,
                            int from_file)
{
    size_t i;
    char *evr = rd_version_key(p);

    rd_out_printf(o, "OK\n#key\tvalue\n");
    rd_out_cell(o, "name", 0);
    rd_out_cell(o, p->name, 1);
    rd_out_cell(o, "version", 0);
    rd_out_cell(o, evr, 1);
    rd_out_printf(o, "epoch\t%llu\n", p->version.epoch);
    rd_out_cell(o, "upstream", 0);
    rd_out_cell(o, p->version.version, 1);
    rd_out_cell(o, "release", 0);
    rd_out_cell(o, p->version.release, 1);
    rd_out_printf(o, "arch\t%s\n", packlib_arch_str(p->arch));
    rd_out_cell(o, "summary", 0);
    rd_out_cell(o, p->summary, 1);
    rd_out_cell(o, "license", 0);
    rd_out_cell(o, p->license, 1);
    rd_out_cell(o, "vendor", 0);
    rd_out_cell(o, p->vendor, 1);
    rd_out_printf(o, "state\t%s\n", rd_state(e));
    rd_out_cell(o, "path", 0);
    rd_out_cell(o, e->relpath, 1);
    rd_out_printf(o, "size\t%llu\n", e->size);
    if (from_file) {
        rd_out_printf(o, "files\t%zu\n", packlib_package_content_count(p));
    }
    for (i = 0; i < p->ndeps; i++) {
        const package_dependency_t *d = &p->deps[i];
        char *val = NULL;

        if (asprintf(&val, "%s%s%s%s%s", d->name, d->version_range && *d->version_range ? " " : "",
                     d->version_range ? d->version_range : "",
                     (d->flags & PACKLIB_DEP_FLAG_PRE) ? " (pre)" : "",
                     (d->flags & PACKLIB_DEP_FLAG_ALTERNATIVE) ? " (alternative)" : "") < 0) {
            val = NULL;
        }
        rd_out_cell(o, packlib_dep_kind_str(d->kind), 0);
        rd_out_cell(o, val, 1);
        free(val);
    }
    for (i = 0; i < packlib_package_attr_total(p); i++) {
        const char *k = NULL;
        const char *v = NULL;
        char *key = NULL;

        packlib_package_attr_at(p, i, &k, &v);
        if (!k || !strcmp(k, REPOLIB_ATTR_SEGMENT)) {
            continue;   /* internal beacons */
        }
        if (asprintf(&key, "attr.%s", k) < 0) {
            key = NULL;
        }
        rd_out_cell(o, key, 0);
        rd_out_cell(o, v, 1);
        free(key);
    }
    free(evr);
}

/* Parse the stored file on demand (records are compact); NULL name on failure. */
static package_t rd_parse_entry(rd_repo_t *repo, const rd_entry_t *e)
{
    char *abspath = NULL;
    package_t pkg;

    memset(&pkg, 0, sizeof(pkg));
    if (asprintf(&abspath, "%s/%s", repo->cfg.path, e->relpath) < 0) {
        return pkg;
    }
    pkg = packlib_package_fload(repo->module->parser, abspath);
    free(abspath);
    return pkg;
}

static int cmd_show(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const rd_entry_t *e;
    package_t full;

    if (!repo) {
        return -1;
    }
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: SHOW <repo> <name> [version|alias] [file]");
    }
    e = rd_find_entry(repo, q->argv[2], q->argc > 3 ? q->argv[3] : NULL,
                      q->argc > 4 ? q->argv[4] : NULL);
    if (!e) {
        return rd_err(o, "ENOENT", "package not found");
    }
    full = rd_parse_entry(repo, e);
    if (full.name && *full.name) {
        rd_show_package(o, e, &full, 1);
    } else {
        rd_show_package(o, e, &e->pkg, 0);
    }
    packlib_package_destroy(&full);
    return 0;
}

typedef struct rd_files_ctx {
    rd_out_t *o;
} rd_files_ctx_t;

static int rd_files_visit(void *ctx, const char *path, const packlib_stat_t *st, size_t size)
{
    rd_files_ctx_t *c = (rd_files_ctx_t *)ctx;
    const char *type = "file";

    (void)size;
    switch (st->type) {
    case PACKLIB_CONTENT_TYPE_DIR: type = "dir"; break;
    case PACKLIB_CONTENT_TYPE_SYMLINK: type = "symlink"; break;
    case PACKLIB_CONTENT_TYPE_FIFO: type = "fifo"; break;
    case PACKLIB_CONTENT_TYPE_DEVICE: type = "device"; break;
    default: break;
    }
    rd_out_printf(c->o, "%s\t%04o\t", type, st->mode & 07777);
    rd_out_cell(c->o, path, 0);
    rd_out_cell(c->o, st->symlink_target ? st->symlink_target : "", 1);
    return 0;
}

static int cmd_files(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const rd_entry_t *e;
    rd_files_ctx_t c;
    package_t full;

    if (!repo) {
        return -1;
    }
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: FILES <repo> <name> [version]");
    }
    e = rd_find_entry(repo, q->argv[2], q->argc > 3 ? q->argv[3] : NULL, NULL);
    if (!e) {
        return rd_err(o, "ENOENT", "package not found");
    }
    full = rd_parse_entry(repo, e);
    if (!full.name || !*full.name) {
        packlib_package_destroy(&full);
        return rd_err(o, "EIO", "cannot read %s", e->relpath);
    }
    rd_out_printf(o, "OK\n#type\tmode\tpath\ttarget\n");
    c.o = o;
    packlib_package_content_walk(&full, rd_files_visit, &c);
    packlib_package_destroy(&full);
    return 0;
}

/* Bump numeric component `index` of a dotted version; zero the following. */
static char *rd_bump(const char *version, size_t index)
{
    char *out = NULL;
    size_t cap = strlen(version) + 64;
    const char *p = version;
    size_t comp = 0;
    size_t len = 0;

    out = (char *)malloc(cap);
    if (!out) {
        return NULL;
    }
    out[0] = '\0';
    while (comp <= index || *p) {
        unsigned long long v = 0;
        const char *start = p;
        int numeric;

        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (unsigned long long)(*p - '0');
            p++;
        }
        numeric = p > start;
        if (comp > index) {
            if (!numeric && !*p) {
                break;
            }
            len += (size_t)snprintf(out + len, cap - len, "%s0", comp ? "." : "");
        } else if (comp == index) {
            len += (size_t)snprintf(out + len, cap - len, "%s%llu", comp ? "." : "", v + 1);
        } else {
            len += (size_t)snprintf(out + len, cap - len, "%s%llu", comp ? "." : "", v);
        }
        while (*p && *p != '.') {
            p++;
        }
        if (*p == '.') {
            p++;
        }
        comp++;
        if (len + 32 > cap) {
            break;
        }
        if (!*p && comp > index) {
            break;
        }
    }
    return out;
}

static int cmd_increment(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const char *part = q->argc > 3 ? q->argv[3] : "auto";
    const package_t *best = NULL;
    package_meta_ver_t next;
    char *text;
    size_t i;

    if (!repo) {
        return -1;
    }
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: INCREMENT <repo> <name> [major|minor|patch|release|auto]");
    }
    for (i = 0; i < repo->nentries; i++) {
        const rd_entry_t *e = &repo->entries[i];
        if (e->valid && !strcmp(e->pkg.name, q->argv[2]) &&
            (!best || packlib_meta_ver_cmp(&best->version, &e->pkg.version) < 0)) {
            best = &e->pkg;
        }
    }
    memset(&next, 0, sizeof(next));
    if (!best) {
        next.version = strdup("1.0.0");
        next.release = strdup(!strcmp(part, "release") ? "1" : "");
    } else {
        const char *rel = best->version.release ? best->version.release : "";
        int use_release = !strcmp(part, "release") || (!strcmp(part, "auto") && *rel);

        next.epoch = best->version.epoch;
        if (use_release) {
            next.version = strdup(best->version.version ? best->version.version : "0");
            next.release = rd_bump(*rel ? rel : "0", 0);
        } else {
            size_t idx;
            size_t comps = 1;
            const char *p;

            for (p = best->version.version ? best->version.version : ""; *p; p++) {
                comps += *p == '.';
            }
            if (!strcmp(part, "major")) {
                idx = 0;
            } else if (!strcmp(part, "minor")) {
                idx = 1;
            } else if (!strcmp(part, "patch")) {
                idx = 2;
            } else if (!strcmp(part, "auto")) {
                idx = comps - 1;
            } else {
                return rd_err(o, "EINVAL", "unknown part \"%s\"", part);
            }
            next.version = rd_bump(best->version.version ? best->version.version : "0", idx);
            next.release = strdup(*rel ? "1" : "");
        }
    }
    if (!next.version || !next.release) {
        free(next.version);
        free(next.release);
        return rd_err(o, "EIO", "out of memory");
    }
    {
        package_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.version = next;
        text = rd_version_key(&tmp);
    }
    rd_out_printf(o, "OK %s\n#key\tvalue\nname\t%s\nversion\t%s\nprevious\t", text ? text : "",
                  q->argv[2], text ? text : "");
    if (best) {
        char *prev = rd_version_key(best);
        rd_out_printf(o, "%s\n", prev ? prev : "");
        free(prev);
    } else {
        rd_out_printf(o, "-\n");
    }
    free(text);
    free(next.version);
    free(next.release);
    return 0;
}

static int cmd_search(rd_req_t *q, rd_out_t *o)
{
    rd_daemon_t *d = q->d;
    rd_repo_t **list = NULL;
    size_t n = 0;
    size_t i;
    int all;

    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: SEARCH <repo|*> <pattern>");
    }
    all = !strcmp(q->argv[1], "*");
    pthread_mutex_lock(&d->mu);
    list = (rd_repo_t **)calloc(d->nrepos ? d->nrepos : 1, sizeof(*list));
    for (i = 0; list && i < d->nrepos; i++) {
        if (all || !strcmp(d->repos[i]->cfg.name, q->argv[1])) {
            list[n] = d->repos[i];
            list[n]->refs++;
            n++;
        }
    }
    pthread_mutex_unlock(&d->mu);
    if (!list) {
        return rd_err(o, "EIO", "out of memory");
    }
    if (!all && !n) {
        free(list);
        return rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[1]);
    }
    rd_out_printf(o, "OK\n#repository\tname\tversion\tarch\tsummary\n");
    for (i = 0; i < n; i++) {
        rd_repo_t *repo = list[i];
        size_t k;

        if (rd_repo_wait_ready(d, repo, q->cfg->timeout) == 0) {
            pthread_rwlock_rdlock(&repo->lock);
            for (k = 0; k < repo->nentries; k++) {
                const rd_entry_t *e = &repo->entries[k];
                char *evr;

                if (!e->valid || e->disabled ||
                    !rd_name_match(q->argv[2], e->pkg.name, e->pkg.summary)) {
                    continue;
                }
                evr = rd_version_key(&e->pkg);
                rd_out_cell(o, repo->cfg.name, 0);
                rd_out_cell(o, e->pkg.name, 0);
                rd_out_cell(o, evr, 0);
                rd_out_cell(o, packlib_arch_str(e->pkg.arch), 0);
                rd_out_cell(o, e->pkg.summary, 1);
                free(evr);
            }
            pthread_rwlock_unlock(&repo->lock);
        }
        rd_repo_put(d, repo);
    }
    free(list);
    return 0;
}

static int cmd_deps(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    const rd_entry_t *e;
    size_t i;

    if (!repo) {
        return -1;
    }
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: DEPS <repo> <name> [version]");
    }
    e = rd_find_entry(repo, q->argv[2], q->argc > 3 ? q->argv[3] : NULL, NULL);
    if (!e) {
        return rd_err(o, "ENOENT", "package not found");
    }
    rd_out_printf(o, "OK\n#kind\tdependency\tprovider\n");
    for (i = 0; i < e->pkg.ndeps; i++) {
        const package_dependency_t *d = &e->pkg.deps[i];
        const char *provider = "-";
        char *provider_text = NULL;
        char *dep = NULL;
        size_t k;

        if (d->kind == PACKLIB_DEP_REQUIRES || d->kind == PACKLIB_DEP_RECOMMENDS ||
            d->kind == PACKLIB_DEP_SUGGESTS || d->kind == PACKLIB_DEP_OPTIONAL) {
            provider = "MISSING";
            for (k = 0; k < repo->nentries; k++) {
                const rd_entry_t *c = &repo->entries[k];
                if (c->valid && !c->disabled &&
                    packlib_package_dependency_satisfies(&c->pkg, d)) {
                    char *evr = rd_version_key(&c->pkg);
                    if (asprintf(&provider_text, "%s %s", c->pkg.name, evr ? evr : "") < 0) {
                        provider_text = NULL;
                    }
                    free(evr);
                    break;
                }
            }
        }
        if (asprintf(&dep, "%s%s%s", d->name, d->version_range && *d->version_range ? " " : "",
                     d->version_range ? d->version_range : "") < 0) {
            dep = NULL;
        }
        rd_out_cell(o, packlib_dep_kind_str(d->kind), 0);
        rd_out_cell(o, dep, 0);
        rd_out_cell(o, provider_text ? provider_text : provider, 1);
        free(dep);
        free(provider_text);
    }
    return 0;
}

static int cmd_rdeps(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    repolib_repository_t *r = NULL;
    repolib_dependency_graph_t *g = NULL;
    repolib_package_record_t **list = NULL;
    size_t n = 0;
    size_t i;

    if (!repo) {
        return -1;
    }
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: RDEPS <repo> <name>");
    }
    if (rd_repo_build(repo, 0, &r) != REPOLIB_OK || repolib_graph_build(r, &g) != REPOLIB_OK) {
        repolib_repository_destroy(r);
        return rd_err(o, "EIO", "cannot build dependency graph");
    }
    if (repolib_graph_dependents(g, q->argv[2], &list, &n) != REPOLIB_OK) {
        repolib_graph_destroy(g);
        repolib_repository_destroy(r);
        return rd_err(o, "ENOENT", "no package \"%s\"", q->argv[2]);
    }
    rd_out_printf(o, "OK\n#dependent\n");
    for (i = 0; i < n; i++) {
        rd_out_cell(o, list[i]->name, 1);
    }
    repolib_graph_records_free(list);
    repolib_graph_destroy(g);
    repolib_repository_destroy(r);
    return 0;
}

static int cmd_graph_like(rd_req_t *q, rd_out_t *o, int summary)
{
    rd_repo_t *repo = rd_need_repo(q, o, 1);
    repolib_repository_t *r = NULL;
    repolib_dependency_graph_t *g = NULL;
    repolib_summary_t *s = NULL;
    char *data = NULL;
    size_t size = 0;
    int rc;

    if (!repo) {
        return -1;
    }
    rc = rd_repo_build(repo, 0, &r);
    if (rc == REPOLIB_OK) {
        rc = repolib_graph_build(r, &g);
    }
    if (rc == REPOLIB_OK && summary) {
        rc = repolib_summary_build(r, g, &s);
        if (rc == REPOLIB_OK) {
            rc = repolib_summary_render(repo->module->parser, s, NULL, &size, &data);
        }
    } else if (rc == REPOLIB_OK) {
        rc = repolib_graph_render(repo->module->parser, g, q->argc > 2 ? q->argv[2] : NULL,
                                  &size, &data);
    }
    if (rc != REPOLIB_OK) {
        rd_err(o, rc == REPOLIB_ERR_NOT_IMPLEMENTED ? "ENOTSUP" : "EIO", "%s",
               repolib_strerror(rc));
    } else {
        rd_out_printf(o, "OK\n%.*s", (int)size, data ? data : "");
        if (size && data[size - 1] != '\n') {
            rd_out_printf(o, "\n");
        }
    }
    repolib_render_free(data);
    repolib_summary_destroy(s);
    repolib_graph_destroy(g);
    repolib_repository_destroy(r);
    return rc == REPOLIB_OK ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* jobs                                                                */
/* ------------------------------------------------------------------ */

static void rd_job_row(rd_out_t *o, const rd_job_t *j)
{
    rd_out_printf(o, "%llu\t%s\t", j->id, rd_job_kind_str(j->kind));
    rd_out_cell(o, j->repo_name, 0);
    rd_out_printf(o, "%s\t", rd_job_state_str(j->state));
    rd_out_cell(o, j->peer, 0);
    rd_out_printf(o, "%lld\t%lld\t%lld\t", j->created / 1000,
                  j->started ? j->started / 1000 : 0, j->finished ? j->finished / 1000 : 0);
    rd_out_printf(o, "%lld\t", j->finished && j->started ? j->finished - j->started : 0);
    rd_out_cell(o, j->nargs > 1 && j->kind == RD_JOB_REGISTER ? j->args[1]
                   : j->nargs > 0 && j->kind != RD_JOB_REGISTER ? j->args[0] : "",
                0);
    rd_out_cell(o, j->state == RD_JOB_FAILED && j->code ? j->code : "", 0);
    rd_out_cell(o, j->message ? j->message : "", 1);
}

#define RD_JOB_HEADER                                                                       \
    "#id\tkind\trepository\tstate\tpeer\tcreated\tstarted\tfinished\tduration_ms\ttarget\t" \
    "code\tmessage\n"

/* JOBS [repo|*]: queued/running jobs and the recent history. */
static int cmd_jobs(rd_req_t *q, rd_out_t *o)
{
    const char *only = q->argc > 1 && strcmp(q->argv[1], "*") ? q->argv[1] : NULL;
    const rd_job_t *j;

    rd_out_printf(o, "OK\n" RD_JOB_HEADER);
    pthread_mutex_lock(&q->d->mu);
    for (j = q->d->jobs; j; j = j->next) {
        if (only && strcmp(j->repo_name, only)) {
            continue;
        }
        rd_job_row(o, j);
    }
    pthread_mutex_unlock(&q->d->mu);
    return 0;
}

/* JOB <id> [wait] */
static int cmd_job(rd_req_t *q, rd_out_t *o)
{
    unsigned long long id = 0;
    const rd_job_t *j;

    if (q->argc < 2 || rc_parse_uint(q->argv[1], &id) != 0) {
        return rd_err(o, "EINVAL", "usage: JOB <id> [wait]");
    }
    if (q->argc > 2 && !strcmp(q->argv[2], "wait")) {
        rd_job_wait(q->d, id, NULL, NULL, NULL, NULL);
    }
    pthread_mutex_lock(&q->d->mu);
    for (j = q->d->jobs; j && j->id != id; j = j->next) {
    }
    if (!j) {
        pthread_mutex_unlock(&q->d->mu);
        return rd_err(o, "ENOENT", "no job %llu (finished jobs are kept for a while only)", id);
    }
    rd_out_printf(o, "OK %s\n#key\tvalue\nid\t%llu\nkind\t%s\nrepository\t", rd_job_state_str(j->state),
                  j->id, rd_job_kind_str(j->kind));
    rd_out_cell(o, j->repo_name, 1);
    rd_out_printf(o, "state\t%s\n", rd_job_state_str(j->state));
    rd_out_cell(o, "peer", 0);
    rd_out_cell(o, j->peer, 1);
    rd_out_printf(o, "created\t%lld\nstarted\t%lld\nfinished\t%lld\n", j->created / 1000,
                  j->started / 1000, j->finished / 1000);
    if (j->code) {
        rd_out_printf(o, "code\t%s\n", j->code);
    }
    if (j->message) {
        rd_out_cell(o, "message", 0);
        rd_out_cell(o, j->message, 1);
    }
    if (j->body && j->state == RD_JOB_DONE) {
        /* the job's own key/value result, e.g. name/version/path of an upload */
        const char *p = j->body;
        if (!strncmp(p, "#key\tvalue\n", 11)) {
            p += 11;
        }
        rd_out_printf(o, "%s", p);
    }
    pthread_mutex_unlock(&q->d->mu);
    return 0;
}

/* ------------------------------------------------------------------ */
/* mutations: become jobs                                              */
/* ------------------------------------------------------------------ */

/* UPLOAD <repo> <filename> <size> [force] [async] + bytes */
static int cmd_upload(rd_req_t *q, rd_out_t *o)
{
    rd_repo_t *repo;
    unsigned long long size = 0;
    int force = rd_take_flag(q, 4, "force");
    int async = rd_take_flag(q, 4, "async");
    char *incoming = NULL;
    char *tmp = NULL;
    char **args;
    unsigned long long id;
    int tfd;

    if (q->argc < 4 || rc_parse_uint(q->argv[3], &size) != 0) {
        return rd_err(o, "EINVAL", "usage: UPLOAD <repo> <filename> <size> [force] [async]");
    }
    repo = rd_repo_get(q->d, q->argv[1]);
    if (!repo) {
        return rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[1]);
    }
    q->repo = repo;
    if (size > q->cfg->max_upload) {
        return rd_err(o, "ETOOBIG", "upload of %llu bytes exceeds max_upload %llu", size,
                      q->cfg->max_upload);
    }
    /* stage below the repository (same filesystem, hidden from the scanner);
     * streaming does not touch the repository runtime at all */
    if (asprintf(&incoming, "%s/.incoming", repo->cfg.path) < 0 ||
        asprintf(&tmp, "%s/upload-XXXXXX", incoming) < 0) {
        free(incoming);
        return rd_err(o, "EIO", "out of memory");
    }
    rd_mkdirs(incoming, 0700);
    free(incoming);
    tfd = mkostemp(tmp, O_CLOEXEC);
    if (tfd < 0) {
        rd_err(o, "EIO", "cannot create staging file: %s", strerror(errno));
        free(tmp);
        return -1;
    }
    if (rc_copy_fd(q->fd, tfd, size) != 0) {
        close(tfd);
        unlink(tmp);
        free(tmp);
        return rd_err(o, "EIO", "upload interrupted");
    }
    if (fsync(tfd) != 0 || close(tfd) != 0) {
        unlink(tmp);
        free(tmp);
        return rd_err(o, "EIO", "cannot write staging file");
    }
    args = (char **)calloc(3, sizeof(char *));
    if (!args || !(args[1] = strdup(q->argv[2])) || !(args[2] = strdup(force ? "force" : ""))) {
        if (args) {
            free(args[1]);
        }
        free(args);
        unlink(tmp);
        free(tmp);
        return rd_err(o, "EIO", "out of memory");
    }
    args[0] = tmp;   /* the runner owns and removes the staging file */
    id = rd_job_submit(q->d, RD_JOB_REGISTER, repo, args, 3, q->peer);
    if (!id) {
        unlink(tmp);
    }
    return rd_reply_job(q, o, id, async);
}

/* VERB <repo> args... -> job with args after the repository */
static int rd_repo_job(rd_req_t *q, rd_out_t *o, rd_job_kind_t kind, size_t min_args,
                       const char *usage)
{
    rd_repo_t *repo;
    int async = rd_take_flag(q, 2, "async");
    char **args;
    unsigned long long id;

    if (q->argc < 2 + min_args) {
        return rd_err(o, "EINVAL", "usage: %s", usage);
    }
    repo = rd_repo_get(q->d, q->argv[1]);
    if (!repo) {
        return rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[1]);
    }
    q->repo = repo;
    args = rd_args_dup(q->argv + 2, q->argc - 2);
    if (!args) {
        return rd_err(o, "EIO", "out of memory");
    }
    id = rd_job_submit(q->d, kind, repo, args, q->argc - 2, q->peer);
    return rd_reply_job(q, o, id, async);
}

static int cmd_delete(rd_req_t *q, rd_out_t *o)
{
    return rd_repo_job(q, o, RD_JOB_DELETE, 1, "DELETE <repo> <name> [version]");
}

static int cmd_disable(rd_req_t *q, rd_out_t *o)
{
    return rd_repo_job(q, o, RD_JOB_DISABLE, 2, "DISABLE <repo> <name> <version>");
}

static int cmd_enable(rd_req_t *q, rd_out_t *o)
{
    return rd_repo_job(q, o, RD_JOB_ENABLE, 2, "ENABLE <repo> <name> <version>");
}

static int cmd_alias(rd_req_t *q, rd_out_t *o)
{
    return rd_repo_job(q, o, RD_JOB_ALIAS, 3, "ALIAS <repo> <name> <alias> <version>");
}

static int cmd_unalias(rd_req_t *q, rd_out_t *o)
{
    return rd_repo_job(q, o, RD_JOB_UNALIAS, 2, "UNALIAS <repo> <name> <alias>");
}

/* EDIT <repo> <name> <version> key=value... [async]: rewrite package metadata */
static int cmd_edit(rd_req_t *q, rd_out_t *o)
{
    size_t i;

    if (q->argc < 5) {
        return rd_err(o, "EINVAL", "usage: EDIT <repo> <name> <version> key=value... [async]");
    }
    for (i = 4; i < q->argc; i++) {
        const char *eq = strchr(q->argv[i], '=');
        char *key;
        int ok;

        if (!strcmp(q->argv[i], "async")) {
            continue;
        }
        if (!eq) {
            return rd_err(o, "EINVAL", "expected key=value, got \"%s\"", q->argv[i]);
        }
        key = strndup(q->argv[i], (size_t)(eq - q->argv[i]));
        ok = key && rd_edit_key_valid(key);
        if (!ok) {
            rd_err(o, "EINVAL",
                   "\"%s\" is not editable (version, summary, description, license, vendor, "
                   "url, packager, maintainer, group, section, requires, provides, conflicts, "
                   "obsoletes, recommends, suggests, supplements, enhances, replaces, breaks, "
                   "optional)", key ? key : "?");
            free(key);
            return -1;
        }
        free(key);
    }
    return rd_repo_job(q, o, RD_JOB_EDIT, 3,
                       "EDIT <repo> <name> <version> key=value... [async]");
}

/* ------------------------------------------------------------------ */
/* disk usage                                                          */
/* ------------------------------------------------------------------ */

typedef struct rd_usage {
    unsigned long long packages;  /* pool/ and blobs/ (docker layers) */
    unsigned long long metadata;  /* everything rendered */
    unsigned long long staging;   /* .incoming/ */
    unsigned long long files;
    dev_t *devs;                  /* hard links counted once */
    ino_t *inos;
    size_t nlinks;
} rd_usage_t;

static int rd_usage_seen(rd_usage_t *u, const struct stat *st)
{
    size_t i;
    dev_t *gd;
    ino_t *gi;

    if (st->st_nlink < 2) {
        return 0;
    }
    for (i = 0; i < u->nlinks; i++) {
        if (u->devs[i] == st->st_dev && u->inos[i] == st->st_ino) {
            return 1;
        }
    }
    gd = (dev_t *)realloc(u->devs, (u->nlinks + 1) * sizeof(dev_t));
    if (gd) {
        u->devs = gd;
    }
    gi = gd ? (ino_t *)realloc(u->inos, (u->nlinks + 1) * sizeof(ino_t)) : NULL;
    if (gi) {
        u->inos = gi;
        u->devs[u->nlinks] = st->st_dev;
        u->inos[u->nlinks] = st->st_ino;
        u->nlinks++;
    }
    return 0;
}

/* Allocated bytes below `dir` (st_blocks, symlinks not followed, one fs). */
static void rd_usage_walk(const char *dir, rd_usage_t *u)
{
    char *paths[2];
    FTS *fts;
    FTSENT *e;
    size_t base = strlen(dir);

    paths[0] = (char *)dir;
    paths[1] = NULL;
    fts = fts_open(paths, FTS_PHYSICAL | FTS_XDEV | FTS_NOCHDIR, NULL);
    if (!fts) {
        return;
    }
    while ((e = fts_read(fts)) != NULL) {
        unsigned long long bytes;
        const char *rel;

        if (e->fts_info == FTS_DP || e->fts_info == FTS_DNR || e->fts_info == FTS_ERR ||
            e->fts_info == FTS_NS || !e->fts_statp) {
            continue;
        }
        if (rd_usage_seen(u, e->fts_statp)) {
            continue;
        }
        bytes = (unsigned long long)e->fts_statp->st_blocks * 512ULL;
        rel = e->fts_path + (strlen(e->fts_path) > base ? base + 1 : base);
        if (!strncmp(rel, "pool", 4) || !strncmp(rel, "blobs", 5)) {
            u->packages += bytes;
        } else if (!strncmp(rel, ".incoming", 9)) {
            u->staging += bytes;
        } else {
            u->metadata += bytes;
        }
        if (e->fts_info == FTS_F) {
            u->files++;
        }
    }
    fts_close(fts);
}

/* USAGE [repo|*]: allocated space per repository and the free space of the
 * filesystem holding daemon.root (walks the tree: a client thread, never the
 * main thread). */
static int cmd_usage(rd_req_t *q, rd_out_t *o)
{
    const char *only = q->argc > 1 && strcmp(q->argv[1], "*") ? q->argv[1] : NULL;
    rd_daemon_t *d = q->d;
    struct statvfs vfs;
    char **names = NULL;
    char **paths = NULL;
    size_t n = 0;
    size_t i;
    rd_out_t rows;
    unsigned long long used = 0;
    int have_vfs;

    pthread_mutex_lock(&d->mu);
    names = (char **)calloc(d->nrepos ? d->nrepos : 1, sizeof(char *));
    paths = (char **)calloc(d->nrepos ? d->nrepos : 1, sizeof(char *));
    for (i = 0; names && paths && i < d->nrepos; i++) {
        if (only && strcmp(d->repos[i]->cfg.name, only)) {
            continue;
        }
        names[n] = strdup(d->repos[i]->cfg.name);
        paths[n] = strdup(d->repos[i]->cfg.path);
        n++;
    }
    pthread_mutex_unlock(&d->mu);
    if (!names || !paths) {
        free(names);
        free(paths);
        return rd_err(o, "EIO", "out of memory");
    }
    if (only && n == 0) {
        free(names);
        free(paths);
        return rd_err(o, "ENOENT", "no repository \"%s\"", only);
    }
    memset(&rows, 0, sizeof(rows));
    for (i = 0; i < n; i++) {
        rd_usage_t u;

        memset(&u, 0, sizeof(u));
        if (names[i] && paths[i]) {
            rd_usage_walk(paths[i], &u);
            used += u.packages + u.metadata + u.staging;
            rd_out_cell(&rows, names[i], 0);
            rd_out_cell(&rows, paths[i], 0);
            rd_out_printf(&rows, "%llu\t%llu\t%llu\t%llu\t%llu\n",
                          u.packages + u.metadata + u.staging, u.packages, u.metadata, u.staging,
                          u.files);
        }
        free(u.devs);
        free(u.inos);
        free(names[i]);
        free(paths[i]);
    }
    free(names);
    free(paths);
    have_vfs = statvfs(q->cfg->root, &vfs) == 0;
    rd_out_printf(o, "OK used=%llu size=%llu free=%llu avail=%llu\n"
                     "#repository\tpath\tbytes\tpackages\tmetadata\tstaging\tfiles\n%.*s",
                  used,
                  have_vfs ? (unsigned long long)vfs.f_blocks * vfs.f_frsize : 0ULL,
                  have_vfs ? (unsigned long long)vfs.f_bfree * vfs.f_frsize : 0ULL,
                  have_vfs ? (unsigned long long)vfs.f_bavail * vfs.f_frsize : 0ULL,
                  (int)rows.len, rows.data ? rows.data : "");
    free(rows.data);
    return 0;
}

/* ------------------------------------------------------------------ */
/* migration between repositories                                      */
/* ------------------------------------------------------------------ */

typedef struct rd_mig_item {
    char *name;
    char *version;              /* pool version directory in the source */
    char *file;
    char *staging;              /* exported copy below <dst>/.incoming */
    unsigned long long job;
    int ok;
    char *code;
    char *message;
} rd_mig_item_t;

static void rd_mig_free(rd_mig_item_t *it, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (it[i].staging) {
            unlink(it[i].staging);
        }
        free(it[i].name);
        free(it[i].version);
        free(it[i].file);
        free(it[i].staging);
        free(it[i].code);
        free(it[i].message);
    }
    free(it);
}

/* Write the stored package `e` of `src` as one uploadable file below the
 * staging directory of `dst` (module fflush: a copy of the file, or the
 * module's export, e.g. a docker image archive built from the layer store). */
static char *rd_mig_export(rd_repo_t *src, rd_repo_t *dst, const rd_entry_t *e, char **err)
{
    char *abs = NULL;
    char *incoming = NULL;
    char *tmp = NULL;
    package_t pkg;
    int fd;
    int rc;

    memset(&pkg, 0, sizeof(pkg));
    if (asprintf(&abs, "%s/%s", src->cfg.path, e->relpath) < 0 ||
        asprintf(&incoming, "%s/.incoming", dst->cfg.path) < 0 ||
        asprintf(&tmp, "%s/migrate-XXXXXX", incoming) < 0) {
        free(abs);
        free(incoming);
        *err = strdup("out of memory");
        return NULL;
    }
    rd_mkdirs(incoming, 0700);
    free(incoming);
    fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) {
        if (asprintf(err, "cannot create staging file: %s", strerror(errno)) < 0) {
            *err = NULL;
        }
        free(abs);
        free(tmp);
        return NULL;
    }
    close(fd);
    pkg = packlib_package_fload(src->module->parser, abs);
    rc = pkg.name && *pkg.name ? packlib_package_fflush(src->module->parser, &pkg, tmp)
                               : PACKLIB_ERR_PARSE;
    packlib_package_destroy(&pkg);
    if (rc != PACKLIB_OK) {
        if (asprintf(err, "cannot export %s: %s", e->relpath, packlib_strerror(rc)) < 0) {
            *err = NULL;
        }
        unlink(tmp);
        free(tmp);
        tmp = NULL;
    }
    free(abs);
    return tmp;
}

static int rd_mig_wanted(rd_repo_t *repo, const rd_entry_t *e, const char *name,
                         const char *version)
{
    size_t k;

    if (!e->valid || (strcmp(e->dir_name, name) && strcmp(e->pkg.name, name))) {
        return 0;
    }
    if (!version) {
        return !e->disabled;
    }
    if (!strcmp(e->dir_version, version)) {
        return 1;
    }
    for (k = 0; k < repo->naliases; k++) {
        if (!strcmp(repo->aliases[k].name, e->dir_name) &&
            !strcmp(repo->aliases[k].alias, version) &&
            !strcmp(repo->aliases[k].version, e->dir_version)) {
            return 1;
        }
    }
    return 0;
}

/* MIGRATE <src> <dst> <name> [version|alias|*] [move] [force]
 * Copies (move: and then deletes) package versions between two repositories
 * of the same format. Each version is registered in <dst> by an ordinary
 * register job; with `move` a version is deleted from <src> only after its
 * registration succeeded. Disabled versions are skipped unless named. */
static int cmd_migrate(rd_req_t *q, rd_out_t *o)
{
    int move = rd_take_flag(q, 4, "move");
    int force = rd_take_flag(q, 4, "force");
    rd_repo_t *src;
    rd_repo_t *dst = NULL;
    rd_mig_item_t *items = NULL;
    const char *version;
    size_t n = 0;
    size_t i;
    size_t ok = 0;
    char *err = NULL;
    rd_out_t rows;

    (void)rd_take_flag(q, 4, "async"); /* a migration always reports per version */
    if (q->argc < 4) {
        return rd_err(o, "EINVAL",
                      "usage: MIGRATE <src> <dst> <name> [version|alias|*] [move] [force]");
    }
    if (!strcmp(q->argv[1], q->argv[2])) {
        return rd_err(o, "EINVAL", "source and destination are the same repository");
    }
    version = q->argc > 4 && strcmp(q->argv[4], "*") ? q->argv[4] : NULL;
    if (!repolib_storage_name_valid(q->argv[3]) ||
        (version && !repolib_storage_version_valid(version))) {
        return rd_err(o, "EINVAL", "invalid package name or version");
    }
    dst = rd_repo_get(q->d, q->argv[2]);
    if (!dst) {
        return rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[2]);
    }
    src = rd_need_repo(q, o, 1);
    if (!src) {
        rd_repo_put(q->d, dst);
        return -1;
    }
    if (strcmp(src->cfg.format, dst->cfg.format)) {
        rd_repo_put(q->d, dst);
        return rd_err(o, "EINVAL", "cannot migrate %s packages into a %s repository",
                      src->cfg.format, dst->cfg.format);
    }
    /* export under the source read lock; the destination is not locked here */
    for (i = 0; i < src->nentries; i++) {
        const rd_entry_t *e = &src->entries[i];
        rd_mig_item_t *grown;

        if (!rd_mig_wanted(src, e, q->argv[3], version)) {
            continue;
        }
        grown = (rd_mig_item_t *)realloc(items, (n + 1) * sizeof(*items));
        if (!grown) {
            err = strdup("out of memory");
            break;
        }
        items = grown;
        memset(&items[n], 0, sizeof(items[n]));
        items[n].name = strdup(e->dir_name);
        items[n].version = strdup(e->dir_version);
        items[n].file = strdup(e->file);
        n++;
        if (!items[n - 1].name || !items[n - 1].version || !items[n - 1].file) {
            err = strdup("out of memory");
            break;
        }
        items[n - 1].staging = rd_mig_export(src, dst, e, &err);
        if (!items[n - 1].staging) {
            break;
        }
    }
    pthread_rwlock_unlock(&src->lock);
    q->locked = 0;
    if (err || n == 0) {
        rd_mig_free(items, n);
        rd_repo_put(q->d, dst);
        if (n == 0 && !err) {
            return rd_err(o, "ENOENT", "no %s%s%s of \"%s\" in %s", version ? "version " : "",
                          version ? version : "enabled versions", "", q->argv[3], q->argv[1]);
        }
        rd_err(o, "EIO", "%s", err ? err : "export failed");
        free(err);
        return -1;
    }
    /* register everything in the destination: one batch, one render */
    for (i = 0; i < n; i++) {
        char **args = (char **)calloc(3, sizeof(char *));

        if (!args || !(args[0] = strdup(items[i].staging)) || !(args[1] = strdup(items[i].file)) ||
            !(args[2] = strdup(force ? "force" : ""))) {
            if (args) {
                free(args[0]);
                free(args[1]);
            }
            free(args);
            continue;
        }
        /* the runner owns and removes the staging file from now on */
        free(items[i].staging);
        items[i].staging = NULL;
        items[i].job = rd_job_submit(q->d, RD_JOB_REGISTER, dst, args, 3, q->peer);
    }
    for (i = 0; i < n; i++) {
        int state = 0;
        char *code = NULL;
        char *message = NULL;
        char *body = NULL;

        if (!items[i].job) {
            items[i].message = strdup("not queued");
            continue;
        }
        if (rd_job_wait(q->d, items[i].job, &state, &code, &message, &body) == 0) {
            items[i].ok = 1;
            items[i].message = strdup(move ? "moved" : "copied");
        } else {
            items[i].code = strdup(code ? code : "EIO");
            items[i].message = strdup(message ? message : "failed");
        }
        free(code);
        free(message);
        free(body);
    }
    /* move: drop a source version once every file of it arrived */
    if (move) {
        for (i = 0; i < n; i++) {
            size_t k;
            int all = 1;
            int first = 1;
            char **args;
            unsigned long long id;
            int state = 0;
            char *code = NULL;
            char *message = NULL;

            for (k = 0; k < n; k++) {
                if (!strcmp(items[k].name, items[i].name) &&
                    !strcmp(items[k].version, items[i].version)) {
                    all &= items[k].ok;
                    if (k < i) {
                        first = 0;
                    }
                }
            }
            if (!all || !first) {
                continue;
            }
            args = (char **)calloc(2, sizeof(char *));
            if (!args || !(args[0] = strdup(items[i].name)) ||
                !(args[1] = strdup(items[i].version))) {
                if (args) {
                    free(args[0]);
                }
                free(args);
                continue;
            }
            id = rd_job_submit(q->d, RD_JOB_DELETE, src, args, 2, q->peer);
            if (!id || rd_job_wait(q->d, id, &state, &code, &message, NULL) != 0) {
                for (k = i; k < n; k++) {
                    if (!strcmp(items[k].name, items[i].name) &&
                        !strcmp(items[k].version, items[i].version)) {
                        free(items[k].message);
                        if (asprintf(&items[k].message, "copied; source not deleted: %s",
                                     message ? message : "failed") < 0) {
                            items[k].message = NULL;
                        }
                    }
                }
            }
            free(code);
            free(message);
        }
    }
    memset(&rows, 0, sizeof(rows));
    for (i = 0; i < n; i++) {
        ok += items[i].ok ? 1u : 0u;
        rd_out_cell(&rows, items[i].name, 0);
        rd_out_cell(&rows, items[i].version, 0);
        rd_out_cell(&rows, items[i].file, 0);
        rd_out_printf(&rows, "%s\t%s\t%s\t", q->argv[1], q->argv[2], items[i].ok ? "ok" : "failed");
        rd_out_cell(&rows, items[i].message ? items[i].message : "", 1);
    }
    rd_log(RD_LOG_INFO, "%s -> %s: %s %s: %zu of %zu %s by %s", q->argv[1], q->argv[2], q->argv[3],
           version ? version : "*", ok, n, move ? "moved" : "copied", q->peer);
    if (ok == n) {
        rd_out_printf(o, "OK %s %zu\n#name\tversion\tfile\tfrom\tto\tstate\tmessage\n%.*s",
                      move ? "moved" : "copied", n, (int)rows.len, rows.data ? rows.data : "");
    } else {
        /* ERR carries no body: name the failures in the message */
        rd_out_t why;

        memset(&why, 0, sizeof(why));
        for (i = 0; i < n; i++) {
            if (!items[i].ok) {
                rd_out_printf(&why, "%s%s %s: %s", why.len ? "; " : "", items[i].name,
                              items[i].version, items[i].message ? items[i].message : "failed");
            }
        }
        /* nothing migrated and one cause: keep its code (EEXIST, EPARSE, ...) */
        const char *code = ok ? "EPARTIAL" : NULL;

        for (i = 0; !ok && i < n; i++) {
            const char *c = items[i].code ? items[i].code : "EIO";
            code = !code || !strcmp(code, c) ? c : "EIO";
        }
        rd_err(o, code ? code : "EIO", "%zu of %zu migrated; %.*s", ok, n, (int)why.len,
               why.data ? why.data : "");
        free(why.data);
    }
    free(rows.data);
    rd_mig_free(items, n);
    rd_repo_put(q->d, dst);
    return ok == n ? 0 : -1;
}

/* RENDER [repo|*] [full] [async] */
/* One job of `kind` per selected repository (argv[1]: name or "*"). */
static int rd_each_repo_job(rd_req_t *q, rd_out_t *o, rd_job_kind_t kind, const char *arg,
                            int async, const char *done)
{
    rd_daemon_t *d = q->d;
    int all = q->argc < 2 || !strcmp(q->argv[1], "*");
    rd_repo_t **list = NULL;
    unsigned long long *ids = NULL;
    size_t n = 0;
    size_t i;
    int failed = 0;

    pthread_mutex_lock(&d->mu);
    list = (rd_repo_t **)calloc(d->nrepos ? d->nrepos : 1, sizeof(*list));
    for (i = 0; list && i < d->nrepos; i++) {
        if (all || !strcmp(d->repos[i]->cfg.name, q->argv[1])) {
            list[n] = d->repos[i];
            list[n]->refs++;
            n++;
        }
    }
    pthread_mutex_unlock(&d->mu);
    ids = (unsigned long long *)calloc(n ? n : 1, sizeof(*ids));
    if (!list || !ids) {
        free(list);
        free(ids);
        return rd_err(o, "EIO", "out of memory");
    }
    if (!all && !n) {
        free(list);
        free(ids);
        return rd_err(o, "ENOENT", "no repository \"%s\"", q->argv[1]);
    }
    for (i = 0; i < n; i++) {
        char **args = NULL;
        size_t nargs = 0;
        if (arg) {
            args = (char **)calloc(1, sizeof(char *));
            if (args && (args[0] = strdup(arg)) != NULL) {
                nargs = 1;
            }
        }
        ids[i] = rd_job_submit(d, kind, list[i], args, nargs, q->peer);
    }
    if (async) {
        rd_out_printf(o, "OK queued %zu\n#repository\tjob\n", n);
        for (i = 0; i < n; i++) {
            rd_out_printf(o, "%s\t%llu\n", list[i]->cfg.name, ids[i]);
        }
    } else {
        char *first_error = NULL;
        for (i = 0; i < n; i++) {
            char *code = NULL;
            char *message = NULL;
            if (rd_job_wait(d, ids[i], NULL, &code, &message, NULL) != 0) {
                failed++;
                if (!first_error && asprintf(&first_error, "%s: %s", list[i]->cfg.name,
                                             message ? message : "failed") < 0) {
                    first_error = NULL;
                }
            }
            free(code);
            free(message);
        }
        if (failed) {
            rd_err(o, "EIO", "%s", first_error ? first_error : "failed");
        } else {
            rd_out_printf(o, "OK %s %zu\n", done, n);
        }
        free(first_error);
    }
    for (i = 0; i < n; i++) {
        rd_repo_put(d, list[i]);
    }
    free(list);
    free(ids);
    return failed ? -1 : 0;
}

static int cmd_render(rd_req_t *q, rd_out_t *o)
{
    int full = rd_take_flag(q, 1, "full");
    int async = rd_take_flag(q, 1, "async");

    return rd_each_repo_job(q, o, RD_JOB_RENDER, full ? "full" : NULL, async, "rendered");
}

/* LOAD [repo|*] [auto|metadata|pool] [async]: re-derive the records now
 * (e.g. a full pool check after a fast start from metadata). */
static int cmd_load(rd_req_t *q, rd_out_t *o)
{
    int async = rd_take_flag(q, 1, "async");
    const char *mode = q->argc > 2 ? q->argv[2] : "auto";

    if (q->argc > 3 || rd_start_parse(mode) < 0) {
        return rd_err(o, "EINVAL", "usage: LOAD [repo|*] [auto|metadata|pool] [async]");
    }
    return rd_each_repo_job(q, o, RD_JOB_LOAD, mode, async, "loaded");
}

static int rd_daemon_job(rd_req_t *q, rd_out_t *o, rd_job_kind_t kind, size_t first)
{
    char **args = rd_args_dup(q->argv + first, q->argc - first);
    unsigned long long id;

    if (!args) {
        return rd_err(o, "EIO", "out of memory");
    }
    id = rd_job_submit(q->d, kind, NULL, args, q->argc - first, q->peer);
    return rd_reply_job(q, o, id, 0);
}

static int cmd_reload(rd_req_t *q, rd_out_t *o)
{
    return rd_daemon_job(q, o, RD_JOB_RELOAD, q->argc);
}

static int cmd_repo_create(rd_req_t *q, rd_out_t *o)
{
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: REPO-CREATE <name> <format> [key=value...]");
    }
    return rd_daemon_job(q, o, RD_JOB_REPO_CREATE, 1);
}

/* GROUP-SET <repo> <id> key=value...: create or change a group (writes
 * <repository_dir>/<repo>.groups.conf, then reloads; meta groups re-render) */
static int cmd_group_set(rd_req_t *q, rd_out_t *o)
{
    if (q->argc < 3) {
        return rd_err(o, "EINVAL",
                      "usage: GROUP-SET <repo> <id> [type=meta|semantic] [name=..] "
                      "[description=..] [packages=a b] [add=a b] [remove=a b] [version=..]");
    }
    return rd_daemon_job(q, o, RD_JOB_GROUP_SET, 1);
}

static int cmd_group_delete(rd_req_t *q, rd_out_t *o)
{
    if (q->argc < 3) {
        return rd_err(o, "EINVAL", "usage: GROUP-DELETE <repo> <id>");
    }
    return rd_daemon_job(q, o, RD_JOB_GROUP_DELETE, 1);
}

static int cmd_repo_delete(rd_req_t *q, rd_out_t *o)
{
    if (q->argc < 2) {
        return rd_err(o, "EINVAL", "usage: REPO-DELETE <name> [purge]");
    }
    return rd_daemon_job(q, o, RD_JOB_REPO_DELETE, 1);
}

/* ------------------------------------------------------------------ */
/* status (also answered by the main thread)                           */
/* ------------------------------------------------------------------ */

char *rd_status_text(rd_daemon_t *d, int ping)
{
    rd_out_t o;
    size_t i;
    size_t loading = 0;
    size_t failed = 0;
    const char *state;

    memset(&o, 0, sizeof(o));
    pthread_mutex_lock(&d->mu);
    for (i = 0; i < d->nrepos; i++) {
        loading += d->repos[i]->state == RD_REPO_LOADING;
        failed += d->repos[i]->state == RD_REPO_ERROR;
    }
    state = d->stopping ? "stopping" : loading ? "loading" : d->exclusive ? "reloading"
                                                                             : "running";
    if (ping) {
        rd_out_printf(&o, "OK pong\n#key\tvalue\nstate\t%s\nuptime\t%lld\njobs.queued\t%zu\n"
                          "jobs.running\t%zu\n",
                      state, (rd_now_ms() - d->started) / 1000, d->jobs_queued,
                      d->jobs_running);
        pthread_mutex_unlock(&d->mu);
        return o.failed ? (free(o.data), NULL) : o.data;
    }
    rd_out_printf(&o, "OK %s\n#key\tvalue\n", state);
    rd_out_printf(&o, "state\t%s\nversion\t%s\npid\t%ld\nuptime\t%lld\n", state,
                  REPOCTLD_VERSION, (long)getpid(), (rd_now_ms() - d->started) / 1000);
    rd_out_printf(&o, "workers\t%zu\nclients\t%zu\n", d->nrunners, d->clients);
    rd_out_printf(&o, "jobs.queued\t%zu\njobs.running\t%zu\njobs.done\t%llu\njobs.failed\t%llu\n",
                  d->jobs_queued, d->jobs_running, d->jobs_done, d->jobs_failed);
    rd_out_printf(&o, "repositories\t%zu\nrepositories.loading\t%zu\nrepositories.error\t%zu\n",
                  d->nrepos, loading, failed);
    for (i = 0; i < d->nrepos; i++) {
        const rd_repo_t *r = d->repos[i];
        size_t queued = 0;
        const rd_job_t *j;

        for (j = d->jobs; j; j = j->next) {
            queued += j->repo == r && (j->state == RD_JOB_QUEUED || j->state == RD_JOB_RUNNING);
        }
        rd_out_printf(&o, "repo.%s\t%s%s packages=%zu versions=%zu jobs=%zu\n", r->cfg.name,
                      rd_repo_state_str(r->state), r->busy ? ",busy" : "",
                      __atomic_load_n(&r->count_names, __ATOMIC_RELAXED),
                      __atomic_load_n(&r->count_files, __ATOMIC_RELAXED), queued);
    }
    pthread_mutex_unlock(&d->mu);
    if (o.failed) {
        free(o.data);
        return NULL;
    }
    return o.data;
}

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

int rd_peer_allowed(const rd_config_t *cfg, uid_t uid, gid_t gid)
{
    struct passwd pw;
    struct passwd *res = NULL;
    char *buf;
    long bufsize = sysconf(_SC_GETPW_R_SIZE_MAX);
    size_t i;
    int allowed = 0;

    if (uid == 0 || uid == geteuid()) {
        return 1;
    }
    if (!cfg->nallow_users && !cfg->nallow_groups) {
        return 1; /* access is controlled by the socket file mode/group */
    }
    if (bufsize < 16384) {
        bufsize = 16384;
    }
    buf = (char *)malloc((size_t)bufsize);
    if (!buf) {
        return 0;
    }
    if (getpwuid_r(uid, &pw, buf, (size_t)bufsize, &res) == 0 && res) {
        for (i = 0; i < cfg->nallow_users && !allowed; i++) {
            allowed = !strcmp(cfg->allow_users[i], pw.pw_name);
        }
        if (!allowed && cfg->nallow_groups) {
            int ng = 64;
            gid_t *groups = (gid_t *)malloc((size_t)ng * sizeof(gid_t));

            if (groups && getgrouplist(pw.pw_name, gid, groups, &ng) < 0) {
                gid_t *grown = (gid_t *)realloc(groups, (size_t)ng * sizeof(gid_t));
                groups = grown;
                if (groups && getgrouplist(pw.pw_name, gid, groups, &ng) < 0) {
                    ng = 0;
                }
            }
            for (i = 0; groups && i < cfg->nallow_groups && !allowed; i++) {
                struct group gr;
                struct group *gres = NULL;
                char *gbuf = (char *)malloc(16384);
                int k;

                if (gbuf && getgrnam_r(cfg->allow_groups[i], &gr, gbuf, 16384, &gres) == 0 &&
                    gres) {
                    for (k = 0; k < ng && !allowed; k++) {
                        allowed = groups[k] == gr.gr_gid;
                    }
                }
                free(gbuf);
            }
            free(groups);
        }
    }
    free(buf);
    return allowed;
}

typedef int (*rd_cmd_fn)(rd_req_t *, rd_out_t *);

static int cmd_graph(rd_req_t *q, rd_out_t *o)
{
    return cmd_graph_like(q, o, 0);
}

static int cmd_summary(rd_req_t *q, rd_out_t *o)
{
    return cmd_graph_like(q, o, 1);
}

static int cmd_help(rd_req_t *q, rd_out_t *o);

typedef struct rd_cmd {
    const char *verb;
    rd_cmd_fn fn;
    const char *usage;
} rd_cmd_t;

static const rd_cmd_t rd_cmds[] = {
    { "PING", cmd_ping, "PING" },
    { "STATUS", cmd_status, "STATUS" },
    { "INFO", cmd_info, "INFO" },
    { "HELP", cmd_help, "HELP" },
    { "REPOS", cmd_repos, "REPOS" },
    { "USAGE", cmd_usage, "USAGE [repo|*]" },
    { "REPO", cmd_repo, "REPO <repo>" },
    { "NAMES", cmd_names, "NAMES <repo> [pattern] [offset] [limit] [group]" },
    { "GROUPS", cmd_groups, "GROUPS <repo>" },
    { "LIST", cmd_list, "LIST <repo> [name]" },
    { "SHOW", cmd_show, "SHOW <repo> <name> [version|alias] [file]" },
    { "FILES", cmd_files, "FILES <repo> <name> [version]" },
    { "UPLOAD", cmd_upload, "UPLOAD <repo> <filename> <size> [force] [async] + <size> bytes" },
    { "DELETE", cmd_delete, "DELETE <repo> <name> [version] [async]" },
    { "DISABLE", cmd_disable, "DISABLE <repo> <name> <version> [async]" },
    { "ENABLE", cmd_enable, "ENABLE <repo> <name> <version> [async]" },
    { "ALIAS", cmd_alias, "ALIAS <repo> <name> <alias> <version> [async]" },
    { "UNALIAS", cmd_unalias, "UNALIAS <repo> <name> <alias> [async]" },
    { "EDIT", cmd_edit, "EDIT <repo> <name> <version> key=value... [async]" },
    { "MIGRATE", cmd_migrate, "MIGRATE <src> <dst> <name> [version|alias|*] [move] [force]" },
    { "INCREMENT", cmd_increment, "INCREMENT <repo> <name> [major|minor|patch|release|auto]" },
    { "SEARCH", cmd_search, "SEARCH <repo|*> <pattern>" },
    { "DEPS", cmd_deps, "DEPS <repo> <name> [version]" },
    { "RDEPS", cmd_rdeps, "RDEPS <repo> <name>" },
    { "GRAPH", cmd_graph, "GRAPH <repo> [dot|text]" },
    { "SUMMARY", cmd_summary, "SUMMARY <repo>" },
    { "RENDER", cmd_render, "RENDER [repo|*] [full] [async]" },
    { "JOBS", cmd_jobs, "JOBS [repo|*]" },
    { "JOB", cmd_job, "JOB <id> [wait]" },
    { "RELOAD", cmd_reload, "RELOAD" },
    { "LOAD", cmd_load, "LOAD [repo|*] [auto|metadata|pool] [async]" },
    { "REPO-CREATE", cmd_repo_create, "REPO-CREATE <name> <format> [key=value...]" },
    { "REPO-DELETE", cmd_repo_delete, "REPO-DELETE <name> [purge]" },
    { "GROUP-SET", cmd_group_set,
      "GROUP-SET <repo> <id> [type=meta|semantic] [name=..] [description=..] [packages=..] "
      "[add=..] [remove=..] [version=..]" },
    { "GROUP-DELETE", cmd_group_delete, "GROUP-DELETE <repo> <id>" },
};

static int cmd_help(rd_req_t *q, rd_out_t *o)
{
    size_t i;

    (void)q;
    rd_out_printf(o, "OK\n#usage\n");
    for (i = 0; i < sizeof(rd_cmds) / sizeof(rd_cmds[0]); i++) {
        rd_out_printf(o, "%s\n", rd_cmds[i].usage);
    }
    return 0;
}

void rd_handle_request(rd_daemon_t *d, int fd, char **argv, size_t argc, uid_t uid, gid_t gid,
                       pid_t pid)
{
    rd_out_t o;
    rd_req_t q;
    size_t i;

    memset(&o, 0, sizeof(o));
    memset(&q, 0, sizeof(q));
    q.d = d;
    q.fd = fd;
    q.uid = uid;
    q.pid = pid;
    q.argv = argv;
    q.argc = argc;
    q.cfg = rd_cfg_get(d);
    if (asprintf(&q.peer, "uid=%ld pid=%ld", (long)uid, (long)pid) < 0) {
        q.peer = NULL;
    }
    if (!q.cfg) {
        rd_err(&o, "EBUSY", "daemon is stopping");
        goto send;
    }
    if (!rd_peer_allowed(q.cfg, uid, gid)) {
        rd_err(&o, "EPERM", "peer uid %ld is not allowed", (long)uid);
        rd_log(RD_LOG_WARN, "rejected connection from %s", q.peer ? q.peer : "?");
        goto send;
    }
    for (i = 0; i < sizeof(rd_cmds) / sizeof(rd_cmds[0]); i++) {
        if (!strcasecmp(rd_cmds[i].verb, q.argv[0])) {
            rd_log(RD_LOG_DEBUG, "%s: %s", q.peer ? q.peer : "?", rd_cmds[i].verb);
            rd_cmds[i].fn(&q, &o);
            break;
        }
    }
    if (i == sizeof(rd_cmds) / sizeof(rd_cmds[0])) {
        rd_err(&o, "EINVAL", "unknown command \"%s\" (try HELP)", q.argv[0]);
    }
send:
    /* release the repository before writing: a slow reader must not hold the lock */
    rd_release_repo(&q);
    if (o.failed) {
        o.len = 0;
        o.failed = 0;
        rd_out_printf(&o, "ERR EIO out of memory\n");
    }
    if (o.len) {
        (void)rc_write_all(fd, o.data, o.len);
    }
    rd_cfg_put(d, q.cfg);
    free(o.data);
    free(q.peer);
    rc_argv_free(q.argv, q.argc);   /* flags may have been removed from argv */
}
