#ifndef REPOCTLWS_H
#define REPOCTLWS_H

#include <stddef.h>

#define REPOCTLWS_VERSION "1.8.1"

/* ------------------------------------------------------------------ */
/* configuration                                                       */
/* ------------------------------------------------------------------ */

typedef struct ws_user {
    char *name;
    char *password_hash;     /* crypt(3) hash; NULL -> PAM only */
    char **roles;
    size_t nroles;
    char **groups;
    size_t ngroups;
} ws_user_t;

typedef enum ws_map_kind { WS_MAP_USER, WS_MAP_GROUP } ws_map_kind_t;

typedef struct ws_role_map {
    ws_map_kind_t kind;
    char *subject;
    char *role;
} ws_role_map_t;

typedef struct ws_acl_rule {
    int allow;
    char *who;               /* "*", "user:x", "group:x", "role:x" */
    char **ops;              /* "*" or operation names */
    size_t nops;
    char **repos;            /* fnmatch patterns; "*" matches everything */
    size_t nrepos;
} ws_acl_rule_t;

typedef struct ws_config {
    char *file;
    char **listen;           /* "host:port", "[v6]:port" or "unix:/path" */
    size_t nlisten;
    char *repoctld;
    unsigned long long max_body;
    unsigned timeout;
    unsigned max_connections;
    unsigned unix_mode;
    char *repo_url;          /* public URL template, "{name}" is replaced */

    char *realm;
    int basic;
    char *pam_service;       /* NULL -> PAM disabled */
    unsigned auth_cache;     /* seconds a successful Basic login is reused, 0 = off */
    unsigned auth_cache_max; /* entries */

    int oauth;
    char *oauth_issuer;
    char *oauth_audience;
    char *oauth_secret;      /* HS* */
    char *oauth_public_key;  /* PEM path for RS*, PS*, ES* */
    char *oauth_user_claim;
    char *oauth_groups_claim;
    long oauth_leeway;

    int kerberos;
    char *krb_keytab;
    char *krb_service;
    int krb_strip_realm;

    ws_user_t *users;
    size_t nusers;
    ws_role_map_t *maps;
    size_t nmaps;
    char *default_role;      /* NULL -> no role */
    ws_acl_rule_t *acl;
    size_t nacl;
} ws_config_t;

int ws_config_load(const char *path, ws_config_t *cfg, char **error);
void ws_config_free(ws_config_t *cfg);

/* ------------------------------------------------------------------ */
/* identity and authorization                                          */
/* ------------------------------------------------------------------ */

typedef struct ws_identity {
    char *user;
    char *method;            /* basic, pam, oauth, kerberos */
    char **groups;
    size_t ngroups;
    char **roles;
    size_t nroles;
} ws_identity_t;

void ws_identity_free(ws_identity_t *id);

/* Opaque per-process auth context (OAuth key), created explicitly. */
typedef struct ws_auth ws_auth_t;

int ws_auth_create(const ws_config_t *cfg, ws_auth_t **out, char **error);
void ws_auth_destroy(ws_auth_t *auth);

/*
 * Authenticate an Authorization header value. Returns 1 and fills `id` on
 * success, 0 on failure. `challenge` may receive a malloc()ed value for a
 * WWW-Authenticate response header (Kerberos mutual auth token).
 */
int ws_authenticate(const ws_config_t *cfg, const ws_auth_t *auth, const char *header,
                    ws_identity_t *id, char **challenge);

/* Resolve groups (config + system NSS/SSSD) and roles for the identity. */
void ws_resolve_roles(const ws_config_t *cfg, ws_identity_t *id);

/*
 * Login cache (auth.cache): a successful Basic login and its resolved groups
 * and roles are reused for auth.cache seconds, so PAM/SSSD (kinit, HBAC) and
 * NSS run once per user instead of once per request. Keyed by an HMAC of the
 * Authorization header with a per-process random key; passwords are never
 * stored. Failures are never cached. Returns 1 and fills `id` on a hit.
 */
int ws_auth_cache_get(const ws_config_t *cfg, ws_auth_t *auth, const char *header,
                      ws_identity_t *id);
void ws_auth_cache_put(const ws_config_t *cfg, ws_auth_t *auth, const char *header,
                       const ws_identity_t *id);

/* 1 if `id` may perform `op` on `repo` (repo may be NULL). */
int ws_authorize(const ws_config_t *cfg, const ws_identity_t *id, const char *op,
                 const char *repo);

/* base64 (standard or url alphabet); out is malloc()ed and NUL-terminated */
int ws_b64_decode(const char *in, size_t len, unsigned char **out, size_t *outlen);
char *ws_b64_encode(const unsigned char *in, size_t len);

void ws_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* REPOCTLWS_H */
