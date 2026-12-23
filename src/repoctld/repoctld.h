#ifndef REPOCTLD_H
#define REPOCTLD_H

#include <pthread.h>
#include <stddef.h>
#include <sys/types.h>

#include "packlib.h"
#include "repolib.h"
#include "rc_conf.h"

#define REPOCTLD_VERSION "1.8.1"

/*
 * Threading model
 * ---------------
 *   main thread    accept(), reads the request line without blocking and
 *                  answers PING / STATUS itself; never waits for a lock that
 *                  is held during I/O. Everything else goes to a client thread.
 *   client threads one per connection: read-only commands run directly under
 *                  the repository read lock; mutations become jobs.
 *   job runners    `workers` threads. A runner takes every queued job of one
 *                  repository (a batch), applies them to the filesystem, then
 *                  renders the metadata ONCE for the whole batch. Different
 *                  repositories are processed in parallel; one repository is
 *                  never processed by two runners. Daemon-wide jobs (reload,
 *                  repo-create/delete) run alone.
 *
 * State
 * -----
 * Nothing is persisted by the daemon. Repository records are rebuilt from the
 * rendered metadata (repolib_repository_index) and the pool layout; only
 * files that the metadata does not describe are parsed. Records are compact:
 * name, version, arch, summary, relations, location, size and the segment
 * "beacons" -- package files and full package models are released as soon as
 * a render has materialised them.
 */

/* ------------------------------------------------------------------ */
/* configuration (parsed from nginx-style files, nothing else)        */
/* ------------------------------------------------------------------ */

typedef struct rd_module_cfg {
    char *name;
    char *path;
} rd_module_cfg_t;

/*
 * Package group (config only; no state):
 *   meta      rendered natively by the module (rpm comps -> dnf groupinstall,
 *             pacman %GROUPS% -> pacman -S <group>, deb meta-package)
 *   semantic  only a label for people and tools (UI, NAMES filter)
 * Defined inline in `repository { group <id> { ... } }` (read-only) or in
 * `<repository_dir>/<repo>.groups.conf` as `groups <repo> { group ... }`
 * (editable with GROUP-SET / GROUP-DELETE).
 */
typedef struct rd_group {
    char *id;
    int meta;
    char *name;
    char *description;
    char *version;          /* meta: native version, bumped on membership change */
    char **packages;
    size_t npackages;
    int editable;
} rd_group_t;

typedef struct rd_repo_cfg {
    char *name;
    char *format;
    char *path;          /* absolute */
    char **keys;         /* every other directive -> repository attribute */
    char **values;       /* space-joined arguments */
    size_t nattrs;
    char *origin;        /* config file that defined it */
    int start_from;      /* RD_START_*, -1 = daemon.start_from */
    rd_group_t *groups;
    size_t ngroups;
} rd_repo_cfg_t;

#define RD_RENDER_NEVER 0
#define RD_RENDER_AUTO 1
#define RD_RENDER_ALWAYS 2

/* start_from: where the in-memory records of a repository come from on load */
#define RD_START_AUTO 0       /* rendered metadata + parse files it does not describe */
#define RD_START_METADATA 1   /* rendered metadata only; other files stay unparsed */
#define RD_START_POOL 2       /* parse every package file, ignore the metadata */

const char *rd_start_str(int mode);
int rd_start_parse(const char *s);

typedef struct rd_config {
    char *file;
    char *root;
    char *socket;
    unsigned socket_mode;
    char *socket_group;
    char **allow_users;
    size_t nallow_users;
    char **allow_groups;
    size_t nallow_groups;
    unsigned long long max_upload;
    unsigned timeout;
    char *repository_dir;   /* where REPO-CREATE writes <name>.conf */
    int render_on_start;    /* RD_RENDER_* */
    int start_from;         /* RD_START_* */
    int log_level;          /* 0 error, 1 warn, 2 info, 3 debug */
    unsigned workers;       /* job runner threads */
    unsigned max_clients;   /* concurrent client threads */
    unsigned job_history;   /* finished jobs kept for JOBS/JOB */
    rd_module_cfg_t *modules;
    size_t nmodules;
    rd_repo_cfg_t *repos;
    size_t nrepos;
    unsigned refs;          /* runtime: holders besides the daemon (d->mu) */
} rd_config_t;

int rd_config_load(const char *path, rd_config_t *cfg, char **error);
void rd_group_free(rd_group_t *g);
int rd_group_attrs(const rd_repo_cfg_t *r, int (*fn)(void *, const char *, const char *),
                   void *ctx);
void rd_config_free(rd_config_t *cfg);
const rd_repo_cfg_t *rd_config_repo(const rd_config_t *cfg, const char *name);
int rd_repo_cfg_copy(const rd_repo_cfg_t *src, rd_repo_cfg_t *dst);
void rd_repo_cfg_free(rd_repo_cfg_t *cfg);
int rd_repo_cfg_attrs_equal(const rd_repo_cfg_t *a, const rd_repo_cfg_t *b);
int rd_repo_cfg_same(const rd_repo_cfg_t *a, const rd_repo_cfg_t *b);

/* ------------------------------------------------------------------ */
/* runtime objects                                                     */
/* ------------------------------------------------------------------ */

/* One stored file: compact record derived from metadata or the file. */
typedef struct rd_entry {
    char *relpath;           /* pool/<name>/<version>[.disabled]/<file> */
    char *dir_name;          /* <name> from the path */
    char *dir_version;       /* <version> from the path */
    char *file;
    int disabled;
    unsigned long long size;
    long long mtime;
    unsigned long long inode;
    unsigned long long device;
    int valid;               /* the module understood it */
    int full;                /* pkg is the complete model parsed from the file */
    int pending;             /* not parsed yet: pkg is a stub from the path */
    int moved;               /* scan bookkeeping */
    package_t pkg;
} rd_entry_t;

typedef struct rd_alias {
    char *name;
    char *alias;
    char *version;
} rd_alias_t;

typedef struct rd_module {
    char *name;
    char *path;
    package_parser_t *parser;
    int has_index;
    int has_import;
    unsigned refs;           /* d->mu */
} rd_module_t;

typedef enum rd_repo_state {
    RD_REPO_LOADING = 0,
    RD_REPO_READY,
    RD_REPO_ERROR
} rd_repo_state_t;

typedef struct rd_repo {
    rd_repo_cfg_t cfg;          /* owned copy; changed only under lock (write) */
    rd_module_t *module;        /* reference */
    pthread_rwlock_t lock;      /* entries, aliases, cfg */
    rd_entry_t *entries;        /* sorted by relpath */
    size_t nentries;
    rd_alias_t *aliases;
    size_t naliases;
    /* protected by d->mu */
    rd_repo_state_t state;
    int busy;                   /* a runner owns the repository */
    int removed;
    unsigned refs;
    char *error;                /* last load/render error */
    long long rendered_at;      /* ms since epoch, 0 = not in this process */
    long long render_ms;
    size_t render_written;
    size_t render_reused;       /* records taken from metadata at last sync */
    size_t render_parsed;
    long long load_ms;
    int load_mode;              /* RD_START_* of the last load */
    unsigned long long renders;
    size_t count_names;         /* package names (enabled or disabled) */
    size_t count_files;         /* valid package files */
    size_t count_disabled;
    size_t count_groups;        /* groups of the current cfg (atomic, for REPOS) */
} rd_repo_t;

typedef enum rd_job_kind {
    RD_JOB_LOAD = 0,
    RD_JOB_REGISTER,
    RD_JOB_DELETE,
    RD_JOB_DISABLE,
    RD_JOB_ENABLE,
    RD_JOB_ALIAS,
    RD_JOB_UNALIAS,
    RD_JOB_RENDER,
    RD_JOB_EDIT,
    /* daemon-wide (exclusive) */
    RD_JOB_RELOAD,
    RD_JOB_REPO_CREATE,
    RD_JOB_REPO_DELETE,
    RD_JOB_GROUP_SET,
    RD_JOB_GROUP_DELETE
} rd_job_kind_t;

typedef enum rd_job_state {
    RD_JOB_QUEUED = 0,
    RD_JOB_RUNNING,
    RD_JOB_DONE,
    RD_JOB_FAILED
} rd_job_state_t;

typedef struct rd_job {
    unsigned long long id;
    rd_job_kind_t kind;
    rd_job_state_t state;
    rd_repo_t *repo;            /* reference, NULL for daemon-wide jobs */
    char *repo_name;
    char **args;
    size_t nargs;
    char *peer;
    long long created;          /* ms since epoch */
    long long started;
    long long finished;
    char *code;                 /* error code (ERR <code>) */
    char *message;              /* status line text */
    char *body;                 /* response body (tabular), may be NULL */
    unsigned long long follow;  /* job to wait for after this one (repo-create) */
    unsigned waiters;
    struct rd_job *next;
} rd_job_t;

typedef struct rd_daemon {
    rd_config_t *cfg;           /* current configuration (d->mu to swap) */
    char *config_path;
    pthread_mutex_t mu;         /* repos/modules arrays, jobs, counters, states */
    pthread_cond_t cv;          /* job queue / job state / repository state */
    rd_module_t **modules;
    size_t nmodules;
    rd_repo_t **repos;
    size_t nrepos;
    rd_job_t *jobs;             /* FIFO: queued, running and recent finished */
    rd_job_t *jobs_tail;
    unsigned long long next_job;
    unsigned long long jobs_done;
    unsigned long long jobs_failed;
    size_t jobs_queued;
    size_t jobs_running;
    size_t clients;
    int stopping;
    int exclusive;              /* a daemon-wide job is running */
    pthread_t *runners;
    size_t nrunners;
    int lock_fd;
    long long started;
} rd_daemon_t;

/* lifecycle (store.c) */
int rd_daemon_open(rd_daemon_t *d, const char *config_path, char **error);
void rd_daemon_close(rd_daemon_t *d);
/*
 * Swap in a new configuration; runs inside an exclusive job. New
 * repositories get a LOAD job; *load_job receives the id of the one for
 * repository `want` (optional).
 */
int rd_daemon_reload(rd_daemon_t *d, const char *want, unsigned long long *load_job,
                     char **error);

/* references (store.c); rd_repo_get returns NULL for unknown names */
rd_repo_t *rd_repo_get(rd_daemon_t *d, const char *name);
void rd_repo_put(rd_daemon_t *d, rd_repo_t *repo);
void rd_repo_unref_locked(rd_repo_t *repo);   /* d->mu held */
/* Snapshot of the current configuration; release with rd_cfg_put. */
rd_config_t *rd_cfg_get(rd_daemon_t *d);
void rd_cfg_put(rd_daemon_t *d, rd_config_t *cfg);
/* Wait (client threads only) until the repository finished loading. */
int rd_repo_wait_ready(rd_daemon_t *d, rd_repo_t *repo, unsigned timeout_s);
const char *rd_repo_state_str(rd_repo_state_t state);

/* store (store.c) -- runner side */
/* mode: RD_START_* or -1 for the configured one; explicit: render if changed
 * regardless of render_on_start */
int rd_repo_load(rd_daemon_t *d, rd_repo_t *repo, int mode, int explicit_load,
                 int *needs_render, char **error);
int rd_repo_sync(rd_daemon_t *d, rd_repo_t *repo, int *changed, char **error);
/* full: ignore reusable segments (needed after repository attributes changed) */
int rd_repo_render(rd_daemon_t *d, rd_repo_t *repo, int full, char **error);
rd_entry_t *rd_repo_entry_put(rd_repo_t *repo, const char *relpath, package_t *pkg);
/* reader side: builds a register over the compact records (borrowed) */
int rd_repo_build(rd_repo_t *repo, int include_disabled, repolib_repository_t **out);
char *rd_version_key(const package_t *pkg);
int rd_remove_tree(const char *path);
int rd_mkdirs(const char *path, mode_t mode);
long long rd_now_ms(void);

/* jobs (jobs.c) */
int rd_jobs_start(rd_daemon_t *d);
void rd_jobs_stop(rd_daemon_t *d);
/* Queue a job; takes ownership of args. Returns the job id (0 on failure). */
/* EDIT: 1 if `key` names an editable package field (jobs.c) */
int rd_edit_key_valid(const char *key);
unsigned long long rd_job_submit(rd_daemon_t *d, rd_job_kind_t kind, rd_repo_t *repo,
                                 char **args, size_t nargs, const char *peer);
/*
 * Wait for a job to finish and copy its outcome (each out pointer optional,
 * malloc()ed). Returns 0 when it succeeded, 1 failed, -1 unknown job.
 */
int rd_job_wait(rd_daemon_t *d, unsigned long long id, int *state, char **code,
                char **message, char **body);
const char *rd_job_kind_str(rd_job_kind_t kind);
const char *rd_job_state_str(rd_job_state_t state);

/* command dispatch (commands.c); takes ownership of argv */
void rd_handle_request(rd_daemon_t *d, int fd, char **argv, size_t argc, uid_t uid,
                       gid_t gid, pid_t pid);
int rd_peer_allowed(const rd_config_t *cfg, uid_t uid, gid_t gid);
/* PING / STATUS answers (main thread): uses d->mu only */
char *rd_status_text(rd_daemon_t *d, int ping);

/* logging (stderr; systemd/journald adds timestamps when present) */
void rd_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void rd_log_set_level(int level);

#define RD_LOG_ERROR 0
#define RD_LOG_WARN 1
#define RD_LOG_INFO 2
#define RD_LOG_DEBUG 3

#endif /* REPOCTLD_H */
