#define _GNU_SOURCE
#include "repoctld.h"

#include "rc_proto.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/*
 * Main thread: an event loop that never blocks on repository work.
 *   - accept() and read the request line of every connection without
 *     blocking (poll + MSG_PEEK), with a deadline per connection;
 *   - PING / STATUS are answered right here (they only take d->mu, which is
 *     never held during I/O), so health checks work while runners render;
 *   - every other request is handed to a detached client thread.
 */

/* signal flags: the only process-wide variables, set by handlers */
static volatile sig_atomic_t rd_stop;
static volatile sig_atomic_t rd_hup;

static void rd_on_signal(int sig)
{
    if (sig == SIGHUP) {
        rd_hup = 1;
    } else {
        rd_stop = 1;
    }
}

static int rd_listen(const rd_config_t *cfg)
{
    struct sockaddr_un addr;
    int fd;
    int probe;
    mode_t old;

    if (strlen(cfg->socket) >= sizeof(addr.sun_path)) {
        rd_log(RD_LOG_ERROR, "socket path too long: %s", cfg->socket);
        return -1;
    }
    /* refuse to steal the socket of a live daemon; remove a stale one */
    probe = rc_unix_connect(cfg->socket);
    if (probe >= 0) {
        close(probe);
        rd_log(RD_LOG_ERROR, "another repoctld is listening on %s", cfg->socket);
        return -1;
    }
    unlink(cfg->socket);
    {
        char *dir = strdup(cfg->socket);
        char *slash = dir ? strrchr(dir, '/') : NULL;
        if (slash && slash != dir) {
            *slash = '\0';
            rd_mkdirs(dir, 0755);
        }
        free(dir);
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        rd_log(RD_LOG_ERROR, "socket: %s", strerror(errno));
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, cfg->socket, strlen(cfg->socket) + 1);
    old = umask(0177);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        umask(old);
        rd_log(RD_LOG_ERROR, "bind %s: %s", cfg->socket, strerror(errno));
        close(fd);
        return -1;
    }
    umask(old);
    if (cfg->socket_group) {
        struct group *gr = getgrnam(cfg->socket_group);
        if (!gr || chown(cfg->socket, (uid_t)-1, gr->gr_gid) != 0) {
            rd_log(RD_LOG_ERROR, "cannot set socket group %s", cfg->socket_group);
            close(fd);
            return -1;
        }
    }
    if (chmod(cfg->socket, (mode_t)cfg->socket_mode) != 0 || listen(fd, 256) != 0) {
        rd_log(RD_LOG_ERROR, "listen %s: %s", cfg->socket, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* ------------------------------------------------------------------ */
/* pending connections (request line not complete yet)                 */
/* ------------------------------------------------------------------ */

#define RD_PENDING_MAX 512
#define RD_LINE_DEADLINE_MS 30000

typedef struct rd_conn {
    int fd;
    uid_t uid;
    gid_t gid;
    pid_t pid;
    long long deadline;
} rd_conn_t;

typedef struct rd_client {
    rd_daemon_t *d;
    int fd;
    char **argv;
    size_t argc;
    uid_t uid;
    gid_t gid;
    pid_t pid;
} rd_client_t;

static void *rd_client_main(void *arg)
{
    rd_client_t *c = (rd_client_t *)arg;
    rd_daemon_t *d = c->d;

    rd_handle_request(d, c->fd, c->argv, c->argc, c->uid, c->gid, c->pid);
    close(c->fd);
    free(c);
    pthread_mutex_lock(&d->mu);
    d->clients--;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
    return NULL;
}

/* Best effort reply from the main thread: never blocks. */
static void rd_reply_now(int fd, const char *text)
{
    size_t len = strlen(text);
    size_t off = 0;

    while (off < len) {
        ssize_t n = send(fd, text + off, len - off, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n <= 0) {
            break;
        }
        off += (size_t)n;
    }
}

/* PING/STATUS may be answered without NSS lookups only for trusted peers. */
static int rd_peer_trivially_allowed(rd_daemon_t *d, uid_t uid)
{
    int ok;

    if (uid == 0 || uid == geteuid()) {
        return 1;
    }
    pthread_mutex_lock(&d->mu);
    ok = d->cfg && !d->cfg->nallow_users && !d->cfg->nallow_groups;
    pthread_mutex_unlock(&d->mu);
    return ok;
}

/*
 * Try to complete the request line of `c`. Returns 1 when the connection was
 * consumed (answered or handed off), 0 when more bytes are needed.
 */
static int rd_conn_ready(rd_daemon_t *d, rd_conn_t *c, char *buf, size_t bufsize)
{
    ssize_t n = recv(c->fd, buf, bufsize, MSG_PEEK | MSG_DONTWAIT);
    char *nl;
    size_t linelen;
    char **argv = NULL;
    size_t argc = 0;
    int flags;

    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return 0;
    }
    if (n <= 0) {
        close(c->fd);
        return 1;
    }
    nl = (char *)memchr(buf, '\n', (size_t)n);
    if (!nl) {
        if ((size_t)n >= bufsize) {
            rd_reply_now(c->fd, "ERR EINVAL request line too long\n");
            close(c->fd);
            return 1;
        }
        return 0;
    }
    /* consume exactly the line: an UPLOAD payload stays in the socket */
    linelen = (size_t)(nl - buf) + 1;
    if (recv(c->fd, buf, linelen, MSG_DONTWAIT) != (ssize_t)linelen) {
        close(c->fd);
        return 1;
    }
    buf[linelen - 1] = '\0';
    if (linelen >= 2 && buf[linelen - 2] == '\r') {
        buf[linelen - 2] = '\0';
    }
    if (rc_split_args(buf, &argv, &argc) != 0 || !argc) {
        rc_argv_free(argv, argc);
        rd_reply_now(c->fd, "ERR EINVAL malformed request\n");
        close(c->fd);
        return 1;
    }
    if ((!strcasecmp(argv[0], "PING") || !strcasecmp(argv[0], "STATUS")) &&
        rd_peer_trivially_allowed(d, c->uid)) {
        char *text = rd_status_text(d, !strcasecmp(argv[0], "PING"));
        rd_reply_now(c->fd, text ? text : "ERR EIO out of memory\n");
        free(text);
        rc_argv_free(argv, argc);
        close(c->fd);
        return 1;
    }
    {
        rd_client_t *cl;
        pthread_t tid;
        pthread_attr_t attr;
        unsigned max;
        int busy;

        pthread_mutex_lock(&d->mu);
        max = d->cfg && d->cfg->max_clients ? d->cfg->max_clients : 128;
        busy = d->clients >= max || d->stopping;
        if (!busy) {
            d->clients++;
        }
        pthread_mutex_unlock(&d->mu);
        if (busy) {
            rd_reply_now(c->fd, "ERR EBUSY too many concurrent clients, retry later\n");
            rc_argv_free(argv, argc);
            close(c->fd);
            return 1;
        }
        /* the client thread does blocking I/O with timeouts */
        flags = fcntl(c->fd, F_GETFL);
        if (flags >= 0) {
            fcntl(c->fd, F_SETFL, flags & ~O_NONBLOCK);
        }
        {
            rd_config_t *cfg = rd_cfg_get(d);
            rc_socket_timeouts(c->fd, cfg ? cfg->timeout : 300);
            rd_cfg_put(d, cfg);
        }
        cl = (rd_client_t *)calloc(1, sizeof(*cl));
        if (cl) {
            cl->d = d;
            cl->fd = c->fd;
            cl->argv = argv;
            cl->argc = argc;
            cl->uid = c->uid;
            cl->gid = c->gid;
            cl->pid = c->pid;
        }
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (!cl || pthread_create(&tid, &attr, rd_client_main, cl) != 0) {
            pthread_attr_destroy(&attr);
            rd_reply_now(c->fd, "ERR EBUSY cannot start a client thread\n");
            rc_argv_free(argv, argc);
            free(cl);
            close(c->fd);
            pthread_mutex_lock(&d->mu);
            d->clients--;
            pthread_mutex_unlock(&d->mu);
            return 1;
        }
        pthread_attr_destroy(&attr);
    }
    return 1;
}

static void rd_usage(FILE *out)
{
    fprintf(out,
            "usage: repoctld [-c config] [-t] [-V]\n"
            "  -c FILE   configuration (default /etc/repoctl/repoctld.conf)\n"
            "  -t        test the configuration and modules, then exit\n"
            "  -V        print version\n"
            "signals: SIGHUP reloads the configuration, SIGTERM/SIGINT stop\n");
}

static int rd_test_config(const char *config)
{
    rd_config_t cfg;
    char *error = NULL;
    size_t k;
    int bad = 0;

    /* syntax + module check only: no root lock, safe while the daemon runs */
    if (rd_config_load(config, &cfg, &error) != 0) {
        fprintf(stderr, "repoctld: %s\n", error ? error : "invalid configuration");
        free(error);
        return 1;
    }
    for (k = 0; k < cfg.nmodules; k++) {
        package_parser_t *p = packlib_module_fload(cfg.modules[k].path);
        if (!p) {
            fprintf(stderr, "repoctld: cannot load module %s (%s)\n", cfg.modules[k].name,
                    cfg.modules[k].path);
            bad = 1;
        }
        packlib_module_unload(p);
    }
    if (!bad) {
        printf("repoctld: configuration %s is valid (%zu modules, %zu repositories)\n", config,
               cfg.nmodules, cfg.nrepos);
    }
    rd_config_free(&cfg);
    return bad;
}

int main(int argc, char **argv)
{
    const char *config = getenv("REPOCTLD_CONFIG");
    rd_daemon_t d;
    char *error = NULL;
    struct sigaction sa;
    rd_conn_t *pending;
    size_t npending = 0;
    struct pollfd *pfds;
    char *linebuf;
    int lfd;
    int opt;
    int test = 0;
    size_t i;

    if (!config) {
        config = "/etc/repoctl/repoctld.conf";
    }
    while ((opt = getopt(argc, argv, "c:tVh")) != -1) {
        switch (opt) {
        case 'c': config = optarg; break;
        case 't': test = 1; break;
        case 'V': printf("repoctld %s\n", REPOCTLD_VERSION); return 0;
        case 'h': rd_usage(stdout); return 0;
        default: rd_usage(stderr); return 2;
        }
    }
    if (test) {
        /* after the loop, so "-t -c FILE" tests FILE */
        return rd_test_config(config);
    }
    if (rd_daemon_open(&d, config, &error) != 0) {
        fprintf(stderr, "repoctld: %s\n", error ? error : "cannot start");
        free(error);
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = rd_on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    lfd = rd_listen(d.cfg);
    if (lfd < 0) {
        rd_daemon_close(&d);
        return 1;
    }
    if (rd_jobs_start(&d) != 0) {
        rd_log(RD_LOG_ERROR, "cannot start job runners");
        close(lfd);
        rd_daemon_close(&d);
        return 1;
    }
    /* repositories load in the background: the socket answers right away */
    {
        rd_repo_t **list;
        size_t n;

        pthread_mutex_lock(&d.mu);
        n = d.nrepos;
        list = (rd_repo_t **)calloc(n ? n : 1, sizeof(*list));
        for (i = 0; list && i < n; i++) {
            list[i] = d.repos[i];
            list[i]->refs++;
        }
        pthread_mutex_unlock(&d.mu);
        for (i = 0; list && i < n; i++) {
            rd_job_submit(&d, RD_JOB_LOAD, list[i], NULL, 0, "startup");
            rd_repo_put(&d, list[i]);
        }
        free(list);
    }
    rd_log(RD_LOG_INFO, "listening on %s, root %s, %zu modules, %zu repositories, %zu workers",
           d.cfg->socket, d.cfg->root, d.nmodules, d.nrepos, d.nrunners);

    pending = (rd_conn_t *)calloc(RD_PENDING_MAX, sizeof(*pending));
    pfds = (struct pollfd *)calloc(RD_PENDING_MAX + 1, sizeof(*pfds));
    linebuf = (char *)malloc(RC_PROTO_MAX_LINE + 1);
    if (!pending || !pfds || !linebuf) {
        rd_log(RD_LOG_ERROR, "out of memory");
        rd_stop = 1;
    }
    while (!rd_stop) {
        long long now;
        int timeout = 1000;
        int nready;

        if (rd_hup) {
            rd_hup = 0;
            /* reloading is a job: the main thread never waits for it */
            rd_job_submit(&d, RD_JOB_RELOAD, NULL, NULL, 0, "SIGHUP");
        }
        pfds[0].fd = lfd;
        pfds[0].events = npending < RD_PENDING_MAX ? POLLIN : 0;
        pfds[0].revents = 0;
        for (i = 0; i < npending; i++) {
            pfds[i + 1].fd = pending[i].fd;
            pfds[i + 1].events = POLLIN;
            pfds[i + 1].revents = 0;
        }
        nready = poll(pfds, npending + 1, timeout);
        if (nready < 0 && errno != EINTR) {
            rd_log(RD_LOG_WARN, "poll: %s", strerror(errno));
        }
        now = rd_now_ms();
        /* existing connections first (indices stay valid while compacting) */
        {
            size_t w = 0;
            for (i = 0; i < npending; i++) {
                int done = 0;
                if (nready > 0 && (pfds[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) {
                    done = rd_conn_ready(&d, &pending[i], linebuf, RC_PROTO_MAX_LINE);
                }
                if (!done && now > pending[i].deadline) {
                    rd_reply_now(pending[i].fd, "ERR EINVAL request line timeout\n");
                    close(pending[i].fd);
                    done = 1;
                }
                if (!done) {
                    pending[w++] = pending[i];
                }
            }
            npending = w;
        }
        if (nready > 0 && (pfds[0].revents & POLLIN)) {
            for (;;) {
                struct ucred cred;
                socklen_t len = sizeof(cred);
                int c;

                if (npending >= RD_PENDING_MAX) {
                    break;
                }
                c = accept4(lfd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (c < 0) {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        rd_log(RD_LOG_WARN, "accept: %s", strerror(errno));
                    }
                    break;
                }
                memset(&cred, 0, sizeof(cred));
                if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
                    close(c);
                    continue;
                }
                pending[npending].fd = c;
                pending[npending].uid = cred.uid;
                pending[npending].gid = cred.gid;
                pending[npending].pid = cred.pid;
                pending[npending].deadline = now + RD_LINE_DEADLINE_MS;
                /* the request line is usually already there */
                if (!rd_conn_ready(&d, &pending[npending], linebuf, RC_PROTO_MAX_LINE)) {
                    npending++;
                }
            }
        }
    }
    rd_log(RD_LOG_INFO, "stopping");
    close(lfd);
    unlink(d.cfg->socket);
    for (i = 0; i < npending; i++) {
        close(pending[i].fd);
    }
    /* finish running batches, wake waiters, let client threads drain */
    rd_jobs_stop(&d);
    {
        long long until = rd_now_ms() + 10000;
        pthread_mutex_lock(&d.mu);
        while (d.clients && rd_now_ms() < until) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;
            pthread_cond_timedwait(&d.cv, &d.mu, &ts);
        }
        i = d.clients;
        pthread_mutex_unlock(&d.mu);
        if (i) {
            rd_log(RD_LOG_WARN, "%zu client(s) still connected at exit", i);
            free(pending);
            free(pfds);
            free(linebuf);
            return 0;   /* do not free state still used by those threads */
        }
    }
    free(pending);
    free(pfds);
    free(linebuf);
    rd_daemon_close(&d);
    return 0;
}
