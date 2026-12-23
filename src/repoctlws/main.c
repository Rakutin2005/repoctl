#define _GNU_SOURCE
/*
 * repoctlws -- HTTP/REST gateway to the repoctld UNIX socket.
 *
 * It authenticates (Basic: config users or PAM/SSSD; Bearer: OAuth 2.0 JWT;
 * Negotiate: Kerberos/SPNEGO), authorizes (RBAC roles + ACL rules) and
 * translates each request into exactly one repoctld command. It is never a
 * package authority: it stores nothing and serves no repository files.
 *
 * TLS is expected to be terminated by the front web server (nginx) or the
 * gateway is bound to a UNIX socket / loopback address.
 */

#include "ws.h"

#include "rc_json.h"
#include "rc_proto.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define WS_MAX_HEAD (64u * 1024u)

typedef struct ws_server {
    ws_config_t cfg;
    ws_auth_t *auth;
    pthread_mutex_t lock;
    unsigned active;
} ws_server_t;

typedef struct ws_conn {
    ws_server_t *srv;
    int fd;
    char peer[64];
} ws_conn_t;

typedef struct ws_req {
    char *method;
    char *path;          /* decoded path without query */
    char *query;         /* raw query string or NULL */
    char *authorization;
    char *expect;
    int xhr;             /* X-Requested-With: no Basic challenge (no browser popup) */
    long long content_length;
    int chunked;
    char *body_start;    /* bytes read past the header */
    size_t body_have;
    char **seg;          /* decoded path segments */
    size_t nseg;
} ws_req_t;

static volatile sig_atomic_t ws_stop;

static void ws_on_signal(int sig)
{
    (void)sig;
    ws_stop = 1;
}

/* ------------------------------------------------------------------ */
/* HTTP helpers                                                        */
/* ------------------------------------------------------------------ */

static const char *ws_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

static void ws_send(int fd, int status, const char *ctype, const char *extra_headers,
                    const char *body, size_t len)
{
    char *head = NULL;
    int n = asprintf(&head,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                     "Connection: close\r\n%s\r\n",
                     status, ws_reason(status), ctype, len, extra_headers ? extra_headers : "");
    if (n > 0) {
        rc_write_all(fd, head, (size_t)n);
        if (len) {
            rc_write_all(fd, body, len);
        }
    }
    free(head);
}

typedef struct ws_buf {
    char *d;
    size_t len;
    size_t cap;
} ws_buf_t;

static void ws_put(ws_buf_t *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        char *g;
        while (cap < b->len + n + 1) {
            cap *= 2;
        }
        g = (char *)realloc(b->d, cap);
        if (!g) {
            return;
        }
        b->d = g;
        b->cap = cap;
    }
    memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = '\0';
}

static void ws_puts(ws_buf_t *b, const char *s)
{
    ws_put(b, s, strlen(s));
}

static void ws_json_str(ws_buf_t *b, const char *s, size_t n)
{
    size_t i;

    ws_puts(b, "\"");
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            ws_put(b, esc, 2);
        } else if (c < 0x20) {
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            ws_puts(b, esc);
        } else {
            ws_put(b, (const char *)&c, 1);
        }
    }
    ws_puts(b, "\"");
}

static void ws_send_json_error(int fd, int status, const char *code, const char *msg,
                               const char *extra)
{
    ws_buf_t b;

    memset(&b, 0, sizeof(b));
    ws_puts(&b, "{\"ok\":false,\"error\":");
    ws_json_str(&b, code, strlen(code));
    ws_puts(&b, ",\"message\":");
    ws_json_str(&b, msg, strlen(msg));
    ws_puts(&b, "}\n");
    ws_send(fd, status, "application/json", extra, b.d ? b.d : "", b.len);
    free(b.d);
}

static int ws_hex(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Percent-decode; '+' only when `form`. Rejects NUL. */
static char *ws_urldecode(const char *s, size_t n, int form)
{
    char *out = (char *)malloc(n + 1);
    size_t i;
    size_t o = 0;

    if (!out) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        if (s[i] == '%') {
            int hi;
            int lo;
            if (i + 2 >= n) {
                free(out);
                return NULL;
            }
            hi = ws_hex(s[i + 1]);
            lo = ws_hex(s[i + 2]);
            if (hi < 0 || lo < 0 || (hi == 0 && lo == 0)) {
                free(out);
                return NULL;
            }
            out[o++] = (char)(hi * 16 + lo);
            i += 2;
        } else if (form && s[i] == '+') {
            out[o++] = ' ';
        } else {
            out[o++] = s[i];
        }
    }
    out[o] = '\0';
    return out;
}

/* Value of query parameter `key` (decoded, malloc()ed) or NULL. */
static char *ws_query(const ws_req_t *r, const char *key)
{
    const char *p = r->query;
    size_t klen = strlen(key);

    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > klen && !strncmp(p, key, klen) && p[klen] == '=') {
            return ws_urldecode(p + klen + 1, len - klen - 1, 1);
        }
        if (len == klen && !strncmp(p, key, klen)) {
            return strdup("");
        }
        p = amp ? amp + 1 : NULL;
    }
    return NULL;
}

static void ws_req_free(ws_req_t *r)
{
    size_t i;

    free(r->method);
    free(r->path);
    free(r->query);
    free(r->authorization);
    free(r->expect);
    free(r->body_start);
    for (i = 0; i < r->nseg; i++) {
        free(r->seg[i]);
    }
    free(r->seg);
    memset(r, 0, sizeof(*r));
}

/* Read and parse the request head. Returns 0 or an HTTP status. */
static int ws_read_head(int fd, ws_req_t *r)
{
    char *buf = (char *)malloc(WS_MAX_HEAD + 1);
    size_t len = 0;
    char *end = NULL;
    char *line;
    char *save = NULL;
    char *target;
    char *q;

    if (!buf) {
        return 500;
    }
    while (!end) {
        ssize_t n;
        if (len >= WS_MAX_HEAD) {
            free(buf);
            return 431;
        }
        n = read(fd, buf + len, WS_MAX_HEAD - len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            free(buf);
            return -1;
        }
        len += (size_t)n;
        buf[len] = '\0';
        end = strstr(buf, "\r\n\r\n");
    }
    *end = '\0';
    r->body_have = len - (size_t)(end + 4 - buf);
    if (r->body_have) {
        r->body_start = (char *)malloc(r->body_have);
        if (r->body_start) {
            memcpy(r->body_start, end + 4, r->body_have);
        }
    }
    r->content_length = -1;
    line = strtok_r(buf, "\r\n", &save);
    if (!line) {
        free(buf);
        return 400;
    }
    {
        char *sp1 = strchr(line, ' ');
        char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        if (!sp1 || !sp2 || strncmp(sp2 + 1, "HTTP/1.", 7)) {
            free(buf);
            return 400;
        }
        r->method = strndup(line, (size_t)(sp1 - line));
        target = strndup(sp1 + 1, (size_t)(sp2 - sp1 - 1));
    }
    if (!target || target[0] != '/') {
        free(target);
        free(buf);
        return 400;
    }
    q = strchr(target, '?');
    if (q) {
        *q = '\0';
        r->query = strdup(q + 1);
    }
    r->path = ws_urldecode(target, strlen(target), 0);
    /* split raw path into decoded segments */
    {
        char *copy = strdup(target);
        char *s2 = NULL;
        char *tok;
        for (tok = copy ? strtok_r(copy, "/", &s2) : NULL; tok; tok = strtok_r(NULL, "/", &s2)) {
            char *seg = ws_urldecode(tok, strlen(tok), 0);
            char **g = seg ? (char **)realloc(r->seg, (r->nseg + 1) * sizeof(char *)) : NULL;
            if (!g) {
                free(seg);
                free(copy);
                free(target);
                free(buf);
                return 400;
            }
            r->seg = g;
            r->seg[r->nseg++] = seg;
        }
        free(copy);
    }
    free(target);
    if (!r->path) {
        free(buf);
        return 400;
    }
    while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
        char *colon = strchr(line, ':');
        char *v;
        if (!colon) {
            continue;
        }
        *colon = '\0';
        v = colon + 1;
        while (*v == ' ' || *v == '\t') {
            v++;
        }
        if (!strcasecmp(line, "Authorization")) {
            free(r->authorization);
            r->authorization = strdup(v);
        } else if (!strcasecmp(line, "Content-Length")) {
            char *e = NULL;
            long long cl = strtoll(v, &e, 10);
            if (!e || *e || cl < 0) {
                free(buf);
                return 400;
            }
            r->content_length = cl;
        } else if (!strcasecmp(line, "Transfer-Encoding")) {
            r->chunked = strcasestr(v, "chunked") != NULL;
        } else if (!strcasecmp(line, "X-Requested-With")) {
            r->xhr = 1;
        } else if (!strcasecmp(line, "Expect")) {
            free(r->expect);
            r->expect = strdup(v);
        }
    }
    free(buf);
    return 0;
}

/* ------------------------------------------------------------------ */
/* repoctld bridge                                                     */
/* ------------------------------------------------------------------ */

static int ws_err_status(const char *code)
{
    if (!strcmp(code, "EINVAL")) return 400;
    if (!strcmp(code, "ENOENT")) return 404;
    if (!strcmp(code, "EEXIST")) return 409;
    if (!strcmp(code, "EPARSE")) return 422;
    if (!strcmp(code, "EPERM")) return 403;
    if (!strcmp(code, "ETOOBIG")) return 413;
    if (!strcmp(code, "ENOTSUP")) return 501;
    if (!strcmp(code, "EBUSY")) return 503;
    return 500;
}

/* Convert a repoctld response into JSON and send it. */
static void ws_relay(int client, int daemon_fd, int raw_text)
{
    char *line = NULL;
    ws_buf_t body;
    ws_buf_t json;
    char *message = NULL;
    int queued = 0;
    int r;

    memset(&body, 0, sizeof(body));
    memset(&json, 0, sizeof(json));
    r = rc_read_line(daemon_fd, &line, RC_PROTO_MAX_LINE);
    if (r <= 0) {
        ws_send_json_error(client, 502, "EIO", "no response from repoctld", NULL);
        return;
    }
    if (!strncmp(line, "ERR ", 4)) {
        char *code = line + 4;
        char *msg = strchr(code, ' ');
        if (msg) {
            *msg++ = '\0';
        }
        ws_send_json_error(client, ws_err_status(code), code, msg ? msg : "", NULL);
        free(line);
        return;
    }
    if (strncmp(line, "OK", 2)) {
        ws_send_json_error(client, 502, "EIO", "unexpected response from repoctld", NULL);
        free(line);
        return;
    }
    if (line[2] == ' ') {
        message = strdup(line + 3);
    }
    queued = message && !strncmp(message, "queued", 6);
    free(line);
    for (;;) {
        char *chunk = (char *)malloc(65536);
        ssize_t n;
        if (!chunk) {
            break;
        }
        n = read(daemon_fd, chunk, 65536);
        if (n > 0) {
            ws_put(&body, chunk, (size_t)n);
        }
        free(chunk);
        if (n <= 0) {
            break;
        }
    }
    if (raw_text) {
        ws_send(client, 200, "text/plain; charset=utf-8", NULL, body.d ? body.d : "", body.len);
        free(body.d);
        free(message);
        return;
    }
    ws_puts(&json, "{\"ok\":true");
    if (message) {
        ws_puts(&json, ",\"message\":");
        ws_json_str(&json, message, strlen(message));
    }
    if (body.len && body.d[0] == '#') {
        /* tabular: "#col1\tcol2" header + rows */
        char *save = NULL;
        char *hdr = strtok_r(body.d, "\n", &save);
        char *cols[32];
        size_t ncols = 0;
        int keyvalue;
        char *row;
        int first = 1;
        char *s3 = NULL;
        char *c;

        for (c = strtok_r(hdr + 1, "\t", &s3); c && ncols < 32; c = strtok_r(NULL, "\t", &s3)) {
            cols[ncols++] = c;
        }
        keyvalue = ncols == 2 && !strcmp(cols[0], "key") && !strcmp(cols[1], "value");
        ws_puts(&json, keyvalue ? ",\"data\":{" : ",\"data\":[");
        if (keyvalue) {
            /* repeated keys (relations, attributes) become JSON arrays */
            char **keys = NULL;
            char **vals = NULL;
            size_t nkv = 0;
            size_t i;
            size_t k;

            while ((row = strtok_r(NULL, "\n", &save)) != NULL) {
                char *tab = strchr(row, '\t');
                char **gk;
                char **gv;
                if (!tab) {
                    continue;
                }
                *tab = '\0';
                gk = (char **)realloc(keys, (nkv + 1) * sizeof(char *));
                if (!gk) {
                    break;
                }
                keys = gk;
                gv = (char **)realloc(vals, (nkv + 1) * sizeof(char *));
                if (!gv) {
                    break;
                }
                vals = gv;
                keys[nkv] = row;
                vals[nkv] = tab + 1;
                nkv++;
            }
            for (i = 0; i < nkv; i++) {
                size_t count = 0;
                int seen = 0;
                for (k = 0; k < i && !seen; k++) {
                    seen = !strcmp(keys[k], keys[i]);
                }
                if (seen) {
                    continue;
                }
                for (k = i; k < nkv; k++) {
                    count += !strcmp(keys[k], keys[i]);
                }
                ws_puts(&json, first ? "" : ",");
                first = 0;
                ws_json_str(&json, keys[i], strlen(keys[i]));
                ws_puts(&json, ":");
                if (count == 1) {
                    ws_json_str(&json, vals[i], strlen(vals[i]));
                    continue;
                }
                ws_puts(&json, "[");
                count = 0;
                for (k = i; k < nkv; k++) {
                    if (!strcmp(keys[k], keys[i])) {
                        ws_puts(&json, count++ ? "," : "");
                        ws_json_str(&json, vals[k], strlen(vals[k]));
                    }
                }
                ws_puts(&json, "]");
            }
            free(keys);
            free(vals);
        }
        while (!keyvalue && (row = strtok_r(NULL, "\n", &save)) != NULL) {
            char *tab;
            {
                size_t k = 0;
                char *cell = row;
                ws_puts(&json, first ? "{" : ",{");
                while (k < ncols) {
                    tab = strchr(cell, '\t');
                    if (tab) {
                        *tab = '\0';
                    }
                    ws_puts(&json, k ? "," : "");
                    ws_json_str(&json, cols[k], strlen(cols[k]));
                    ws_puts(&json, ":");
                    ws_json_str(&json, cell, strlen(cell));
                    k++;
                    if (!tab) {
                        break;
                    }
                    cell = tab + 1;
                }
                ws_puts(&json, "}");
            }
            first = 0;
        }
        ws_puts(&json, keyvalue ? "}" : "]");
    } else if (body.len) {
        ws_puts(&json, ",\"text\":");
        ws_json_str(&json, body.d, body.len);
    }
    ws_puts(&json, "}\n");
    /* "OK queued <id>": the job runs in repoctld -> 202 Accepted */
    ws_send(client, queued ? 202 : 200, "application/json", NULL, json.d ? json.d : "",
            json.len);
    free(json.d);
    free(body.d);
    free(message);
}

static int ws_daemon_request(ws_server_t *s, size_t argc, const char *const *argv)
{
    char *req = rc_request_build(argc, argv);
    int fd;

    if (!req) {
        return -1;
    }
    fd = rc_unix_connect(s->cfg.repoctld);
    if (fd < 0) {
        free(req);
        return -1;
    }
    rc_socket_timeouts(fd, s->cfg.timeout);
    if (rc_write_all(fd, req, strlen(req)) != 0) {
        close(fd);
        fd = -1;
    }
    free(req);
    return fd;
}

/* ------------------------------------------------------------------ */
/* routing                                                             */
/* ------------------------------------------------------------------ */

typedef struct ws_route {
    const char *op;          /* authorization operation */
    const char *verb;        /* repoctld verb */
    const char *repo;        /* repository the request targets (borrowed) */
    const char *args[8];     /* verb arguments (borrowed) */
    size_t nargs;
    int raw_text;
    int upload;
    int json_create;     /* POST /repos with a JSON body */
    char **create;       /* REPO-CREATE argv built from the body */
    size_t ncreate;
    char *owned[8];          /* query values to free */
    size_t nowned;
    const char *also_op[2];  /* further checks a request needs (migrate) */
    const char *also_repo[2];
    size_t nalso;
} ws_route_t;

static int ws_seg_is(const ws_req_t *r, size_t i, const char *s)
{
    return i < r->nseg && !strcmp(r->seg[i], s);
}

static const char *ws_route_q(ws_route_t *rt, const ws_req_t *r, const char *key)
{
    char *v = ws_query(r, key);
    if (v && rt->nowned < 8) {
        rt->owned[rt->nowned++] = v;
        return v;
    }
    free(v);
    return NULL;
}

static int ws_flag(ws_route_t *rt, const ws_req_t *r, const char *key)
{
    const char *v = ws_route_q(rt, r, key);
    return v && (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes"));
}

/* Map method + path to a repoctld command. Returns 0, 404 or 405. */
static int ws_route(const ws_req_t *r, ws_route_t *rt)
{
    const char *m = r->method;
    size_t n;

    memset(rt, 0, sizeof(*rt));
    if (r->nseg < 2 || strcmp(r->seg[0], "api") || strcmp(r->seg[1], "v1")) {
        return 404;
    }
    n = r->nseg - 2;
#define SEG(i) (r->seg[(i) + 2])
#define IS(i, s) ws_seg_is(r, (i) + 2, s)
#define ARG(x) (rt->args[rt->nargs++] = (x))
    if (n == 1 && !strcmp(m, "GET") && (IS(0, "ping") || IS(0, "info") || IS(0, "status"))) {
        rt->op = SEG(0);
        rt->verb = IS(0, "ping") ? "PING" : IS(0, "info") ? "INFO" : "STATUS";
        return 0;
    }
    /* GET /usage: space per repository + free space of daemon.root */
    if (n == 1 && !strcmp(m, "GET") && IS(0, "usage")) {
        rt->op = "usage";
        rt->verb = "USAGE";
        ARG("*");
        return 0;
    }
    /* jobs of repoctld: GET /jobs[?repo=], GET /jobs/{id}[?wait=1] */
    if (n >= 1 && n <= 2 && !strcmp(m, "GET") && IS(0, "jobs")) {
        rt->op = "jobs";
        if (n == 1) {
            const char *repo = ws_route_q(rt, r, "repo");
            rt->verb = "JOBS";
            rt->repo = repo;
            ARG(repo ? repo : "*");
        } else {
            rt->verb = "JOB";
            ARG(SEG(1));
            if (ws_flag(rt, r, "wait")) {
                ARG("wait");
            }
        }
        return 0;
    }
    if (n == 1 && !strcmp(m, "GET") && IS(0, "config")) {
        rt->op = "config";
        return 0;
    }
    if (n == 1 && !strcmp(m, "GET") && IS(0, "whoami")) {
        rt->op = "whoami";
        return 0;
    }
    if (n == 1 && !strcmp(m, "POST") && IS(0, "reload")) {
        rt->op = "reload";
        rt->verb = "RELOAD";
        return 0;
    }
    if (n == 1 && !strcmp(m, "POST") && IS(0, "load")) {
        const char *mode = ws_route_q(rt, r, "mode");
        rt->op = "load";
        rt->verb = "LOAD";
        ARG("*");
        ARG(mode ? mode : "auto");
        if (ws_flag(rt, r, "async")) {
            ARG("async");
        }
        return 0;
    }
    if (n == 1 && !strcmp(m, "POST") && IS(0, "render")) {
        rt->op = "render";
        rt->verb = "RENDER";
        ARG("*");
        if (ws_flag(rt, r, "full")) {
            ARG("full");
        }
        if (ws_flag(rt, r, "async")) {
            ARG("async");
        }
        return 0;
    }
    if (n == 1 && !strcmp(m, "GET") && IS(0, "search")) {
        const char *q = ws_route_q(rt, r, "q");
        const char *repo = ws_route_q(rt, r, "repo");
        rt->op = "search";
        rt->verb = "SEARCH";
        rt->repo = repo;
        ARG(repo ? repo : "*");
        ARG(q ? q : "*");
        return 0;
    }
    if (!IS(0, "repos")) {
        return 404;
    }
    if (n == 1) {
        if (!strcmp(m, "GET")) {
            rt->op = "repos";
            rt->verb = "REPOS";
            return 0;
        }
        if (!strcmp(m, "POST")) {
            const char *name = ws_route_q(rt, r, "name");
            const char *format = ws_route_q(rt, r, "format");
            if (!name || !format) {
                /* body: {"name":..,"format":..,"attrs":{"key":"value"|[..]}} */
                rt->op = "repo-create";
                rt->verb = "REPO-CREATE";
                rt->json_create = 1;
                return 0;
            }
            rt->op = "repo-create";
            rt->verb = "REPO-CREATE";
            rt->repo = name;
            ARG(name);
            ARG(format);
            /* remaining attributes: attr=key=value (up to 2 via query) */
            {
                const char *a1 = ws_route_q(rt, r, "attr");
                if (a1) {
                    ARG(a1);
                }
            }
            return 0;
        }
        return 405;
    }
    rt->repo = SEG(1);
    if (n == 2) {
        if (!strcmp(m, "GET")) {
            rt->op = "repo";
            rt->verb = "REPO";
            ARG(SEG(1));
            return 0;
        }
        if (!strcmp(m, "DELETE")) {
            const char *purge = ws_route_q(rt, r, "purge");
            rt->op = "repo-delete";
            rt->verb = "REPO-DELETE";
            ARG(SEG(1));
            if (purge && (!strcmp(purge, "1") || !strcmp(purge, "true"))) {
                ARG("purge");
            }
            return 0;
        }
        return 405;
    }
    if (n == 3 && IS(2, "render") && !strcmp(m, "POST")) {
        rt->op = "render";
        rt->verb = "RENDER";
        ARG(SEG(1));
        if (ws_flag(rt, r, "full")) {
            ARG("full");
        }
        if (ws_flag(rt, r, "async")) {
            ARG("async");
        }
        return 0;
    }
    /* POST /repos/{r}/load?mode=auto|metadata|pool[&async=1] */
    if (n == 3 && IS(2, "load") && !strcmp(m, "POST")) {
        const char *mode = ws_route_q(rt, r, "mode");
        rt->op = "load";
        rt->verb = "LOAD";
        ARG(SEG(1));
        ARG(mode ? mode : "auto");
        if (ws_flag(rt, r, "async")) {
            ARG("async");
        }
        return 0;
    }
    if (n == 3 && IS(2, "jobs") && !strcmp(m, "GET")) {
        rt->op = "jobs";
        rt->verb = "JOBS";
        ARG(SEG(1));
        return 0;
    }
    /* GET /repos/{r}/usage */
    if (n == 3 && IS(2, "usage") && !strcmp(m, "GET")) {
        rt->op = "usage";
        rt->verb = "USAGE";
        ARG(SEG(1));
        return 0;
    }
    /* package groups: GET /repos/{r}/groups, PUT|DELETE /repos/{r}/groups/{id} */
    if (n == 3 && IS(2, "groups") && !strcmp(m, "GET")) {
        rt->op = "groups";
        rt->verb = "GROUPS";
        ARG(SEG(1));
        return 0;
    }
    if (n == 4 && IS(2, "groups")) {
        if (!strcmp(m, "PUT") || !strcmp(m, "POST")) {
            rt->op = "group";
            rt->verb = "GROUP-SET";
            rt->json_create = 3;
            ARG(SEG(1));
            ARG(SEG(3));
            return 0;
        }
        if (!strcmp(m, "DELETE")) {
            rt->op = "group";
            rt->verb = "GROUP-DELETE";
            ARG(SEG(1));
            ARG(SEG(3));
            return 0;
        }
        return 405;
    }
    /* stored files (one row per file) -- the old flat listing */
    if (n == 3 && IS(2, "files") && !strcmp(m, "GET")) {
        rt->op = "list";
        rt->verb = "LIST";
        ARG(SEG(1));
        return 0;
    }
    if (n == 3 && (IS(2, "graph") || IS(2, "summary")) && !strcmp(m, "GET")) {
        rt->op = SEG(2);
        rt->verb = IS(2, "graph") ? "GRAPH" : "SUMMARY";
        ARG(SEG(1));
        if (IS(2, "graph")) {
            const char *fmt = ws_route_q(rt, r, "format");
            ARG(fmt ? fmt : "dot");
        }
        rt->raw_text = 1;
        return 0;
    }
    if (!IS(2, "packages")) {
        return 404;
    }
    /* /repos/{r}/packages[/...] */
    if ((!strcmp(m, "PUT") || !strcmp(m, "POST")) && n <= 4) {
        const char *filename = n == 4 ? SEG(3) : ws_route_q(rt, r, "filename");
        if (!filename) {
            return 400;
        }
        rt->op = "upload";
        rt->verb = "UPLOAD";
        rt->upload = 1;
        ARG(SEG(1));
        ARG(filename);
        ARG(NULL); /* size, filled in later */
        if (ws_flag(rt, r, "force")) {
            ARG("force");
        }
        if (ws_flag(rt, r, "async")) {
            /* 202 + job id: registration continues in repoctld */
            ARG("async");
        }
        return 0;
    }
    if (n == 3 && !strcmp(m, "GET")) {
        /* a package is a NAME: one row per name with its version count */
        const char *name = ws_route_q(rt, r, "name");
        rt->op = "list";
        if (name) {
            rt->verb = "LIST";
            ARG(SEG(1));
            ARG(name);
        } else {
            const char *q = ws_route_q(rt, r, "q");
            const char *offset = ws_route_q(rt, r, "offset");
            const char *limit = ws_route_q(rt, r, "limit");
            const char *group = ws_route_q(rt, r, "group");
            rt->verb = "NAMES";
            ARG(SEG(1));
            ARG(q && *q ? q : "*");
            ARG(offset ? offset : "0");
            ARG(limit ? limit : "0");
            if (group && *group) {
                ARG(group);
            }
        }
        return 0;
    }
    if (n == 4) {
        if (!strcmp(m, "GET")) {
            rt->op = "list";
            rt->verb = "LIST";
            ARG(SEG(1));
            ARG(SEG(3));
            return 0;
        }
        if (!strcmp(m, "DELETE")) {
            rt->op = "delete";
            rt->verb = "DELETE";
            ARG(SEG(1));
            ARG(SEG(3));
            return 0;
        }
        return 405;
    }
    if (n == 5 && IS(4, "next-version") && !strcmp(m, "GET")) {
        const char *part = ws_route_q(rt, r, "part");
        rt->op = "increment";
        rt->verb = "INCREMENT";
        ARG(SEG(1));
        ARG(SEG(3));
        ARG(part ? part : "auto");
        return 0;
    }
    if (n == 5 && IS(4, "rdeps") && !strcmp(m, "GET")) {
        rt->op = "rdeps";
        rt->verb = "RDEPS";
        ARG(SEG(1));
        ARG(SEG(3));
        return 0;
    }
    if (n == 6 && IS(4, "aliases")) {
        if (!strcmp(m, "PUT") || !strcmp(m, "POST")) {
            const char *version = ws_route_q(rt, r, "version");
            if (!version) {
                return 400;
            }
            rt->op = "alias";
            rt->verb = "ALIAS";
            ARG(SEG(1));
            ARG(SEG(3));
            ARG(SEG(5));
            ARG(version);
            return 0;
        }
        if (!strcmp(m, "DELETE")) {
            rt->op = "unalias";
            rt->verb = "UNALIAS";
            ARG(SEG(1));
            ARG(SEG(3));
            ARG(SEG(5));
            return 0;
        }
        return 405;
    }
    /* POST /repos/{src}/packages/{name}/migrate?to=dst[&version=][&move=1][&force=1]
     * needs migrate on src, upload on dst and, for move, delete on src */
    if (n == 5 && IS(4, "migrate") && !strcmp(m, "POST")) {
        const char *to = ws_route_q(rt, r, "to");
        const char *version = ws_route_q(rt, r, "version");
        int move = ws_flag(rt, r, "move");

        if (!to || !*to) {
            return 400;
        }
        rt->op = "migrate";
        rt->verb = "MIGRATE";
        ARG(SEG(1));
        ARG(to);
        ARG(SEG(3));
        ARG(version && *version ? version : "*");
        if (move) {
            ARG("move");
        }
        if (ws_flag(rt, r, "force")) {
            ARG("force");
        }
        rt->also_op[0] = "upload";
        rt->also_repo[0] = to;
        rt->nalso = 1;
        if (move) {
            rt->also_op[1] = "delete";
            rt->also_repo[1] = SEG(1);
            rt->nalso = 2;
        }
        return 0;
    }
    /* PATCH /repos/{r}/packages/{name}/{ver} + JSON {field: value|[values]} */
    if (n == 5 && !strcmp(m, "PATCH")) {
        rt->op = "edit";
        rt->verb = "EDIT";
        rt->json_create = 2;
        ARG(SEG(1));
        ARG(SEG(3));
        ARG(SEG(4));
        return 0;
    }
    if (n == 5) {
        if (!strcmp(m, "GET")) {
            rt->op = "show";
            rt->verb = "SHOW";
            ARG(SEG(1));
            ARG(SEG(3));
            ARG(SEG(4));
            return 0;
        }
        if (!strcmp(m, "DELETE")) {
            rt->op = "delete";
            rt->verb = "DELETE";
            ARG(SEG(1));
            ARG(SEG(3));
            ARG(SEG(4));
            return 0;
        }
        return 405;
    }
    if (n == 6 && (IS(5, "files") || IS(5, "deps")) && !strcmp(m, "GET")) {
        rt->op = SEG(5);
        rt->verb = IS(5, "files") ? "FILES" : "DEPS";
        ARG(SEG(1));
        ARG(SEG(3));
        ARG(SEG(4));
        return 0;
    }
    if (n == 6 && (IS(5, "disable") || IS(5, "enable")) && !strcmp(m, "POST")) {
        rt->op = SEG(5);
        rt->verb = IS(5, "disable") ? "DISABLE" : "ENABLE";
        ARG(SEG(1));
        ARG(SEG(3));
        ARG(SEG(4));
        return 0;
    }
#undef SEG
#undef IS
#undef ARG
    return 404;
}

static void ws_route_free(ws_route_t *rt)
{
    size_t i;

    for (i = 0; i < rt->nowned; i++) {
        free(rt->owned[i]);
    }
    for (i = 0; i < rt->ncreate; i++) {
        free(rt->create[i]);
    }
    free(rt->create);
}

static int ws_create_push(ws_route_t *rt, char *arg)
{
    char **g;

    if (!arg) {
        return -1;
    }
    g = (char **)realloc(rt->create, (rt->ncreate + 1) * sizeof(char *));
    if (!g) {
        free(arg);
        return -1;
    }
    rt->create = g;
    rt->create[rt->ncreate++] = arg;
    return 0;
}

/* Read a small JSON body and turn it into REPO-CREATE arguments. */
static int ws_read_create(int fd, ws_req_t *r, ws_route_t *rt)
{
    char *body;
    size_t have;
    rc_json_t *j;
    const char *name;
    const char *format;
    const rc_json_t *attrs;
    size_t i;
    int rc = -1;

    if (r->content_length <= 0 || r->content_length > 65536) {
        return -1;
    }
    body = (char *)malloc((size_t)r->content_length + 1);
    if (!body) {
        return -1;
    }
    have = r->body_have < (size_t)r->content_length ? r->body_have : (size_t)r->content_length;
    if (have) {
        memcpy(body, r->body_start, have);
    }
    if (have < (size_t)r->content_length &&
        rc_read_exact(fd, body + have, (size_t)r->content_length - have) != 0) {
        free(body);
        return -1;
    }
    j = rc_json_parse(body, (size_t)r->content_length);
    free(body);
    name = rc_json_string(j, "name");
    format = rc_json_string(j, "format");
    attrs = rc_json_get(j, "attrs");
    if (!name || !format || (attrs && attrs->type != RC_JSON_OBJECT)) {
        rc_json_free(j);
        return -1;
    }
    if (ws_create_push(rt, strdup("REPO-CREATE")) || ws_create_push(rt, strdup(name)) ||
        ws_create_push(rt, strdup(format))) {
        goto out;
    }
    for (i = 0; attrs && i < attrs->count; i++) {
        const rc_json_t *v = attrs->items[i];
        char *kv = NULL;

        if (v->type == RC_JSON_STRING) {
            if (!*v->string) {
                continue;
            }
            if (asprintf(&kv, "%s=%s", attrs->keys[i], v->string) < 0) {
                goto out;
            }
        } else if (v->type == RC_JSON_ARRAY) {
            ws_buf_t b;
            size_t k;
            memset(&b, 0, sizeof(b));
            ws_puts(&b, attrs->keys[i]);
            ws_puts(&b, "=");
            for (k = 0; k < v->count; k++) {
                if (v->items[k]->type != RC_JSON_STRING) {
                    free(b.d);
                    goto out;
                }
                ws_puts(&b, k ? " " : "");
                ws_puts(&b, v->items[k]->string);
            }
            kv = b.d;
        } else {
            goto out;
        }
        if (ws_create_push(rt, kv)) {
            goto out;
        }
    }
    rt->repo = rt->create[1];
    rc = 0;
out:
    rc_json_free(j);
    return rc;
}

/* JSON object body -> <verb> <prefix args...> key=value...; arrays are joined
 * with `sep` (EDIT relation lists: newline, GROUP-SET members: space), ""
 * clears a field; ?async=1 is honoured. */
static int ws_read_kv(int fd, ws_req_t *r, ws_route_t *rt, const char *verb, size_t nprefix,
                      const char *sep)
{
    char *body;
    size_t have;
    rc_json_t *j;
    size_t i;
    int rc = -1;

    if (r->content_length <= 0 || r->content_length > 262144) {
        return -1;
    }
    body = (char *)malloc((size_t)r->content_length + 1);
    if (!body) {
        return -1;
    }
    have = r->body_have < (size_t)r->content_length ? r->body_have : (size_t)r->content_length;
    if (have) {
        memcpy(body, r->body_start, have);
    }
    if (have < (size_t)r->content_length &&
        rc_read_exact(fd, body + have, (size_t)r->content_length - have) != 0) {
        free(body);
        return -1;
    }
    j = rc_json_parse(body, (size_t)r->content_length);
    free(body);
    if (!j || j->type != RC_JSON_OBJECT || j->count == 0) {
        rc_json_free(j);
        return -1;
    }
    if (ws_create_push(rt, strdup(verb))) {
        goto out;
    }
    for (i = 0; i < nprefix; i++) {
        if (ws_create_push(rt, strdup(rt->args[i]))) {
            goto out;
        }
    }
    for (i = 0; i < j->count; i++) {
        const rc_json_t *v = j->items[i];
        ws_buf_t b;
        size_t k;

        memset(&b, 0, sizeof(b));
        ws_puts(&b, j->keys[i]);
        ws_puts(&b, "=");
        if (v->type == RC_JSON_STRING) {
            ws_puts(&b, v->string);
        } else if (v->type == RC_JSON_ARRAY) {
            for (k = 0; k < v->count; k++) {
                if (v->items[k]->type != RC_JSON_STRING) {
                    free(b.d);
                    goto out;
                }
                ws_puts(&b, k ? sep : "");
                ws_puts(&b, v->items[k]->string);
            }
        } else {
            free(b.d);
            goto out;
        }
        if (!b.d || ws_create_push(rt, b.d)) {
            goto out;
        }
    }
    {
        char *async = ws_query(r, "async");
        if (async && (!strcmp(async, "1") || !strcmp(async, "true"))) {
            if (ws_create_push(rt, strdup("async"))) {
                free(async);
                goto out;
            }
        }
        free(async);
    }
    rc = 0;
out:
    rc_json_free(j);
    return rc;
}

/* ------------------------------------------------------------------ */
/* connection handling                                                 */
/* ------------------------------------------------------------------ */

static char *ws_challenges(const ws_config_t *cfg, int xhr)
{
    char *out = NULL;
    int basic = cfg->basic && !xhr;

    if (asprintf(&out, "%s%s%s%s%s",
                 basic ? "WWW-Authenticate: Basic realm=\"" : "",
                 basic ? cfg->realm : "", basic ? "\", charset=\"UTF-8\"\r\n" : "",
                 cfg->oauth ? "WWW-Authenticate: Bearer\r\n" : "",
                 cfg->kerberos ? "WWW-Authenticate: Negotiate\r\n" : "") < 0) {
        return NULL;
    }
    return out;
}

static void ws_whoami(int fd, const ws_identity_t *id)
{
    ws_buf_t b;
    size_t i;

    memset(&b, 0, sizeof(b));
    ws_puts(&b, "{\"ok\":true,\"data\":{\"user\":");
    ws_json_str(&b, id->user, strlen(id->user));
    ws_puts(&b, ",\"method\":");
    ws_json_str(&b, id->method ? id->method : "", id->method ? strlen(id->method) : 0);
    ws_puts(&b, ",\"roles\":[");
    for (i = 0; i < id->nroles; i++) {
        ws_puts(&b, i ? "," : "");
        ws_json_str(&b, id->roles[i], strlen(id->roles[i]));
    }
    ws_puts(&b, "],\"groups\":[");
    for (i = 0; i < id->ngroups; i++) {
        ws_puts(&b, i ? "," : "");
        ws_json_str(&b, id->groups[i], strlen(id->groups[i]));
    }
    ws_puts(&b, "]}}\n");
    ws_send(fd, 200, "application/json", NULL, b.d ? b.d : "", b.len);
    free(b.d);
}

static void ws_handle(ws_conn_t *c)
{
    ws_server_t *s = c->srv;
    ws_req_t r;
    ws_route_t rt;
    ws_identity_t id;
    char *challenge = NULL;
    int status;
    int dfd = -1;

    memset(&r, 0, sizeof(r));
    memset(&id, 0, sizeof(id));
    memset(&rt, 0, sizeof(rt));
    status = ws_read_head(c->fd, &r);
    if (status < 0) {
        goto out;
    }
    if (status) {
        ws_send_json_error(c->fd, status, "EINVAL", ws_reason(status), NULL);
        goto out;
    }
    status = ws_route(&r, &rt);
    if (status) {
        ws_send_json_error(c->fd, status, status == 405 ? "EMETHOD" : "ENOENT",
                           status == 400 ? "missing or invalid parameters" : ws_reason(status),
                           NULL);
        goto out;
    }
    if (ws_auth_cache_get(&s->cfg, s->auth, r.authorization, &id)) {
        /* reused login: groups and roles are already resolved */
    } else if (!ws_authenticate(&s->cfg, s->auth, r.authorization, &id, &challenge)) {
        char *hdr = ws_challenges(&s->cfg, r.xhr);
        char *extra = NULL;
        if (challenge && asprintf(&extra, "WWW-Authenticate: %s\r\n%s", challenge,
                                  hdr ? hdr : "") < 0) {
            extra = NULL;
        }
        if (r.authorization) {
            ws_log("%s: authentication failed for %s %s", c->peer, r.method, r.path);
            sleep(1); /* slow down password guessing */
        }
        ws_send_json_error(c->fd, 401, "EAUTH", "authentication required", extra ? extra : hdr);
        free(hdr);
        free(extra);
        goto out;
    } else {
        ws_resolve_roles(&s->cfg, &id);
        ws_auth_cache_put(&s->cfg, s->auth, r.authorization, &id);
    }
    if ((rt.json_create == 2 && ws_read_kv(c->fd, &r, &rt, "EDIT", 3, "\n") != 0) ||
        (rt.json_create == 3 && ws_read_kv(c->fd, &r, &rt, "GROUP-SET", 2, " ") != 0)) {
        ws_send_json_error(c->fd, 400, "EINVAL",
                           "expected a JSON object {\"field\": \"value\" | [\"values\"]}", NULL);
        goto out;
    }
    if (rt.json_create == 1 && ws_read_create(c->fd, &r, &rt) != 0) {
        ws_send_json_error(c->fd, 400, "EINVAL",
                           "expected JSON {\"name\",\"format\",\"attrs\"}", NULL);
        goto out;
    }
    if (!ws_authorize(&s->cfg, &id, !strcmp(rt.op, "config") ? "info" : rt.op, rt.repo)) {
        ws_log("%s: %s (%s) denied %s on %s", c->peer, id.user, id.method, rt.op,
               rt.repo ? rt.repo : "-");
        ws_send_json_error(c->fd, 403, "EPERM", "operation not permitted", NULL);
        goto out;
    }
    for (size_t k = 0; k < rt.nalso; k++) {
        if (!ws_authorize(&s->cfg, &id, rt.also_op[k], rt.also_repo[k])) {
            ws_log("%s: %s (%s) denied %s on %s (%s)", c->peer, id.user, id.method,
                   rt.also_op[k], rt.also_repo[k], rt.op);
            ws_send_json_error(c->fd, 403, "EPERM", "operation not permitted", NULL);
            goto out;
        }
    }
    if (!strcmp(rt.op, "whoami")) {
        ws_whoami(c->fd, &id);
        goto out;
    }
    if (!strcmp(rt.op, "config")) {
        ws_buf_t b;
        memset(&b, 0, sizeof(b));
        ws_puts(&b, "{\"ok\":true,\"data\":{\"version\":\"" REPOCTLWS_VERSION "\",\"repo_url\":");
        if (s->cfg.repo_url) {
            ws_json_str(&b, s->cfg.repo_url, strlen(s->cfg.repo_url));
        } else {
            ws_puts(&b, "null");
        }
        ws_puts(&b, "}}\n");
        ws_send(c->fd, 200, "application/json", NULL, b.d ? b.d : "", b.len);
        free(b.d);
        goto out;
    }
    if (rt.json_create) {
        dfd = ws_daemon_request(s, rt.ncreate, (const char *const *)rt.create);
        if (dfd < 0) {
            ws_send_json_error(c->fd, 503, "EBUSY", "repoctld is not reachable", NULL);
            goto out;
        }
        shutdown(dfd, SHUT_WR);
        ws_relay(c->fd, dfd, 0);
        goto out;
    }
    ws_log("%s: %s (%s) %s %s", c->peer, id.user, id.method, r.method, r.path);
    if (rt.upload) {
        char *size = NULL;
        unsigned long long left;
        size_t i;

        if (r.chunked || r.content_length < 0) {
            ws_send_json_error(c->fd, 411, "EINVAL", "Content-Length is required", NULL);
            goto out;
        }
        if ((unsigned long long)r.content_length > s->cfg.max_body) {
            ws_send_json_error(c->fd, 413, "ETOOBIG", "request body too large", NULL);
            goto out;
        }
        if (asprintf(&size, "%lld", r.content_length) < 0) {
            goto out;
        }
        for (i = 0; i < rt.nargs; i++) {
            if (!rt.args[i]) {
                rt.args[i] = size;
            }
        }
        {
            const char *argv[9];
            argv[0] = rt.verb;
            for (i = 0; i < rt.nargs; i++) {
                argv[i + 1] = rt.args[i];
            }
            dfd = ws_daemon_request(s, rt.nargs + 1, argv);
        }
        free(size);
        if (dfd < 0) {
            ws_send_json_error(c->fd, 503, "EBUSY", "repoctld is not reachable", NULL);
            goto out;
        }
        if (r.expect && !strcasecmp(r.expect, "100-continue")) {
            rc_write_all(c->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
        }
        /* stream the body: already-buffered bytes first, then the socket */
        left = (unsigned long long)r.content_length;
        if (r.body_have) {
            size_t take = r.body_have < left ? r.body_have : (size_t)left;
            rc_write_all(dfd, r.body_start, take);
            left -= take;
        }
        if (left && rc_copy_fd(c->fd, dfd, left) != 0) {
            ws_send_json_error(c->fd, 400, "EIO", "upload interrupted", NULL);
            goto out;
        }
        shutdown(dfd, SHUT_WR);
        ws_relay(c->fd, dfd, 0);
        goto out;
    }
    {
        const char *argv[9];
        size_t i;
        argv[0] = rt.verb;
        for (i = 0; i < rt.nargs; i++) {
            argv[i + 1] = rt.args[i];
        }
        dfd = ws_daemon_request(s, rt.nargs + 1, argv);
    }
    if (dfd < 0) {
        ws_send_json_error(c->fd, 503, "EBUSY", "repoctld is not reachable", NULL);
        goto out;
    }
    shutdown(dfd, SHUT_WR);
    ws_relay(c->fd, dfd, rt.raw_text);
out:
    if (dfd >= 0) {
        close(dfd);
    }
    free(challenge);
    ws_identity_free(&id);
    ws_route_free(&rt);
    ws_req_free(&r);
}

static void *ws_thread(void *arg)
{
    ws_conn_t *c = (ws_conn_t *)arg;
    ws_server_t *s = c->srv;

    ws_handle(c);
    close(c->fd);
    free(c);
    pthread_mutex_lock(&s->lock);
    s->active--;
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* listeners                                                           */
/* ------------------------------------------------------------------ */

static int ws_listen_one(const ws_config_t *cfg, const char *spec)
{
    int fd;

    if (!strncmp(spec, "unix:", 5)) {
        struct sockaddr_un addr;
        const char *path = spec + 5;
        int probe;

        if (strlen(path) >= sizeof(addr.sun_path)) {
            return -1;
        }
        probe = rc_unix_connect(path);
        if (probe >= 0) {
            close(probe);
            ws_log("%s is in use", path);
            return -1;
        }
        unlink(path);
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, path, strlen(path) + 1);
        if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
            chmod(path, (mode_t)cfg->unix_mode) != 0 || listen(fd, 128) != 0) {
            if (fd >= 0) {
                close(fd);
            }
            return -1;
        }
        return fd;
    }
    {
        char *host = strdup(spec);
        char *port;
        struct addrinfo hints;
        struct addrinfo *res = NULL;
        int one = 1;

        if (!host) {
            return -1;
        }
        port = strrchr(host, ':');
        if (!port) {
            free(host);
            return -1;
        }
        *port++ = '\0';
        if (host[0] == '[') {
            memmove(host, host + 1, strlen(host));
            host[strlen(host) - 1] = '\0';
        }
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
        if (getaddrinfo(*host ? host : NULL, port, &hints, &res) != 0 || !res) {
            free(host);
            return -1;
        }
        fd = socket(res->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        }
        if (fd < 0 || bind(fd, res->ai_addr, res->ai_addrlen) != 0 || listen(fd, 128) != 0) {
            if (fd >= 0) {
                close(fd);
            }
            fd = -1;
        }
        freeaddrinfo(res);
        free(host);
        return fd;
    }
}

int main(int argc, char **argv)
{
    const char *config = getenv("REPOCTLWS_CONFIG");
    ws_server_t s;
    char *error = NULL;
    struct pollfd *pfds;
    struct sigaction sa;
    size_t i;
    int opt;
    int test_only = 0;

    if (!config) {
        config = "/etc/repoctl/repoctlws.conf";
    }
    while ((opt = getopt(argc, argv, "c:tVh")) != -1) {
        switch (opt) {
        case 'c': config = optarg; break;
        case 't': test_only = 1; break;
        case 'V': printf("repoctlws %s\n", REPOCTLWS_VERSION); return 0;
        default:
            fprintf(opt == 'h' ? stdout : stderr,
                    "usage: repoctlws [-c config] [-t] [-V]\n");
            return opt == 'h' ? 0 : 2;
        }
    }
    memset(&s, 0, sizeof(s));
    if (ws_config_load(config, &s.cfg, &error) != 0) {
        fprintf(stderr, "repoctlws: %s\n", error ? error : "invalid configuration");
        free(error);
        return 1;
    }
    if (ws_auth_create(&s.cfg, &s.auth, &error) != 0) {
        fprintf(stderr, "repoctlws: %s\n", error ? error : "auth setup failed");
        free(error);
        ws_config_free(&s.cfg);
        return 1;
    }
    if (test_only) {
        printf("repoctlws: configuration %s is valid\n", config);
        ws_auth_destroy(s.auth);
        ws_config_free(&s.cfg);
        return 0;
    }
    pthread_mutex_init(&s.lock, NULL);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = ws_on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    pfds = (struct pollfd *)calloc(s.cfg.nlisten, sizeof(*pfds));
    if (!pfds) {
        return 1;
    }
    for (i = 0; i < s.cfg.nlisten; i++) {
        pfds[i].fd = ws_listen_one(&s.cfg, s.cfg.listen[i]);
        pfds[i].events = POLLIN;
        if (pfds[i].fd < 0) {
            fprintf(stderr, "repoctlws: cannot listen on %s: %s\n", s.cfg.listen[i],
                    strerror(errno));
            return 1;
        }
        ws_log("listening on %s -> %s", s.cfg.listen[i], s.cfg.repoctld);
    }
    while (!ws_stop) {
        if (poll(pfds, s.cfg.nlisten, 1000) <= 0) {
            continue;
        }
        for (i = 0; i < s.cfg.nlisten; i++) {
            struct sockaddr_storage ss;
            socklen_t sl = sizeof(ss);
            ws_conn_t *c;
            pthread_t th;
            pthread_attr_t attr;
            int fd;

            if (!(pfds[i].revents & POLLIN)) {
                continue;
            }
            fd = accept4(pfds[i].fd, (struct sockaddr *)&ss, &sl, SOCK_CLOEXEC);
            if (fd < 0) {
                continue;
            }
            pthread_mutex_lock(&s.lock);
            if (s.active >= s.cfg.max_connections) {
                pthread_mutex_unlock(&s.lock);
                ws_send_json_error(fd, 503, "EBUSY", "too many connections", NULL);
                close(fd);
                continue;
            }
            s.active++;
            pthread_mutex_unlock(&s.lock);
            rc_socket_timeouts(fd, s.cfg.timeout);
            c = (ws_conn_t *)calloc(1, sizeof(*c));
            if (!c) {
                close(fd);
                continue;
            }
            c->srv = &s;
            c->fd = fd;
            if (ss.ss_family == AF_INET) {
                inet_ntop(AF_INET, &((struct sockaddr_in *)&ss)->sin_addr, c->peer,
                          sizeof(c->peer));
            } else if (ss.ss_family == AF_INET6) {
                inet_ntop(AF_INET6, &((struct sockaddr_in6 *)&ss)->sin6_addr, c->peer,
                          sizeof(c->peer));
            } else {
                snprintf(c->peer, sizeof(c->peer), "unix");
            }
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &attr, ws_thread, c) != 0) {
                close(fd);
                free(c);
                pthread_mutex_lock(&s.lock);
                s.active--;
                pthread_mutex_unlock(&s.lock);
            }
            pthread_attr_destroy(&attr);
        }
    }
    ws_log("stopping");
    for (i = 0; i < s.cfg.nlisten; i++) {
        close(pfds[i].fd);
        if (!strncmp(s.cfg.listen[i], "unix:", 5)) {
            unlink(s.cfg.listen[i] + 5);
        }
    }
    free(pfds);
    ws_auth_destroy(s.auth);
    ws_config_free(&s.cfg);
    return 0;
}
