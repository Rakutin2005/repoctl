#define _GNU_SOURCE
#include "repoctld.h"

#include "rc_proto.h"
#include "packlib/package/rewrite.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Job queue and runners.
 *
 * Every mutation is a job. Runners take all queued jobs of one repository
 * as a batch: the filesystem steps run in order, then the metadata is
 * rendered once. Readers are never blocked by a render: records are only
 * swapped under the repository write lock, which is held for pointer swaps.
 */

const char *rd_job_kind_str(rd_job_kind_t kind)
{
    switch (kind) {
    case RD_JOB_LOAD: return "load";
    case RD_JOB_REGISTER: return "register";
    case RD_JOB_DELETE: return "delete";
    case RD_JOB_DISABLE: return "disable";
    case RD_JOB_ENABLE: return "enable";
    case RD_JOB_ALIAS: return "alias";
    case RD_JOB_UNALIAS: return "unalias";
    case RD_JOB_RENDER: return "render";
    case RD_JOB_EDIT: return "edit";
    case RD_JOB_RELOAD: return "reload";
    case RD_JOB_REPO_CREATE: return "repo-create";
    case RD_JOB_REPO_DELETE: return "repo-delete";
    case RD_JOB_GROUP_SET: return "group-set";
    case RD_JOB_GROUP_DELETE: return "group-delete";
    }
    return "?";
}

const char *rd_job_state_str(rd_job_state_t state)
{
    switch (state) {
    case RD_JOB_QUEUED: return "queued";
    case RD_JOB_RUNNING: return "running";
    case RD_JOB_DONE: return "done";
    case RD_JOB_FAILED: return "failed";
    }
    return "?";
}

static int rd_job_exclusive(rd_job_kind_t kind)
{
    return kind == RD_JOB_RELOAD || kind == RD_JOB_REPO_CREATE || kind == RD_JOB_REPO_DELETE ||
           kind == RD_JOB_GROUP_SET || kind == RD_JOB_GROUP_DELETE;
}

static void rd_job_free(rd_job_t *j)
{
    size_t k;

    for (k = 0; k < j->nargs; k++) {
        free(j->args[k]);
    }
    free(j->args);
    free(j->repo_name);
    free(j->peer);
    free(j->code);
    free(j->message);
    free(j->body);
    free(j);
}

unsigned long long rd_job_submit(rd_daemon_t *d, rd_job_kind_t kind, rd_repo_t *repo,
                                 char **args, size_t nargs, const char *peer)
{
    rd_job_t *j = (rd_job_t *)calloc(1, sizeof(*j));
    unsigned long long id = 0;

    if (!j) {
        goto drop_args;
    }
    j->kind = kind;
    j->state = RD_JOB_QUEUED;
    j->args = args;
    j->nargs = nargs;
    j->peer = strdup(peer ? peer : "-");
    j->repo_name = strdup(repo ? repo->cfg.name : "*");
    j->created = rd_now_ms();
    if (!j->peer || !j->repo_name) {
        j->args = NULL;
        j->nargs = 0;
        rd_job_free(j);
        goto drop_args;
    }
    pthread_mutex_lock(&d->mu);
    if (d->stopping) {
        pthread_mutex_unlock(&d->mu);
        rd_job_free(j);
        return 0;
    }
    j->id = d->next_job++;
    if (repo) {
        j->repo = repo;
        repo->refs++;
    }
    if (d->jobs_tail) {
        d->jobs_tail->next = j;
    } else {
        d->jobs = j;
    }
    d->jobs_tail = j;
    d->jobs_queued++;
    id = j->id;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
    rd_log(RD_LOG_DEBUG, "job %llu queued: %s %s by %s", id, rd_job_kind_str(kind),
           repo ? repo->cfg.name : "*", peer ? peer : "-");
    return id;

drop_args:
    {
        size_t k;
        for (k = 0; k < nargs; k++) {
            free(args[k]);
        }
        free(args);
    }
    return 0;
}

/* d->mu held: drop the oldest finished jobs nobody waits for. */
static void rd_jobs_trim(rd_daemon_t *d)
{
    size_t finished = 0;
    size_t keep = d->cfg && d->cfg->job_history ? d->cfg->job_history : 256;
    rd_job_t *j;
    rd_job_t *prev = NULL;

    for (j = d->jobs; j; j = j->next) {
        finished += j->state == RD_JOB_DONE || j->state == RD_JOB_FAILED;
    }
    j = d->jobs;
    while (j && finished > keep) {
        rd_job_t *next = j->next;
        if ((j->state == RD_JOB_DONE || j->state == RD_JOB_FAILED) && !j->waiters) {
            if (prev) {
                prev->next = next;
            } else {
                d->jobs = next;
            }
            if (d->jobs_tail == j) {
                d->jobs_tail = prev;
            }
            rd_repo_unref_locked(j->repo);
            rd_job_free(j);
            finished--;
            j = next;
            continue;
        }
        prev = j;
        j = next;
    }
}

static void rd_job_finish(rd_daemon_t *d, rd_job_t *j, int ok, const char *code,
                          const char *message, const char *body)
{
    pthread_mutex_lock(&d->mu);
    j->state = ok ? RD_JOB_DONE : RD_JOB_FAILED;
    j->finished = rd_now_ms();
    free(j->code);
    free(j->message);
    free(j->body);
    j->code = code ? strdup(code) : NULL;
    j->message = message ? strdup(message) : NULL;
    j->body = body ? strdup(body) : NULL;
    d->jobs_running--;
    if (ok) {
        d->jobs_done++;
    } else {
        d->jobs_failed++;
    }
    pthread_cond_broadcast(&d->cv);
    rd_jobs_trim(d);
    pthread_mutex_unlock(&d->mu);
    rd_log(ok ? RD_LOG_INFO : RD_LOG_WARN, "job %llu %s %s %s: %s%s%s", j->id,
           rd_job_kind_str(j->kind), j->repo_name, ok ? "done" : "failed",
           ok ? "" : (code ? code : "EIO"), ok ? "" : " ", message ? message : "");
}

int rd_job_wait(rd_daemon_t *d, unsigned long long id, int *state, char **code,
                char **message, char **body)
{
    rd_job_t *j;
    int rc;

    if (state) {
        *state = RD_JOB_QUEUED;
    }
    if (code) {
        *code = NULL;
    }
    if (message) {
        *message = NULL;
    }
    if (body) {
        *body = NULL;
    }
    pthread_mutex_lock(&d->mu);
    for (j = d->jobs; j && j->id != id; j = j->next) {
    }
    if (!j) {
        pthread_mutex_unlock(&d->mu);
        return -1;
    }
    j->waiters++;
    while ((j->state == RD_JOB_QUEUED || j->state == RD_JOB_RUNNING) && !d->stopping) {
        pthread_cond_wait(&d->cv, &d->mu);
    }
    j->waiters--;
    if (state) {
        *state = (int)j->state;
    }
    if (code && j->code) {
        *code = strdup(j->code);
    }
    if (message && j->message) {
        *message = strdup(j->message);
    }
    if (body && j->body) {
        *body = strdup(j->body);
    }
    rc = j->state == RD_JOB_DONE ? 0 : 1;
    if (j->state == RD_JOB_QUEUED || j->state == RD_JOB_RUNNING) {
        rc = 1;
        if (code && !*code) {
            *code = strdup("EBUSY");
        }
        if (message && !*message) {
            *message = strdup("daemon is stopping");
        }
    }
    if (j->follow && rc == 0) {
        unsigned long long follow = j->follow;
        pthread_mutex_unlock(&d->mu);
        {
            char *c2 = NULL;
            char *m2 = NULL;
            int r2 = rd_job_wait(d, follow, NULL, &c2, &m2, NULL);
            if (r2 == 1) {
                rc = 1;
                if (code) {
                    free(*code);
                    *code = c2;
                    c2 = NULL;
                }
                if (message) {
                    free(*message);
                    *message = m2;
                    m2 = NULL;
                }
            }
            free(c2);
            free(m2);
        }
        return rc;
    }
    pthread_mutex_unlock(&d->mu);
    return rc;
}

/* ------------------------------------------------------------------ */
/* results                                                             */
/* ------------------------------------------------------------------ */

typedef struct rd_result {
    int ok;
    char *code;
    char *message;
    char *body;
    int pending;                /* waits for the batch render */
} rd_result_t;

static int rd_fail(rd_result_t *r, const char *code, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int rd_fail(rd_result_t *r, const char *code, const char *fmt, ...)
{
    va_list ap;

    free(r->code);
    free(r->message);
    r->ok = 0;
    r->pending = 0;
    r->code = strdup(code);
    va_start(ap, fmt);
    if (vasprintf(&r->message, fmt, ap) < 0) {
        r->message = NULL;
    }
    va_end(ap);
    return -1;
}

static int rd_done(rd_result_t *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int rd_done(rd_result_t *r, const char *fmt, ...)
{
    va_list ap;

    free(r->message);
    r->ok = 1;
    r->pending = 1;
    va_start(ap, fmt);
    if (vasprintf(&r->message, fmt, ap) < 0) {
        r->message = NULL;
    }
    va_end(ap);
    return 0;
}

/* ------------------------------------------------------------------ */
/* filesystem steps (runner thread of the repository)                  */
/* ------------------------------------------------------------------ */

static int rd_version_exists(rd_repo_t *repo, const char *name, const char *version,
                             int *disabled)
{
    size_t i;

    for (i = 0; i < repo->nentries; i++) {
        if (!strcmp(repo->entries[i].dir_name, name) &&
            !strcmp(repo->entries[i].dir_version, version)) {
            if (disabled) {
                *disabled = repo->entries[i].disabled;
            }
            return 1;
        }
    }
    return 0;
}

static int rd_name_exists(rd_repo_t *repo, const char *name)
{
    size_t i;

    for (i = 0; i < repo->nentries; i++) {
        if (!strcmp(repo->entries[i].dir_name, name)) {
            return 1;
        }
    }
    return 0;
}

static void rd_prune_empty(const char *dir, const char *stop)
{
    char *cur = strdup(dir);

    while (cur && strlen(cur) > strlen(stop) && !strncmp(cur, stop, strlen(stop))) {
        char *slash;
        if (rmdir(cur) != 0) {
            break;
        }
        slash = strrchr(cur, '/');
        if (!slash) {
            break;
        }
        *slash = '\0';
    }
    free(cur);
}

static void rd_fsync_dir(const char *dir)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
}

/* REGISTER <staging-file> <original-name> [force] */
static int step_register(rd_repo_t *repo, rd_job_t *j, rd_result_t *r)
{
    const char *staging = j->nargs > 0 ? j->args[0] : NULL;
    const char *original = j->nargs > 1 ? j->args[1] : "upload";
    int force = j->nargs > 2 && !strcmp(j->args[2], "force");
    package_t pkg;
    char *version = NULL;
    char *dir = NULL;
    char *dest = NULL;
    char *location = NULL;
    const char *file;
    int disabled = 0;
    int rc = -1;
    char *arch = NULL;
    char *name = NULL;

    if (!staging) {
        return rd_fail(r, "EINVAL", "no staging file");
    }
    pkg = packlib_package_fload(repo->module->parser, staging);
    if (!pkg.name || !*pkg.name) {
        rd_fail(r, "EPARSE", "%s is not a valid %s package", original, repo->cfg.format);
        goto out;
    }
    version = rd_version_key(&pkg);
    file = packlib_package_attr_get(&pkg, "canonical.filename");
    if (!file || !repolib_storage_file_valid(file)) {
        const char *base = strrchr(original, '/');
        file = base ? base + 1 : original;
    }
    if (!version || !repolib_storage_name_valid(pkg.name) ||
        !repolib_storage_version_valid(version) || !repolib_storage_file_valid(file)) {
        rd_fail(r, "EINVAL", "package name/version/file name not usable as a path: %s %s %s",
                pkg.name, version ? version : "?", file);
        goto out;
    }
    if (rd_version_exists(repo, pkg.name, version, &disabled) && disabled) {
        rd_fail(r, "EEXIST", "%s %s is disabled; enable or delete it first", pkg.name, version);
        goto out;
    }
    name = strdup(pkg.name);
    arch = strdup(packlib_arch_str(pkg.arch));
    if (repo->module->has_import) {
        int irc = repolib_repository_import(repo->module->parser, repo->cfg.path, staging, &pkg,
                                            version, force ? REPOLIB_IMPORT_FORCE : 0, &location);
        if (irc == REPOLIB_ERR_CONFLICT) {
            rd_fail(r, "EEXIST", "%s %s already exists; use force to replace", pkg.name, version);
            goto out;
        }
        if (irc != REPOLIB_OK || !location) {
            rd_fail(r, "EIO", "cannot store package: %s", repolib_strerror(irc));
            goto out;
        }
        /* the module stored its own representation (e.g. docker layers):
         * the record must describe what is stored, not the upload */
        {
            char *abs = NULL;
            if (asprintf(&abs, "%s/%s", repo->cfg.path, location) >= 0) {
                package_t stored = packlib_package_fload(repo->module->parser, abs);
                if (stored.name && *stored.name) {
                    packlib_package_destroy(&pkg);
                    pkg = stored;
                } else {
                    packlib_package_destroy(&stored);
                }
                free(abs);
            }
        }
    } else {
        if (repolib_storage_path(repo->cfg.path, pkg.name, version, 0, NULL, &dir) != 0 ||
            repolib_storage_path(repo->cfg.path, pkg.name, version, 0, file, &dest) != 0) {
            rd_fail(r, "EIO", "out of memory");
            goto out;
        }
        if (!force && access(dest, F_OK) == 0) {
            rd_fail(r, "EEXIST", "%s %s (%s) already exists; use force to replace", pkg.name,
                    version, file);
            goto out;
        }
        if (rd_mkdirs(dir, 0755) != 0 || chmod(staging, 0644) != 0 ||
            rename(staging, dest) != 0) {
            rd_fail(r, "EIO", "cannot store package: %s", strerror(errno));
            goto out;
        }
        rd_fsync_dir(dir);
        location = strdup(dest + strlen(repo->cfg.path) + 1);
        if (!location) {
            rd_fail(r, "EIO", "out of memory");
            goto out;
        }
    }
    /* the parsed model becomes the record (no second parse); compacted after render */
    if (!rd_repo_entry_put(repo, location, &pkg)) {
        rd_log(RD_LOG_WARN, "%s: %s stored but not indexed yet", repo->cfg.name, location);
    }
    rd_log(RD_LOG_INFO, "%s: stored %s %s (%s) from %s", repo->cfg.name, name ? name : "?",
           version, location, j->peer);
    rd_done(r, "stored");
    if (asprintf(&r->body, "#key\tvalue\nname\t%s\nversion\t%s\narch\t%s\npath\t%s\njob\t%llu\n",
                 name ? name : "", version, arch ? arch : "", location, j->id) < 0) {
        r->body = NULL;
    }
    rc = 0;
out:
    if (staging) {
        unlink(staging);
    }
    packlib_package_destroy(&pkg);
    free(version);
    free(dir);
    free(dest);
    free(location);
    free(arch);
    free(name);
    return rc;
}

/* ------------------------------------------------------------------ */
/* metadata editor                                                     */
/* ------------------------------------------------------------------ */

static const struct {
    const char *key;
    packlib_dep_kind_t kind;
} rd_edit_relations[] = {
    { "requires", PACKLIB_DEP_REQUIRES },     { "provides", PACKLIB_DEP_PROVIDES },
    { "conflicts", PACKLIB_DEP_CONFLICTS },   { "obsoletes", PACKLIB_DEP_OBSOLETES },
    { "recommends", PACKLIB_DEP_RECOMMENDS }, { "suggests", PACKLIB_DEP_SUGGESTS },
    { "supplements", PACKLIB_DEP_SUPPLEMENTS }, { "enhances", PACKLIB_DEP_ENHANCES },
    { "replaces", PACKLIB_DEP_REPLACES },     { "breaks", PACKLIB_DEP_BREAKS },
    { "optional", PACKLIB_DEP_OPTIONAL },
};

static const char *const rd_edit_attrs[] = { "description", "url", "packager", "maintainer",
                                             "group", "section", NULL };

/* 1 if `key` is an editable field (used by EDIT to validate before queueing) */
int rd_edit_key_valid(const char *key)
{
    size_t i;

    if (!strcmp(key, "version") || !strcmp(key, "summary") || !strcmp(key, "license") ||
        !strcmp(key, "vendor")) {
        return 1;
    }
    for (i = 0; rd_edit_attrs[i]; i++) {
        if (!strcmp(key, rd_edit_attrs[i])) {
            return 1;
        }
    }
    for (i = 0; i < sizeof(rd_edit_relations) / sizeof(rd_edit_relations[0]); i++) {
        if (!strcmp(key, rd_edit_relations[i].key)) {
            return 1;
        }
    }
    return 0;
}

static int rd_set_str(char **field, const char *value)
{
    char *copy = strdup(value);

    if (!copy) {
        return PACKLIB_ERR_NOMEM;
    }
    free(*field);
    *field = copy;
    return PACKLIB_OK;
}

/* Replace every relation of `kind` with the list in `value`: entries are
 * separated by ',' or newlines, each "name [op version]". */
static int rd_edit_relation(package_t *pkg, packlib_dep_kind_t kind, const char *value)
{
    package_dependency_t *keep = NULL;
    size_t nkeep = 0;
    size_t i;
    char *list = strdup(value);
    char *save = NULL;
    char *item;
    int rc = PACKLIB_OK;

    if (!list) {
        return PACKLIB_ERR_NOMEM;
    }
    /* keep the other kinds (a copy: clearing frees the originals) */
    keep = (package_dependency_t *)calloc(pkg->ndeps ? pkg->ndeps : 1, sizeof(*keep));
    if (!keep) {
        free(list);
        return PACKLIB_ERR_NOMEM;
    }
    for (i = 0; i < pkg->ndeps; i++) {
        if (pkg->deps[i].kind == kind) {
            continue;
        }
        keep[nkeep] = pkg->deps[i];
        keep[nkeep].name = strdup(pkg->deps[i].name ? pkg->deps[i].name : "");
        keep[nkeep].version_range =
            strdup(pkg->deps[i].version_range ? pkg->deps[i].version_range : "");
        nkeep++;
    }
    packlib_package_dependency_clear(pkg);
    for (i = 0; i < nkeep && rc == PACKLIB_OK; i++) {
        rc = packlib_package_relation_add(pkg, keep[i].kind, keep[i].name, keep[i].version_range,
                                          keep[i].arch, keep[i].flags);
    }
    /* entry: "name [op ver] [(pre)]", alternatives "a | b" (deb) */
    for (item = strtok_r(list, ",\n", &save); item && rc == PACKLIB_OK;
         item = strtok_r(NULL, ",\n", &save)) {
        char *asave = NULL;
        char *atom;
        int first = 1;

        for (atom = strtok_r(item, "|", &asave); atom && rc == PACKLIB_OK;
             atom = strtok_r(NULL, "|", &asave)) {
            unsigned flags = first ? 0u : (unsigned)PACKLIB_DEP_FLAG_ALTERNATIVE;
            char *sp;
            size_t len;

            while (isspace((unsigned char)*atom)) {
                atom++;
            }
            for (sp = atom + strlen(atom); sp > atom && isspace((unsigned char)sp[-1]); sp--) {
                sp[-1] = '\0';
            }
            len = strlen(atom);
            if (len >= 5 && !strcmp(atom + len - 5, "(pre)")) {
                flags |= (unsigned)PACKLIB_DEP_FLAG_PRE;
                atom[len - 5] = '\0';
                for (sp = atom + strlen(atom); sp > atom && isspace((unsigned char)sp[-1]); sp--) {
                    sp[-1] = '\0';
                }
            }
            if (!*atom) {
                continue;
            }
            sp = strpbrk(atom, " (<>=");
            if (sp) {
                char *range = sp;
                char *end;

                /* "name (>= 1.0)" (deb style) == "name >= 1.0" */
                while (isspace((unsigned char)*range)) {
                    range++;
                }
                if (*range == '(') {
                    range++;
                    end = strrchr(range, ')');
                    if (end) {
                        *end = '\0';
                    }
                }
                while (isspace((unsigned char)*range)) {
                    range++;
                }
                for (end = range + strlen(range); end > range && isspace((unsigned char)end[-1]);
                     end--) {
                    end[-1] = '\0';
                }
                range = strdup(range);
                *sp = '\0';
                rc = range ? packlib_package_relation_add(pkg, kind, atom, range,
                                                          PACKAGE_ARCH_UNKNOWN, flags)
                           : PACKLIB_ERR_NOMEM;
                free(range);
            } else {
                rc = packlib_package_relation_add(pkg, kind, atom, "", PACKAGE_ARCH_UNKNOWN,
                                                  flags);
            }
            first = 0;
        }
    }
    for (i = 0; i < nkeep; i++) {
        free(keep[i].name);
        free(keep[i].version_range);
    }
    free(keep);
    free(list);
    return rc;
}

static int rd_edit_apply(package_t *pkg, const char *key, const char *value)
{
    size_t i;

    if (!strcmp(key, "version")) {
        return *value ? packlib_meta_ver_parse(value, &pkg->version) : PACKLIB_ERR_INVALID_ARG;
    }
    if (!strcmp(key, "summary")) {
        return rd_set_str(&pkg->summary, value);
    }
    if (!strcmp(key, "license")) {
        return rd_set_str(&pkg->license, value);
    }
    if (!strcmp(key, "vendor")) {
        return rd_set_str(&pkg->vendor, value);
    }
    for (i = 0; rd_edit_attrs[i]; i++) {
        if (!strcmp(key, rd_edit_attrs[i])) {
            if (!*value) {
                (void)packlib_package_attr_remove(pkg, key);
                return PACKLIB_OK;
            }
            return packlib_package_attr_set(pkg, key, value);
        }
    }
    for (i = 0; i < sizeof(rd_edit_relations) / sizeof(rd_edit_relations[0]); i++) {
        if (!strcmp(key, rd_edit_relations[i].key)) {
            return rd_edit_relation(pkg, rd_edit_relations[i].kind, value);
        }
    }
    return PACKLIB_ERR_INVALID_ARG;
}

/* EDIT <name> <version> key=value...
 * The stored file is rewritten by the module (payload kept), staged and
 * registered like an upload: same version -> replaced in place, new version
 * -> added next to the old one (which stays until deleted). */
static int step_edit(rd_repo_t *repo, rd_job_t *j, rd_result_t *r)
{
    const char *name = j->nargs > 0 ? j->args[0] : NULL;
    const char *version = j->nargs > 1 ? j->args[1] : NULL;
    packlib_package_rewrite_fn rewrite;
    const rd_entry_t *e = NULL;
    package_t pkg;
    char *abs = NULL;
    char *incoming = NULL;
    char *staging = NULL;
    char *newver = NULL;
    char *file = NULL;
    char *args[3];
    rd_job_t sub;
    size_t i;
    int fd;
    int rc;

    memset(&pkg, 0, sizeof(pkg));
    if (!name || !version) {
        return rd_fail(r, "EINVAL", "usage: EDIT <repo> <name> <version> key=value...");
    }
    {
        /* dlsym-style object -> function pointer without a pedantic cast */
        void *sym = packlib_module_symbol(repo->module->parser, "packlib_package_rewrite");
        rewrite = NULL;
        if (sym) {
            memcpy(&rewrite, &sym, sizeof(rewrite));
        }
    }
    if (!rewrite) {
        return rd_fail(r, "ENOTSUP", "the %s module does not support editing packages",
                       repo->cfg.format);
    }
    for (i = 0; i < repo->nentries; i++) {
        if (repo->entries[i].valid && !strcmp(repo->entries[i].dir_name, name) &&
            !strcmp(repo->entries[i].dir_version, version)) {
            e = &repo->entries[i];
            break;
        }
    }
    if (!e) {
        return rd_fail(r, "ENOENT", "no version %s of \"%s\"", version, name);
    }
    if (e->disabled) {
        return rd_fail(r, "EEXIST", "%s %s is disabled; enable it first", name, version);
    }
    file = strdup(e->file);
    if (!file || asprintf(&abs, "%s/%s", repo->cfg.path, e->relpath) < 0) {
        abs = NULL;
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    pkg = packlib_package_fload(repo->module->parser, abs);
    if (!pkg.name || !*pkg.name) {
        rd_fail(r, "EPARSE", "cannot read %s", e->relpath);
        goto out;
    }
    for (i = 2; i < j->nargs; i++) {
        char *eq = strchr(j->args[i], '=');

        if (!eq) {
            rd_fail(r, "EINVAL", "expected key=value, got \"%s\"", j->args[i]);
            goto out;
        }
        *eq = '\0';
        rc = rd_edit_apply(&pkg, j->args[i], eq + 1);
        *eq = '=';
        if (rc != PACKLIB_OK) {
            rd_fail(r, "EINVAL", "cannot set %s: %s", j->args[i], packlib_strerror(rc));
            goto out;
        }
    }
    newver = rd_version_key(&pkg);
    if (!newver || !repolib_storage_version_valid(newver)) {
        rd_fail(r, "EINVAL", "version \"%s\" is not usable", newver ? newver : "?");
        goto out;
    }
    if (strcmp(newver, version) && rd_version_exists(repo, name, newver, NULL)) {
        rd_fail(r, "EEXIST", "%s %s already exists", name, newver);
        goto out;
    }
    if (asprintf(&incoming, "%s/.incoming", repo->cfg.path) < 0 ||
        asprintf(&staging, "%s/edit-XXXXXX", incoming) < 0) {
        staging = NULL;
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    rd_mkdirs(incoming, 0700);
    fd = mkostemp(staging, O_CLOEXEC);
    if (fd < 0) {
        rd_fail(r, "EIO", "cannot create staging file: %s", strerror(errno));
        free(staging);
        staging = NULL;
        goto out;
    }
    close(fd);
    rc = rewrite(repo->module->parser, &pkg, abs, staging);
    if (rc != PACKLIB_OK) {
        rd_fail(r, rc == PACKLIB_ERR_UNSUPPORTED ? "ENOTSUP" : "EIO", "cannot rewrite %s: %s",
                e->relpath, packlib_strerror(rc));
        unlink(staging);
        goto out;
    }
    /* register the rewritten file like an upload; step_register owns staging */
    memset(&sub, 0, sizeof(sub));
    args[0] = staging;
    args[1] = file;
    args[2] = (char *)(strcmp(newver, version) ? "" : "force");
    sub.id = j->id;
    sub.peer = j->peer;
    sub.args = args;
    sub.nargs = 3;
    rc = step_register(repo, &sub, r);
    if (rc == 0) {
        free(r->message);
        r->message = strdup(strcmp(newver, version) ? "edited as a new version" : "edited");
    }
out:
    packlib_package_destroy(&pkg);
    free(abs);
    free(incoming);
    free(staging);
    free(newver);
    free(file);
    return r->ok ? 0 : -1;
}

/* DELETE <name> [version] */
static int step_delete(rd_repo_t *repo, rd_job_t *j, rd_result_t *r)
{
    const char *name = j->nargs > 0 ? j->args[0] : NULL;
    const char *version = j->nargs > 1 ? j->args[1] : NULL;
    char *path = NULL;
    char *pool = NULL;
    size_t i;
    int rc = -1;

    if (!name || !repolib_storage_name_valid(name)) {
        return rd_fail(r, "EINVAL", "usage: DELETE <repo> <name> [version]");
    }
    if (!rd_name_exists(repo, name)) {
        return rd_fail(r, "ENOENT", "no package \"%s\"", name);
    }
    repolib_storage_path(repo->cfg.path, NULL, NULL, 0, NULL, &pool);
    if (version) {
        int disabled = 0;

        if (!repolib_storage_version_valid(version) ||
            !rd_version_exists(repo, name, version, &disabled)) {
            free(pool);
            return rd_fail(r, "ENOENT", "no version \"%s\" of \"%s\"", version, name);
        }
        repolib_storage_path(repo->cfg.path, name, version, disabled, NULL, &path);
        /* drop aliases that point to the deleted version */
        for (i = 0; i < repo->naliases; i++) {
            if (!strcmp(repo->aliases[i].name, name) &&
                !strcmp(repo->aliases[i].version, version)) {
                char *link = NULL;
                repolib_storage_path(repo->cfg.path, name, NULL, 0, NULL, &link);
                if (link) {
                    char *full = NULL;
                    if (asprintf(&full, "%s/%s", link, repo->aliases[i].alias) >= 0) {
                        unlink(full);
                        free(full);
                    }
                    free(link);
                }
            }
        }
    } else {
        repolib_storage_path(repo->cfg.path, name, NULL, 0, NULL, &path);
    }
    if (!path || !pool) {
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    if (rd_remove_tree(path) != 0) {
        rd_fail(r, "EIO", "cannot remove %s: %s", path, strerror(errno));
        goto out;
    }
    {
        char *parent = strdup(path);
        char *slash = parent ? strrchr(parent, '/') : NULL;
        if (slash) {
            *slash = '\0';
            rd_prune_empty(parent, pool);
        }
        free(parent);
    }
    rd_log(RD_LOG_INFO, "%s: deleted %s %s by %s", repo->cfg.name, name,
           version ? version : "(all versions)", j->peer);
    rc = rd_done(r, "deleted");
out:
    free(path);
    free(pool);
    return rc;
}

/* DISABLE/ENABLE <name> <version> */
static int step_toggle(rd_repo_t *repo, rd_job_t *j, rd_result_t *r, int enable)
{
    const char *name = j->nargs > 0 ? j->args[0] : NULL;
    const char *version = j->nargs > 1 ? j->args[1] : NULL;
    char *from = NULL;
    char *to = NULL;
    int disabled = 0;
    int rc = -1;

    if (!name || !version) {
        return rd_fail(r, "EINVAL", "usage: %s <repo> <name> <version>",
                       enable ? "ENABLE" : "DISABLE");
    }
    if (!rd_version_exists(repo, name, version, &disabled)) {
        return rd_fail(r, "ENOENT", "no version \"%s\" of \"%s\"", version, name);
    }
    if (disabled == !enable) {
        r->ok = 1;
        r->pending = 0;
        r->message = strdup("unchanged");
        return 0;
    }
    /* enabling moves <version>.disabled -> <version>, disabling the reverse */
    repolib_storage_path(repo->cfg.path, name, version, enable, NULL, &from);
    repolib_storage_path(repo->cfg.path, name, version, !enable, NULL, &to);
    if (!from || !to || rename(from, to) != 0) {
        rd_fail(r, "EIO", "cannot rename: %s", strerror(errno));
    } else {
        rd_log(RD_LOG_INFO, "%s: %s %s %s by %s", repo->cfg.name,
               enable ? "enabled" : "disabled", name, version, j->peer);
        rc = rd_done(r, "%s", enable ? "enabled" : "disabled");
    }
    free(from);
    free(to);
    return rc;
}

/* ALIAS <name> <alias> <version> */
static int step_alias(rd_repo_t *repo, rd_job_t *j, rd_result_t *r)
{
    const char *name = j->nargs > 0 ? j->args[0] : NULL;
    const char *alias = j->nargs > 1 ? j->args[1] : NULL;
    const char *version = j->nargs > 2 ? j->args[2] : NULL;
    char *dir = NULL;
    char *link = NULL;
    char *tmp = NULL;
    struct stat st;
    int rc = -1;

    if (!name || !alias || !version) {
        return rd_fail(r, "EINVAL", "usage: ALIAS <repo> <name> <alias> <version>");
    }
    if (!repolib_storage_version_valid(alias)) {
        return rd_fail(r, "EINVAL", "invalid alias \"%s\"", alias);
    }
    if (!rd_version_exists(repo, name, version, NULL)) {
        return rd_fail(r, "ENOENT", "no version \"%s\" of \"%s\"", version, name);
    }
    if (rd_version_exists(repo, name, alias, NULL)) {
        return rd_fail(r, "EEXIST", "\"%s\" is a real version, not an alias", alias);
    }
    repolib_storage_path(repo->cfg.path, name, NULL, 0, NULL, &dir);
    if (!dir || asprintf(&link, "%s/%s", dir, alias) < 0 ||
        asprintf(&tmp, "%s/.%s%s", dir, alias, REPOLIB_BUNDLE_PROGRESS_SUFFIX) < 0) {
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    if (lstat(link, &st) == 0 && !S_ISLNK(st.st_mode)) {
        rd_fail(r, "EEXIST", "\"%s\" exists and is not an alias", alias);
        goto out;
    }
    unlink(tmp);
    if (symlink(version, tmp) != 0 || rename(tmp, link) != 0) {
        unlink(tmp);
        rd_fail(r, "EIO", "cannot create alias: %s", strerror(errno));
        goto out;
    }
    rd_log(RD_LOG_INFO, "%s: alias %s/%s -> %s by %s", repo->cfg.name, name, alias, version,
           j->peer);
    rc = rd_done(r, "alias %s -> %s", alias, version);
out:
    free(dir);
    free(link);
    free(tmp);
    return rc;
}

/* UNALIAS <name> <alias> */
static int step_unalias(rd_repo_t *repo, rd_job_t *j, rd_result_t *r)
{
    const char *name = j->nargs > 0 ? j->args[0] : NULL;
    const char *alias = j->nargs > 1 ? j->args[1] : NULL;
    char *dir = NULL;
    char *link = NULL;
    struct stat st;
    int rc = -1;

    if (!name || !alias || !repolib_storage_name_valid(name) ||
        !repolib_storage_version_valid(alias)) {
        return rd_fail(r, "EINVAL", "usage: UNALIAS <repo> <name> <alias>");
    }
    repolib_storage_path(repo->cfg.path, name, NULL, 0, NULL, &dir);
    if (!dir || asprintf(&link, "%s/%s", dir, alias) < 0) {
        free(dir);
        return rd_fail(r, "EIO", "out of memory");
    }
    if (lstat(link, &st) != 0 || !S_ISLNK(st.st_mode)) {
        rd_fail(r, "ENOENT", "no alias \"%s\" for \"%s\"", alias, name);
    } else if (unlink(link) != 0) {
        rd_fail(r, "EIO", "cannot remove alias: %s", strerror(errno));
    } else {
        rc = rd_done(r, "removed");
    }
    free(dir);
    free(link);
    return rc;
}

/* ------------------------------------------------------------------ */
/* daemon-wide steps (run alone)                                       */
/* ------------------------------------------------------------------ */

static int rd_conf_name_ok(const char *s)
{
    const char *p;

    if (!s || !*s || strlen(s) > 64 || *s == '.' || *s == '-') {
        return 0;
    }
    for (p = s; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') {
            return 0;
        }
    }
    return 1;
}

static int step_reload(rd_daemon_t *d, rd_job_t *j, rd_result_t *r)
{
    char *error = NULL;

    if (rd_daemon_reload(d, NULL, NULL, &error) != 0) {
        rd_fail(r, "EINVAL", "reload failed: %s", error ? error : "unknown error");
        free(error);
        return -1;
    }
    rd_log(RD_LOG_INFO, "configuration reloaded by %s", j->peer);
    r->ok = 1;
    r->message = strdup("reloaded");
    return 0;
}

/* REPO-CREATE <name> <format> [key=value...] */
static int step_repo_create(rd_daemon_t *d, rd_job_t *j, rd_result_t *r)
{
    rd_config_t *cfg = rd_cfg_get(d);
    char *file = NULL;
    char *tmp = NULL;
    FILE *f;
    size_t i;
    char *error = NULL;
    rd_repo_t *exists;
    unsigned long long load = 0;
    int rc = -1;

    if (!cfg->repository_dir) {
        rd_fail(r, "ENOTSUP", "daemon.repository_dir is not configured");
        goto out;
    }
    if (j->nargs < 2 || !rd_conf_name_ok(j->args[0]) || !rd_conf_name_ok(j->args[1])) {
        rd_fail(r, "EINVAL", "usage: REPO-CREATE <name> <format> [key=value...]");
        goto out;
    }
    exists = rd_repo_get(d, j->args[0]);
    if (exists) {
        rd_repo_put(d, exists);
        rd_fail(r, "EEXIST", "repository \"%s\" exists", j->args[0]);
        goto out;
    }
    if (asprintf(&file, "%s/%s.conf", cfg->repository_dir, j->args[0]) < 0 ||
        asprintf(&tmp, "%s/.%s.conf%s", cfg->repository_dir, j->args[0],
                 REPOLIB_BUNDLE_PROGRESS_SUFFIX) < 0) {
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    rd_mkdirs(cfg->repository_dir, 0755);
    f = fopen(tmp, "w");
    if (!f) {
        rd_fail(r, "EIO", "cannot write %s: %s", tmp, strerror(errno));
        goto out;
    }
    fprintf(f, "# generated by repoctld REPO-CREATE\nrepository %s {\n    format %s;\n",
            j->args[0], j->args[1]);
    for (i = 2; i < j->nargs; i++) {
        const char *eq = strchr(j->args[i], '=');
        char *key;
        char *val;

        if (!eq || eq == j->args[i]) {
            fclose(f);
            unlink(tmp);
            rd_fail(r, "EINVAL", "attribute \"%s\" is not key=value", j->args[i]);
            goto out;
        }
        key = strndup(j->args[i], (size_t)(eq - j->args[i]));
        if (!key || !rd_conf_name_ok(key) || !strcmp(key, "format")) {
            free(key);
            fclose(f);
            unlink(tmp);
            rd_fail(r, "EINVAL", "invalid attribute key in \"%s\"", j->args[i]);
            goto out;
        }
        val = rc_conf_quote(eq + 1);
        fprintf(f, "    %s %s;\n", key, val ? val : "\"\"");
        free(key);
        free(val);
    }
    fprintf(f, "}\n");
    if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0 || rename(tmp, file) != 0) {
        unlink(tmp);
        rd_fail(r, "EIO", "cannot write %s", file);
        goto out;
    }
    if (rd_daemon_reload(d, j->args[0], &load, &error) != 0) {
        unlink(file);
        rd_fail(r, "EINVAL", "configuration rejected: %s", error ? error : "?");
        free(error);
        goto out;
    }
    exists = rd_repo_get(d, j->args[0]);
    if (!exists) {
        unlink(file);
        rd_daemon_reload(d, NULL, NULL, NULL);
        rd_fail(r, "EINVAL", "%s is not included by the main configuration", file);
        goto out;
    }
    rd_repo_put(d, exists);
    rd_log(RD_LOG_INFO, "repository %s created by %s (%s)", j->args[0], j->peer, file);
    r->ok = 1;
    if (asprintf(&r->message, "created %s", file) < 0) {
        r->message = NULL;
    }
    pthread_mutex_lock(&d->mu);
    j->follow = load;   /* the client also waits for the initial render */
    pthread_mutex_unlock(&d->mu);
    rc = 0;
out:
    rd_cfg_put(d, cfg);
    free(file);
    free(tmp);
    return rc;
}

/* REPO-DELETE <name> [purge] */
static int step_repo_delete(rd_daemon_t *d, rd_job_t *j, rd_result_t *r)
{
    rd_config_t *cfg = rd_cfg_get(d);
    rd_repo_t *repo = j->nargs > 0 ? rd_repo_get(d, j->args[0]) : NULL;
    int purge = j->nargs > 1 && !strcmp(j->args[1], "purge");
    char *file = NULL;
    char *path = NULL;
    char *error = NULL;
    int rc = -1;

    if (!repo) {
        rd_fail(r, "ENOENT", "no repository \"%s\"", j->nargs > 0 ? j->args[0] : "");
        goto out;
    }
    if (!cfg->repository_dir ||
        asprintf(&file, "%s/%s.conf", cfg->repository_dir, j->args[0]) < 0 ||
        strcmp(file, repo->cfg.origin)) {
        rd_fail(r, "EPERM", "repository is defined in %s; edit it by hand", repo->cfg.origin);
        goto out;
    }
    path = strdup(repo->cfg.path);
    if (unlink(file) != 0) {
        rd_fail(r, "EIO", "cannot remove %s: %s", file, strerror(errno));
        goto out;
    }
    {
        /* its groups file would reference an unknown repository */
        char *gfile = NULL;
        if (asprintf(&gfile, "%s/%s.groups.conf", cfg->repository_dir, j->args[0]) >= 0) {
            (void)unlink(gfile);
            free(gfile);
        }
    }
    if (rd_daemon_reload(d, NULL, NULL, &error) != 0) {
        rd_log(RD_LOG_ERROR, "reload after REPO-DELETE failed: %s", error ? error : "?");
        free(error);
    }
    if (purge && path) {
        rd_remove_tree(path);
    }
    rd_log(RD_LOG_INFO, "repository %s deleted by %s%s", j->args[0], j->peer,
           purge ? " (purged)" : "");
    r->ok = 1;
    r->message = strdup("deleted");
    rc = 0;
out:
    rd_repo_put(d, repo);
    rd_cfg_put(d, cfg);
    free(file);
    free(path);
    return rc;
}

/* ------------------------------------------------------------------ */
/* package groups (<repository_dir>/<repo>.groups.conf)                */
/* ------------------------------------------------------------------ */

static int rd_word_in(char **list, size_t n, const char *w)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (!strcmp(list[i], w)) {
            return 1;
        }
    }
    return 0;
}

/* Replace / extend / shrink g->packages from a space separated list. */
static int rd_group_members(rd_group_t *g, const char *list, int mode /* 0 set, 1 add, -1 rm */)
{
    char *copy = strdup(list);
    char *save = NULL;
    char *w;
    size_t i;

    if (!copy) {
        return -1;
    }
    if (mode == 0) {
        for (i = 0; i < g->npackages; i++) {
            free(g->packages[i]);
        }
        g->npackages = 0;
    }
    for (w = strtok_r(copy, " \t,\n", &save); w; w = strtok_r(NULL, " \t,\n", &save)) {
        if (!repolib_storage_name_valid(w)) {
            free(copy);
            return -2;
        }
        if (mode >= 0) {
            char **grown;
            if (rd_word_in(g->packages, g->npackages, w)) {
                continue;
            }
            grown = (char **)realloc(g->packages, (g->npackages + 1) * sizeof(char *));
            if (!grown || !(grown[g->npackages] = strdup(w))) {
                if (grown) {
                    g->packages = grown;
                }
                free(copy);
                return -1;
            }
            g->packages = grown;
            g->npackages++;
        } else {
            for (i = 0; i < g->npackages; i++) {
                if (!strcmp(g->packages[i], w)) {
                    free(g->packages[i]);
                    memmove(&g->packages[i], &g->packages[i + 1],
                            (g->npackages - i - 1) * sizeof(char *));
                    g->npackages--;
                    break;
                }
            }
        }
    }
    free(copy);
    return 0;
}

/* members as one string, for change detection */
static char *rd_group_joined(const rd_group_t *g)
{
    char *out = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&out, &len);
    size_t k;

    if (!f) {
        return NULL;
    }
    for (k = 0; k < g->npackages; k++) {
        fprintf(f, "%s ", g->packages[k]);
    }
    fclose(f);
    return out;
}

/* "3" -> "4", "1.2" -> "1.3", anything else -> "<v>.1" */
static char *rd_group_bump(const char *v)
{
    const char *dot = strrchr(v, '.');
    const char *num = dot ? dot + 1 : v;
    char *out = NULL;
    const char *p;

    for (p = num; *p && isdigit((unsigned char)*p); p++) {
    }
    if (*num && !*p && strlen(num) < 18) {
        unsigned long long n = strtoull(num, NULL, 10) + 1;
        if (asprintf(&out, "%.*s%llu", (int)(num - v), v, n) < 0) {
            out = NULL;
        }
    } else if (asprintf(&out, "%s.1", v) < 0) {
        out = NULL;
    }
    return out;
}

static void rd_conf_put(FILE *f, const char *indent, const char *key, const char *value)
{
    char *q = rc_conf_quote(value ? value : "");

    fprintf(f, "%s%s %s;\n", indent, key, q ? q : "\"\"");
    free(q);
}

/* Write every editable group of `r` to `file` atomically; none -> unlink. */
static int rd_groups_write(const rd_repo_cfg_t *r, const rd_group_t *groups, size_t n,
                           const char *file, char **err)
{
    char *tmp = NULL;
    FILE *f;
    size_t i;
    size_t k;
    size_t written = 0;

    for (i = 0; i < n; i++) {
        written += groups[i].editable ? 1u : 0u;
    }
    if (!written) {
        if (unlink(file) != 0 && errno != ENOENT) {
            if (asprintf(err, "cannot remove %s: %s", file, strerror(errno)) < 0) {
                *err = NULL;
            }
            return -1;
        }
        return 0;
    }
    if (asprintf(&tmp, "%s%s", file, REPOLIB_BUNDLE_PROGRESS_SUFFIX) < 0) {
        return -1;
    }
    f = fopen(tmp, "w");
    if (!f) {
        if (asprintf(err, "cannot write %s: %s", tmp, strerror(errno)) < 0) {
            *err = NULL;
        }
        free(tmp);
        return -1;
    }
    fprintf(f, "# package groups of repository %s -- managed by repoctld (GROUP-SET,\n"
               "# GROUP-DELETE, web UI); plain nginx-style config, may be edited by hand.\n"
               "groups %s {\n", r->name, r->name);
    for (i = 0; i < n; i++) {
        const rd_group_t *g = &groups[i];

        if (!g->editable) {
            continue;
        }
        fprintf(f, "    group %s {\n        type %s;\n", g->id, g->meta ? "meta" : "semantic");
        if (g->name && *g->name) {
            rd_conf_put(f, "        ", "name", g->name);
        }
        if (g->description && *g->description) {
            rd_conf_put(f, "        ", "description", g->description);
        }
        fprintf(f, "        version %s;\n", g->version ? g->version : "1");
        if (g->npackages) {
            fprintf(f, "        packages");
            for (k = 0; k < g->npackages; k++) {
                fprintf(f, " %s", g->packages[k]);
            }
            fprintf(f, ";\n");
        }
        fprintf(f, "    }\n");
    }
    fprintf(f, "}\n");
    if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0 || rename(tmp, file) != 0) {
        unlink(tmp);
        if (asprintf(err, "cannot write %s", file) < 0) {
            *err = NULL;
        }
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

static char *rd_read_all(const char *path)
{
    FILE *f = fopen(path, "r");
    char *data = NULL;
    size_t len = 0;

    if (!f) {
        return NULL;
    }
    {
        FILE *m = open_memstream(&data, &len);
        int c;
        if (!m) {
            fclose(f);
            return NULL;
        }
        while ((c = fgetc(f)) != EOF) {
            fputc(c, m);
        }
        fclose(m);
    }
    fclose(f);
    return data;
}

/* GROUP-SET <repo> <id> [type=meta|semantic] [name=..] [description=..]
 *           [packages=a b] [add=a b] [remove=a b] [version=..]
 * GROUP-DELETE <repo> <id> */
static int step_group(rd_daemon_t *d, rd_job_t *j, rd_result_t *r, int del)
{
    rd_config_t *cfg = rd_cfg_get(d);
    const rd_repo_cfg_t *rc = j->nargs > 0 ? rd_config_repo(cfg, j->args[0]) : NULL;
    rd_group_t *groups = NULL;
    size_t n = 0;
    size_t i;
    rd_group_t *g = NULL;
    char *file = NULL;
    char *backup = NULL;
    char *err = NULL;
    int created = 0;
    int members_changed = 0;
    int version_given = 0;
    int rcode = -1;
    unsigned long long follow = 0;
    rd_repo_cfg_t view;

    if (!rc || j->nargs < 2) {
        rd_fail(r, "ENOENT", "no repository \"%s\"", j->nargs > 0 ? j->args[0] : "");
        goto out;
    }
    if (!cfg->repository_dir) {
        rd_fail(r, "ENOTSUP", "daemon.repository_dir is not configured");
        goto out;
    }
    if (asprintf(&file, "%s/%s.groups.conf", cfg->repository_dir, rc->name) < 0) {
        file = NULL;
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    /* work on a copy of the repository's groups */
    memset(&view, 0, sizeof(view));
    if (rd_repo_cfg_copy(rc, &view) != 0) {
        rd_fail(r, "EIO", "out of memory");
        goto out;
    }
    groups = view.groups;
    n = view.ngroups;
    for (i = 0; i < n; i++) {
        if (!strcmp(groups[i].id, j->args[1])) {
            g = &groups[i];
        }
    }
    if (g && !g->editable) {
        rd_fail(r, "EPERM", "group \"%s\" is defined in %s; edit it by hand", g->id, rc->origin);
        goto done;
    }
    if (del) {
        if (!g) {
            rd_fail(r, "ENOENT", "no group \"%s\" in %s", j->args[1], rc->name);
            goto done;
        }
        g->editable = 0;   /* not written -> removed */
        g->meta = 0;
    } else {
        if (!g) {
            rd_group_t *grown = (rd_group_t *)realloc(view.groups, (n + 1) * sizeof(*grown));
            if (!grown) {
                rd_fail(r, "EIO", "out of memory");
                goto done;
            }
            view.groups = groups = grown;
            g = &groups[n++];
            view.ngroups = n;
            memset(g, 0, sizeof(*g));
            g->id = strdup(j->args[1]);
            g->version = strdup("1");
            g->meta = 1;
            g->editable = 1;
            created = 1;
            {
                /* same id rules as the config parser */
                const char *p = j->args[1];
                int ok = *p && strlen(p) <= 64 &&
                         (islower((unsigned char)*p) || isdigit((unsigned char)*p));
                for (; ok && *p; p++) {
                    ok = islower((unsigned char)*p) || isdigit((unsigned char)*p) ||
                         strchr("._+-", *p);
                }
                if (!ok || !g->id || !g->version) {
                    rd_fail(r, "EINVAL", "group id must match [a-z0-9][a-z0-9._+-]*");
                    goto done;
                }
            }
        }
        for (i = 2; i < j->nargs; i++) {
            char *eq = strchr(j->args[i], '=');
            const char *v = eq ? eq + 1 : "";
            size_t klen = eq ? (size_t)(eq - j->args[i]) : strlen(j->args[i]);
            int m;

#define KEY(s) (klen == strlen(s) && !strncmp(j->args[i], s, klen))
            if (!eq) {
                rd_fail(r, "EINVAL", "expected key=value, got \"%s\"", j->args[i]);
                goto done;
            } else if (KEY("type")) {
                if (strcmp(v, "meta") && strcmp(v, "semantic")) {
                    rd_fail(r, "EINVAL", "type must be meta or semantic");
                    goto done;
                }
                g->meta = !strcmp(v, "meta");
            } else if (KEY("name") || KEY("description")) {
                char **f = KEY("name") ? &g->name : &g->description;
                free(*f);
                *f = strdup(v);
            } else if (KEY("version")) {
                if (!repolib_storage_version_valid(v)) {
                    rd_fail(r, "EINVAL", "invalid group version \"%s\"", v);
                    goto done;
                }
                free(g->version);
                g->version = strdup(v);
                version_given = 1;
            } else if (KEY("packages") || KEY("add") || KEY("remove")) {
                char *before = rd_group_joined(g);
                char *after;

                m = rd_group_members(g, v, KEY("packages") ? 0 : KEY("add") ? 1 : -1);
                if (m != 0) {
                    free(before);
                    rd_fail(r, m == -2 ? "EINVAL" : "EIO", "%s",
                            m == -2 ? "invalid package name in the member list" : "out of memory");
                    goto done;
                }
                after = rd_group_joined(g);
                members_changed |= !before || !after || strcmp(before, after);
                free(before);
                free(after);
            } else {
                rd_fail(r, "EINVAL", "unknown group field \"%.*s\"", (int)klen, j->args[i]);
                goto done;
            }
#undef KEY
        }
        /* clients upgrade a meta-package only when its version grows */
        if (members_changed && !created && !version_given && g->meta) {
            char *nv = rd_group_bump(g->version ? g->version : "1");
            if (nv) {
                free(g->version);
                g->version = nv;
            }
        }
    }
    backup = rd_read_all(file);
    rd_mkdirs(cfg->repository_dir, 0755);
    if (rd_groups_write(rc, groups, n, file, &err) != 0) {
        rd_fail(r, "EIO", "%s", err ? err : "cannot write groups");
        goto done;
    }
    if (rd_daemon_reload(d, rc->name, &follow, &err) != 0) {
        /* put the previous file back: the running configuration stays valid */
        if (backup) {
            FILE *f = fopen(file, "w");
            if (f) {
                fputs(backup, f);
                fclose(f);
            }
        } else {
            unlink(file);
        }
        rd_fail(r, "EINVAL", "configuration rejected: %s", err ? err : "?");
        goto done;
    }
    pthread_mutex_lock(&d->mu);
    j->follow = follow;   /* meta groups: the client waits for the re-render */
    pthread_mutex_unlock(&d->mu);
    rd_log(RD_LOG_INFO, "%s: group %s %s by %s", j->args[0], j->args[1],
           del ? "deleted" : created ? "created" : "updated", j->peer);
    r->ok = 1;
    r->message = strdup(del ? "deleted" : created ? "created" : "updated");
    if (!del && asprintf(&r->body, "#key\tvalue\nid\t%s\ntype\t%s\nversion\t%s\npackages\t%zu\n",
                         g->id, g->meta ? "meta" : "semantic", g->version ? g->version : "1",
                         g->npackages) < 0) {
        r->body = NULL;
    }
    rcode = 0;
done:
    rd_repo_cfg_free(&view);
out:
    rd_cfg_put(d, cfg);
    free(file);
    free(backup);
    free(err);
    return rcode;
}

/* ------------------------------------------------------------------ */
/* runners                                                             */
/* ------------------------------------------------------------------ */

static void rd_set_state(rd_daemon_t *d, rd_repo_t *repo, rd_repo_state_t state,
                         const char *error)
{
    pthread_mutex_lock(&d->mu);
    repo->state = state;
    if (error) {
        free(repo->error);
        repo->error = strdup(error);
    }
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
}

static void rd_run_batch(rd_daemon_t *d, rd_repo_t *repo, rd_job_t **batch, size_t n)
{
    rd_result_t *res = (rd_result_t *)calloc(n ? n : 1, sizeof(*res));
    int needs_render = 0;
    int full = 0;
    int need_sync = 0;
    int render_failed = 0;
    char *render_error = NULL;
    size_t i;

    if (!res) {
        for (i = 0; i < n; i++) {
            rd_job_finish(d, batch[i], 0, "EIO", "out of memory", NULL);
        }
        return;
    }
    for (i = 0; i < n; i++) {
        rd_job_t *j = batch[i];
        rd_result_t *r = &res[i];
        int removed;

        pthread_mutex_lock(&d->mu);
        removed = repo->removed;
        pthread_mutex_unlock(&d->mu);
        if (removed) {
            rd_fail(r, "ENOENT", "repository %s was removed", repo->cfg.name);
            continue;
        }
        switch (j->kind) {
        case RD_JOB_LOAD: {
            char *error = NULL;
            int nr = 0;
            /* LOAD <repo> <mode> (explicit) or the startup/reload load (no args) */
            int mode = j->nargs > 0 ? rd_start_parse(j->args[0]) : -1;
            if (rd_repo_load(d, repo, mode, j->nargs > 0, &nr, &error) != 0) {
                rd_set_state(d, repo, RD_REPO_ERROR, error);
                rd_fail(r, "EIO", "%s", error ? error : "load failed");
            } else {
                rd_set_state(d, repo, RD_REPO_READY, NULL);
                needs_render |= nr;
                rd_done(r, "loaded");
            }
            free(error);
            break;
        }
        case RD_JOB_REGISTER:
            if (step_register(repo, j, r) == 0) {
                needs_render = 1;
            }
            break;
        case RD_JOB_DELETE:
            need_sync |= step_delete(repo, j, r) == 0;
            break;
        case RD_JOB_DISABLE:
            need_sync |= step_toggle(repo, j, r, 0) == 0;
            break;
        case RD_JOB_ENABLE:
            need_sync |= step_toggle(repo, j, r, 1) == 0;
            break;
        case RD_JOB_ALIAS:
            need_sync |= step_alias(repo, j, r) == 0;
            break;
        case RD_JOB_UNALIAS:
            need_sync |= step_unalias(repo, j, r) == 0;
            break;
        case RD_JOB_EDIT:
            if (step_edit(repo, j, r) == 0) {
                needs_render = 1;
            }
            break;
        case RD_JOB_RENDER:
            need_sync = 1;
            needs_render = 1;
            full |= j->nargs > 0 && !strcmp(j->args[0], "full");
            rd_done(r, "rendered");
            break;
        default:
            rd_fail(r, "EINVAL", "unexpected job");
            break;
        }
    }
    if (need_sync) {
        int changed = 0;
        if (rd_repo_sync(d, repo, &changed, &render_error) != 0) {
            render_failed = 1;
        }
        needs_render |= changed;
    }
    if (!render_failed && needs_render) {
        render_failed = rd_repo_render(d, repo, full, &render_error) != 0;
    }
    for (i = 0; i < n; i++) {
        rd_result_t *r = &res[i];
        if (r->ok && r->pending && render_failed) {
            char *msg = NULL;
            if (asprintf(&msg, "%s, but metadata failed: %s", r->message ? r->message : "done",
                         render_error ? render_error : "render failed") < 0) {
                msg = NULL;
            }
            rd_job_finish(d, batch[i], 0, "EIO", msg, NULL);
            free(msg);
        } else {
            rd_job_finish(d, batch[i], r->ok, r->ok ? NULL : (r->code ? r->code : "EIO"),
                          r->message, r->body);
        }
        free(r->code);
        free(r->message);
        free(r->body);
    }
    free(render_error);
    free(res);
}

static void rd_run_exclusive(rd_daemon_t *d, rd_job_t *j)
{
    rd_result_t r;

    memset(&r, 0, sizeof(r));
    switch (j->kind) {
    case RD_JOB_RELOAD: step_reload(d, j, &r); break;
    case RD_JOB_REPO_CREATE: step_repo_create(d, j, &r); break;
    case RD_JOB_REPO_DELETE: step_repo_delete(d, j, &r); break;
    case RD_JOB_GROUP_SET: step_group(d, j, &r, 0); break;
    case RD_JOB_GROUP_DELETE: step_group(d, j, &r, 1); break;
    default: rd_fail(&r, "EINVAL", "unexpected job"); break;
    }
    rd_job_finish(d, j, r.ok, r.ok ? NULL : (r.code ? r.code : "EIO"), r.message, r.body);
    free(r.code);
    free(r.message);
    free(r.body);
}

static void *rd_runner(void *arg)
{
    rd_daemon_t *d = (rd_daemon_t *)arg;

    pthread_mutex_lock(&d->mu);
    for (;;) {
        rd_job_t *pick = NULL;
        rd_job_t *j;

        while (!d->stopping) {
            for (j = d->jobs; j; j = j->next) {
                if (j->state != RD_JOB_QUEUED) {
                    continue;
                }
                if (rd_job_exclusive(j->kind)) {
                    /* barrier: runs alone, nothing behind it starts first */
                    if (!d->jobs_running && !d->exclusive) {
                        pick = j;
                    }
                    break;
                }
                if (d->exclusive) {
                    break;
                }
                if (j->repo && j->repo->busy) {
                    continue;
                }
                pick = j;
                break;
            }
            if (pick) {
                break;
            }
            pthread_cond_wait(&d->cv, &d->mu);
        }
        if (d->stopping) {
            break;
        }
        if (rd_job_exclusive(pick->kind)) {
            d->exclusive = 1;
            pick->state = RD_JOB_RUNNING;
            pick->started = rd_now_ms();
            d->jobs_queued--;
            d->jobs_running++;
            pthread_mutex_unlock(&d->mu);
            rd_run_exclusive(d, pick);
            pthread_mutex_lock(&d->mu);
            d->exclusive = 0;
            pthread_cond_broadcast(&d->cv);
            continue;
        }
        {
            rd_repo_t *repo = pick->repo;
            rd_job_t **batch = NULL;
            size_t n = 0;

            repo->busy = 1;
            repo->refs++;
            /* everything queued for this repository up to the next barrier */
            for (j = pick; j; j = j->next) {
                if (rd_job_exclusive(j->kind) && j->state == RD_JOB_QUEUED) {
                    break;
                }
                if (j->state != RD_JOB_QUEUED || j->repo != repo) {
                    continue;
                }
                {
                    rd_job_t **grown = (rd_job_t **)realloc(batch, (n + 1) * sizeof(*batch));
                    if (!grown) {
                        break;
                    }
                    batch = grown;
                }
                batch[n++] = j;
                j->state = RD_JOB_RUNNING;
                j->started = rd_now_ms();
                d->jobs_queued--;
                d->jobs_running++;
            }
            pthread_mutex_unlock(&d->mu);
            if (n > 1) {
                rd_log(RD_LOG_DEBUG, "%s: batch of %zu jobs", repo->cfg.name, n);
            }
            rd_run_batch(d, repo, batch, n);
            free(batch);
            pthread_mutex_lock(&d->mu);
            repo->busy = 0;
            pthread_cond_broadcast(&d->cv);
            pthread_mutex_unlock(&d->mu);
            rd_repo_put(d, repo);
            pthread_mutex_lock(&d->mu);
        }
    }
    pthread_mutex_unlock(&d->mu);
    return NULL;
}

int rd_jobs_start(rd_daemon_t *d)
{
    size_t i;
    size_t n = d->cfg->workers ? d->cfg->workers : 4;

    d->runners = (pthread_t *)calloc(n, sizeof(pthread_t));
    if (!d->runners) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (pthread_create(&d->runners[i], NULL, rd_runner, d) != 0) {
            break;
        }
        d->nrunners++;
    }
    return d->nrunners ? 0 : -1;
}

void rd_jobs_stop(rd_daemon_t *d)
{
    size_t i;

    pthread_mutex_lock(&d->mu);
    d->stopping = 1;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
    for (i = 0; i < d->nrunners; i++) {
        pthread_join(d->runners[i], NULL);
    }
    free(d->runners);
    d->runners = NULL;
    d->nrunners = 0;
}
