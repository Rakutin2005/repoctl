#define _GNU_SOURCE
#include "ws.h"

#include "rc_json.h"

#include <crypt.h>
#include <fnmatch.h>
#include <grp.h>
#include <openssl/crypto.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifdef REPOCTL_WITH_PAM
#include <security/pam_appl.h>
#endif
#ifdef REPOCTL_WITH_KERBEROS
#include <gssapi/gssapi.h>
#include <gssapi/gssapi_krb5.h>
#endif

typedef struct ws_cache_entry {
    unsigned char key[32];   /* HMAC-SHA256(cache_key, Authorization header) */
    long long expires;       /* CLOCK_MONOTONIC, ms */
    ws_identity_t id;        /* resolved: user, method, groups, roles */
} ws_cache_entry_t;

struct ws_auth {
    EVP_PKEY *oauth_key;
    pthread_mutex_t mu;      /* login cache */
    unsigned char cache_key[32];
    ws_cache_entry_t *cache;
    size_t ncache;
};

void ws_log(const char *fmt, ...)
{
    va_list ap;
    struct timespec ts;
    struct tm tm;
    char stamp[32];

    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    fprintf(stderr, "%s repoctlws[%ld] ", stamp, (long)getpid());
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

/* ------------------------------------------------------------------ */
/* base64                                                              */
/* ------------------------------------------------------------------ */

static int ws_b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+' || c == '-') {
        return 62;
    }
    if (c == '/' || c == '_') {
        return 63;
    }
    return -1;
}

int ws_b64_decode(const char *in, size_t len, unsigned char **out, size_t *outlen)
{
    unsigned char *buf = (unsigned char *)malloc(len * 3 / 4 + 4);
    unsigned int acc = 0;
    int bits = 0;
    size_t o = 0;
    size_t i;

    if (!buf) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        int v;
        if (in[i] == '=') {
            break;
        }
        v = ws_b64_val(in[i]);
        if (v < 0) {
            free(buf);
            return -1;
        }
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            buf[o++] = (unsigned char)(acc >> bits);
        }
    }
    buf[o] = '\0';
    *out = buf;
    *outlen = o;
    return 0;
}

char *ws_b64_encode(const unsigned char *in, size_t len)
{
    const char *tab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = (char *)malloc((len + 2) / 3 * 4 + 1);
    size_t i;
    size_t o = 0;

    if (!out) {
        return NULL;
    }
    for (i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < len) {
            v |= (unsigned)in[i + 1] << 8;
        }
        if (i + 2 < len) {
            v |= in[i + 2];
        }
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = i + 1 < len ? tab[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? tab[v & 63] : '=';
    }
    out[o] = '\0';
    return out;
}

/* ------------------------------------------------------------------ */
/* identity helpers                                                    */
/* ------------------------------------------------------------------ */

static void ws_strv_push(char ***v, size_t *n, const char *s)
{
    size_t i;
    char **g;

    for (i = 0; i < *n; i++) {
        if (!strcmp((*v)[i], s)) {
            return;
        }
    }
    g = (char **)realloc(*v, (*n + 1) * sizeof(char *));
    if (!g) {
        return;
    }
    *v = g;
    g[*n] = strdup(s);
    if (g[*n]) {
        (*n)++;
    }
}

void ws_identity_free(ws_identity_t *id)
{
    size_t i;

    if (!id) {
        return;
    }
    for (i = 0; i < id->ngroups; i++) {
        free(id->groups[i]);
    }
    for (i = 0; i < id->nroles; i++) {
        free(id->roles[i]);
    }
    free(id->groups);
    free(id->roles);
    free(id->user);
    free(id->method);
    memset(id, 0, sizeof(*id));
}

static const ws_user_t *ws_find_user(const ws_config_t *cfg, const char *name)
{
    size_t i;

    for (i = 0; i < cfg->nusers; i++) {
        if (!strcmp(cfg->users[i].name, name)) {
            return &cfg->users[i];
        }
    }
    return NULL;
}

static int ws_user_name_ok(const char *u)
{
    const char *p;

    if (!u || !*u || strlen(u) > 256) {
        return 0;
    }
    for (p = u; *p; p++) {
        if ((unsigned char)*p < 0x21 || *p == ':' || *p == '/' || *p == '\\') {
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Basic: config users (crypt(3) hashes) and PAM (system/SSSD users)   */
/* ------------------------------------------------------------------ */

static int ws_check_hash(const char *password, const char *hash)
{
    struct crypt_data *data = (struct crypt_data *)calloc(1, sizeof(*data));
    const char *out;
    int ok = 0;

    if (!data) {
        return 0;
    }
    out = crypt_r(password, hash, data);
    if (out && out[0] != '*' && strlen(out) == strlen(hash)) {
        ok = CRYPTO_memcmp(out, hash, strlen(hash)) == 0;
    }
    OPENSSL_cleanse(data, sizeof(*data));
    free(data);
    return ok;
}

#ifdef REPOCTL_WITH_PAM
typedef struct ws_pam_ctx {
    const char *password;
} ws_pam_ctx_t;

static int ws_pam_conv(int num, const struct pam_message **msg, struct pam_response **resp,
                       void *appdata)
{
    ws_pam_ctx_t *ctx = (ws_pam_ctx_t *)appdata;
    struct pam_response *r;
    int i;

    if (num <= 0 || num > 32) {
        return PAM_CONV_ERR;
    }
    r = (struct pam_response *)calloc((size_t)num, sizeof(*r));
    if (!r) {
        return PAM_BUF_ERR;
    }
    for (i = 0; i < num; i++) {
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON) {
            r[i].resp = strdup(ctx->password);
            if (!r[i].resp) {
                int k;
                for (k = 0; k < i; k++) {
                    free(r[k].resp);
                }
                free(r);
                return PAM_BUF_ERR;
            }
        }
    }
    *resp = r;
    return PAM_SUCCESS;
}

static int ws_pam_auth(const char *service, const char *user, const char *password)
{
    ws_pam_ctx_t ctx;
    struct pam_conv conv;
    pam_handle_t *h = NULL;
    int rc;

    ctx.password = password;
    conv.conv = ws_pam_conv;
    conv.appdata_ptr = &ctx;
    rc = pam_start(service, user, &conv, &h);
    if (rc != PAM_SUCCESS) {
        return 0;
    }
    rc = pam_authenticate(h, PAM_DISALLOW_NULL_AUTHTOK | PAM_SILENT);
    if (rc == PAM_SUCCESS) {
        rc = pam_acct_mgmt(h, PAM_SILENT);
    }
    pam_end(h, rc);
    return rc == PAM_SUCCESS;
}
#endif

static int ws_auth_basic(const ws_config_t *cfg, const char *b64, ws_identity_t *id)
{
    unsigned char *dec = NULL;
    size_t len = 0;
    char *colon;
    const ws_user_t *u;
    int ok = 0;

    if (!cfg->basic || ws_b64_decode(b64, strlen(b64), &dec, &len) != 0) {
        return 0;
    }
    if (memchr(dec, '\0', len)) {
        free(dec);
        return 0;
    }
    colon = strchr((char *)dec, ':');
    if (!colon) {
        free(dec);
        return 0;
    }
    *colon = '\0';
    if (!ws_user_name_ok((char *)dec)) {
        OPENSSL_cleanse(dec, len);
        free(dec);
        return 0;
    }
    u = ws_find_user(cfg, (char *)dec);
    if (u && u->password_hash) {
        ok = ws_check_hash(colon + 1, u->password_hash);
        if (ok) {
            id->method = strdup("basic");
        }
    }
#ifdef REPOCTL_WITH_PAM
    else if (cfg->pam_service) {
        ok = ws_pam_auth(cfg->pam_service, (char *)dec, colon + 1);
        if (ok) {
            id->method = strdup("pam");
        }
    }
#endif
    if (ok) {
        id->user = strdup((char *)dec);
    }
    OPENSSL_cleanse(dec, len);
    free(dec);
    return ok && id->user;
}

/* ------------------------------------------------------------------ */
/* OAuth 2.0 bearer tokens: JWT (RFC 7519) validated locally           */
/* ------------------------------------------------------------------ */

static const EVP_MD *ws_jwt_md(const char *alg)
{
    const char *bits = alg + 2;

    if (!strcmp(bits, "256")) {
        return EVP_sha256();
    }
    if (!strcmp(bits, "384")) {
        return EVP_sha384();
    }
    if (!strcmp(bits, "512")) {
        return EVP_sha512();
    }
    return NULL;
}

static int ws_jwt_verify_sig(const ws_config_t *cfg, const ws_auth_t *auth, const char *alg,
                             const char *signing_input, size_t input_len,
                             const unsigned char *sig, size_t siglen)
{
    const EVP_MD *md;

    if (strlen(alg) != 5) {
        return 0;
    }
    md = ws_jwt_md(alg);
    if (!md) {
        return 0;
    }
    if (!strncmp(alg, "HS", 2)) {
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned int maclen = 0;

        if (!cfg->oauth_secret ||
            !HMAC(md, cfg->oauth_secret, (int)strlen(cfg->oauth_secret),
                  (const unsigned char *)signing_input, input_len, mac, &maclen)) {
            return 0;
        }
        return maclen == siglen && CRYPTO_memcmp(mac, sig, siglen) == 0;
    }
    if (!auth->oauth_key) {
        return 0;
    }
    {
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        EVP_PKEY_CTX *pctx = NULL;
        unsigned char *der = NULL;
        size_t derlen = siglen;
        const unsigned char *use = sig;
        int key_type = EVP_PKEY_base_id(auth->oauth_key);
        int ok = 0;

        if (!ctx) {
            return 0;
        }
        if (!strncmp(alg, "RS", 2) || !strncmp(alg, "PS", 2)) {
            if (key_type != EVP_PKEY_RSA && key_type != EVP_PKEY_RSA_PSS) {
                EVP_MD_CTX_free(ctx);
                return 0;
            }
        } else if (!strncmp(alg, "ES", 2)) {
            /* JOSE ECDSA signatures are raw r||s; OpenSSL wants DER */
            ECDSA_SIG *es;
            BIGNUM *r;
            BIGNUM *s;
            int dl;

            if (key_type != EVP_PKEY_EC || siglen % 2 || siglen > 132) {
                EVP_MD_CTX_free(ctx);
                return 0;
            }
            es = ECDSA_SIG_new();
            r = BN_bin2bn(sig, (int)(siglen / 2), NULL);
            s = BN_bin2bn(sig + siglen / 2, (int)(siglen / 2), NULL);
            if (!es || !r || !s || !ECDSA_SIG_set0(es, r, s)) {
                ECDSA_SIG_free(es);
                BN_free(r);
                BN_free(s);
                EVP_MD_CTX_free(ctx);
                return 0;
            }
            dl = i2d_ECDSA_SIG(es, &der);
            ECDSA_SIG_free(es);
            if (dl <= 0) {
                EVP_MD_CTX_free(ctx);
                return 0;
            }
            use = der;
            derlen = (size_t)dl;
        } else {
            EVP_MD_CTX_free(ctx);
            return 0;
        }
        if (EVP_DigestVerifyInit(ctx, &pctx, md, NULL, auth->oauth_key) == 1) {
            if (!strncmp(alg, "PS", 2)) {
                EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING);
                EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST);
            }
            ok = EVP_DigestVerify(ctx, use, derlen, (const unsigned char *)signing_input,
                                  input_len) == 1;
        }
        OPENSSL_free(der);
        EVP_MD_CTX_free(ctx);
        return ok;
    }
}

static int ws_aud_ok(const rc_json_t *claims, const char *audience)
{
    const rc_json_t *aud = rc_json_get(claims, "aud");
    size_t i;

    if (!audience) {
        return 1;
    }
    if (!aud) {
        return 0;
    }
    if (aud->type == RC_JSON_STRING) {
        return !strcmp(aud->string, audience);
    }
    if (aud->type == RC_JSON_ARRAY) {
        for (i = 0; i < aud->count; i++) {
            if (aud->items[i]->type == RC_JSON_STRING && !strcmp(aud->items[i]->string, audience)) {
                return 1;
            }
        }
    }
    return 0;
}

static int ws_auth_bearer(const ws_config_t *cfg, const ws_auth_t *auth, const char *token,
                          ws_identity_t *id)
{
    const char *dot1 = strchr(token, '.');
    const char *dot2 = dot1 ? strchr(dot1 + 1, '.') : NULL;
    unsigned char *hdr = NULL;
    unsigned char *body = NULL;
    unsigned char *sig = NULL;
    size_t hlen = 0;
    size_t blen = 0;
    size_t slen = 0;
    rc_json_t *h = NULL;
    rc_json_t *c = NULL;
    const char *alg;
    double now = (double)time(NULL);
    double t;
    const char *user;
    int ok = 0;

    if (!cfg->oauth || !dot1 || !dot2 || strchr(dot2 + 1, '.') || strlen(token) > 16384) {
        return 0;
    }
    if (ws_b64_decode(token, (size_t)(dot1 - token), &hdr, &hlen) != 0 ||
        ws_b64_decode(dot1 + 1, (size_t)(dot2 - dot1 - 1), &body, &blen) != 0 ||
        ws_b64_decode(dot2 + 1, strlen(dot2 + 1), &sig, &slen) != 0) {
        goto out;
    }
    h = rc_json_parse((const char *)hdr, hlen);
    c = rc_json_parse((const char *)body, blen);
    if (!h || !c || h->type != RC_JSON_OBJECT || c->type != RC_JSON_OBJECT) {
        goto out;
    }
    alg = rc_json_string(h, "alg");
    /* "none" and unknown algorithms are never accepted */
    if (!alg || !ws_jwt_verify_sig(cfg, auth, alg, token, (size_t)(dot2 - token), sig, slen)) {
        goto out;
    }
    if (rc_json_number(c, "exp", &t) != 0 || now > t + (double)cfg->oauth_leeway) {
        goto out;
    }
    if (rc_json_number(c, "nbf", &t) == 0 && now + (double)cfg->oauth_leeway < t) {
        goto out;
    }
    if (cfg->oauth_issuer) {
        const char *iss = rc_json_string(c, "iss");
        if (!iss || strcmp(iss, cfg->oauth_issuer)) {
            goto out;
        }
    }
    if (!ws_aud_ok(c, cfg->oauth_audience)) {
        goto out;
    }
    user = rc_json_string(c, cfg->oauth_user_claim);
    if (!user) {
        user = rc_json_string(c, "sub");
    }
    if (!ws_user_name_ok(user)) {
        goto out;
    }
    id->user = strdup(user);
    id->method = strdup("oauth");
    {
        const rc_json_t *g = rc_json_get(c, cfg->oauth_groups_claim);
        size_t i;
        for (i = 0; g && g->type == RC_JSON_ARRAY && i < g->count; i++) {
            if (g->items[i]->type == RC_JSON_STRING) {
                const char *name = g->items[i]->string;
                /* Keycloak style "/group/sub" paths: keep the last part */
                const char *slash = strrchr(name, '/');
                ws_strv_push(&id->groups, &id->ngroups, slash ? slash + 1 : name);
            }
        }
    }
    ok = id->user != NULL;
out:
    rc_json_free(h);
    rc_json_free(c);
    free(hdr);
    free(body);
    free(sig);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Kerberos: SPNEGO "Negotiate" via GSSAPI                             */
/* ------------------------------------------------------------------ */

#ifdef REPOCTL_WITH_KERBEROS
static int ws_auth_negotiate(const ws_config_t *cfg, const char *b64, ws_identity_t *id,
                             char **challenge)
{
    OM_uint32 major;
    OM_uint32 minor;
    gss_ctx_id_t ctx = GSS_C_NO_CONTEXT;
    gss_cred_id_t cred = GSS_C_NO_CREDENTIAL;
    gss_buffer_desc in = GSS_C_EMPTY_BUFFER;
    gss_buffer_desc out = GSS_C_EMPTY_BUFFER;
    gss_buffer_desc name_buf = GSS_C_EMPTY_BUFFER;
    gss_name_t src = GSS_C_NO_NAME;
    gss_name_t server = GSS_C_NO_NAME;
    unsigned char *token = NULL;
    size_t tlen = 0;
    int ok = 0;

    if (!cfg->kerberos || ws_b64_decode(b64, strlen(b64), &token, &tlen) != 0) {
        return 0;
    }
    if (cfg->krb_service) {
        gss_buffer_desc sname;
        sname.value = cfg->krb_service;
        sname.length = strlen(cfg->krb_service);
        major = gss_import_name(&minor, &sname, GSS_C_NT_HOSTBASED_SERVICE, &server);
        if (GSS_ERROR(major)) {
            free(token);
            return 0;
        }
    }
    major = gss_acquire_cred(&minor, server, GSS_C_INDEFINITE, GSS_C_NO_OID_SET, GSS_C_ACCEPT,
                             &cred, NULL, NULL);
    if (GSS_ERROR(major)) {
        ws_log("kerberos: cannot acquire acceptor credentials (keytab?)");
        goto out;
    }
    in.value = token;
    in.length = tlen;
    major = gss_accept_sec_context(&minor, &ctx, cred, &in, GSS_C_NO_CHANNEL_BINDINGS, &src,
                                   NULL, &out, NULL, NULL, NULL);
    if (out.length && challenge) {
        char *enc = ws_b64_encode((const unsigned char *)out.value, out.length);
        if (enc && asprintf(challenge, "Negotiate %s", enc) < 0) {
            *challenge = NULL;
        }
        free(enc);
    }
    if (major != GSS_S_COMPLETE) {
        goto out; /* multi-leg exchanges are not supported over HTTP/1.0 style */
    }
    major = gss_display_name(&minor, src, &name_buf, NULL);
    if (!GSS_ERROR(major) && name_buf.length && name_buf.length < 512) {
        char *name = strndup((const char *)name_buf.value, name_buf.length);
        if (name && cfg->krb_strip_realm) {
            char *at = strchr(name, '@');
            if (at) {
                *at = '\0';
            }
        }
        if (name && ws_user_name_ok(name)) {
            id->user = name;
            id->method = strdup("kerberos");
            ok = 1;
        } else {
            free(name);
        }
    }
out:
    gss_release_buffer(&minor, &name_buf);
    gss_release_buffer(&minor, &out);
    gss_release_name(&minor, &src);
    gss_release_name(&minor, &server);
    if (ctx != GSS_C_NO_CONTEXT) {
        gss_delete_sec_context(&minor, &ctx, GSS_C_NO_BUFFER);
    }
    if (cred != GSS_C_NO_CREDENTIAL) {
        gss_release_cred(&minor, &cred);
    }
    free(token);
    return ok;
}
#endif

/* ------------------------------------------------------------------ */
/* entry points                                                        */
/* ------------------------------------------------------------------ */

int ws_auth_create(const ws_config_t *cfg, ws_auth_t **out, char **error)
{
    ws_auth_t *a = (ws_auth_t *)calloc(1, sizeof(*a));

    *out = NULL;
    if (!a) {
        return -1;
    }
    pthread_mutex_init(&a->mu, NULL);
    if (RAND_bytes(a->cache_key, (int)sizeof(a->cache_key)) != 1) {
        if (error) {
            *error = strdup("cannot initialise the login cache key");
        }
        pthread_mutex_destroy(&a->mu);
        free(a);
        return -1;
    }
    if (cfg->oauth && cfg->oauth_public_key) {
        FILE *f = fopen(cfg->oauth_public_key, "r");
        if (f) {
            a->oauth_key = PEM_read_PUBKEY(f, NULL, NULL, NULL);
            fclose(f);
        }
        if (!a->oauth_key) {
            if (error && asprintf(error, "cannot read OAuth public key %s",
                                  cfg->oauth_public_key) < 0) {
                *error = NULL;
            }
            free(a);
            return -1;
        }
    }
#ifdef REPOCTL_WITH_KERBEROS
    if (cfg->kerberos && cfg->krb_keytab) {
        /* explicit, once, at startup: the acceptor keytab for GSSAPI */
        if (krb5_gss_register_acceptor_identity(cfg->krb_keytab) != GSS_S_COMPLETE) {
            if (error && asprintf(error, "cannot use keytab %s", cfg->krb_keytab) < 0) {
                *error = NULL;
            }
            free(a);
            return -1;
        }
    }
#else
    if (cfg->kerberos) {
        if (error) {
            *error = strdup("kerberos is configured but repoctlws was built without GSSAPI");
        }
        free(a);
        return -1;
    }
#endif
#ifndef REPOCTL_WITH_PAM
    if (cfg->pam_service) {
        ws_log("PAM support not compiled in; pam_service ignored");
    }
#endif
    *out = a;
    return 0;
}

void ws_auth_destroy(ws_auth_t *auth)
{
    size_t i;

    if (auth) {
        for (i = 0; i < auth->ncache; i++) {
            ws_identity_free(&auth->cache[i].id);
        }
        free(auth->cache);
        OPENSSL_cleanse(auth->cache_key, sizeof(auth->cache_key));
        pthread_mutex_destroy(&auth->mu);
        EVP_PKEY_free(auth->oauth_key);
        free(auth);
    }
}

static long long ws_mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000L;
}

/* Only "Basic ..." headers are cached (Bearer is verified locally anyway,
 * Negotiate is a per-connection exchange). */
static int ws_cache_digest(const ws_auth_t *auth, const char *header, unsigned char out[32])
{
    unsigned int len = 32;

    if (!header) {
        return -1;
    }
    while (*header == ' ') {
        header++;
    }
    if (strncasecmp(header, "Basic ", 6)) {
        return -1;
    }
    return HMAC(EVP_sha256(), auth->cache_key, (int)sizeof(auth->cache_key),
                (const unsigned char *)header, strlen(header), out, &len) && len == 32 ? 0 : -1;
}

static int ws_identity_copy(const ws_identity_t *src, ws_identity_t *dst)
{
    size_t i;

    memset(dst, 0, sizeof(*dst));
    dst->user = strdup(src->user ? src->user : "");
    dst->method = strdup(src->method ? src->method : "");
    for (i = 0; i < src->ngroups; i++) {
        ws_strv_push(&dst->groups, &dst->ngroups, src->groups[i]);
    }
    for (i = 0; i < src->nroles; i++) {
        ws_strv_push(&dst->roles, &dst->nroles, src->roles[i]);
    }
    if (!dst->user || !dst->method || dst->ngroups != src->ngroups ||
        dst->nroles != src->nroles) {
        ws_identity_free(dst);
        return -1;
    }
    return 0;
}

int ws_auth_cache_get(const ws_config_t *cfg, ws_auth_t *auth, const char *header,
                      ws_identity_t *id)
{
    unsigned char key[32];
    long long now;
    size_t i;
    int hit = 0;

    memset(id, 0, sizeof(*id));
    if (!cfg->auth_cache || ws_cache_digest(auth, header, key) != 0) {
        return 0;
    }
    now = ws_mono_ms();
    pthread_mutex_lock(&auth->mu);
    for (i = 0; i < auth->ncache; i++) {
        ws_cache_entry_t *e = &auth->cache[i];
        if (e->expires > now && CRYPTO_memcmp(e->key, key, sizeof(key)) == 0) {
            hit = ws_identity_copy(&e->id, id) == 0;
            break;
        }
    }
    pthread_mutex_unlock(&auth->mu);
    OPENSSL_cleanse(key, sizeof(key));
    return hit;
}

void ws_auth_cache_put(const ws_config_t *cfg, ws_auth_t *auth, const char *header,
                       const ws_identity_t *id)
{
    ws_cache_entry_t e;
    long long now;
    size_t i;
    size_t slot;

    if (!cfg->auth_cache || ws_cache_digest(auth, header, e.key) != 0 ||
        ws_identity_copy(id, &e.id) != 0) {
        return;
    }
    now = ws_mono_ms();
    e.expires = now + (long long)cfg->auth_cache * 1000LL;
    pthread_mutex_lock(&auth->mu);
    /* drop expired entries and an older entry for the same header */
    for (i = 0; i < auth->ncache;) {
        ws_cache_entry_t *x = &auth->cache[i];
        if (x->expires <= now || CRYPTO_memcmp(x->key, e.key, sizeof(e.key)) == 0) {
            ws_identity_free(&x->id);
            auth->cache[i] = auth->cache[--auth->ncache];
        } else {
            i++;
        }
    }
    slot = auth->ncache;
    if (auth->ncache >= cfg->auth_cache_max) {
        /* full: replace the entry closest to expiry */
        slot = 0;
        for (i = 1; i < auth->ncache; i++) {
            if (auth->cache[i].expires < auth->cache[slot].expires) {
                slot = i;
            }
        }
        ws_identity_free(&auth->cache[slot].id);
    } else {
        ws_cache_entry_t *grown =
            (ws_cache_entry_t *)realloc(auth->cache, (auth->ncache + 1) * sizeof(*grown));
        if (!grown) {
            pthread_mutex_unlock(&auth->mu);
            ws_identity_free(&e.id);
            return;
        }
        auth->cache = grown;
        auth->ncache++;
    }
    auth->cache[slot] = e;
    pthread_mutex_unlock(&auth->mu);
}

int ws_authenticate(const ws_config_t *cfg, const ws_auth_t *auth, const char *header,
                    ws_identity_t *id, char **challenge)
{
    memset(id, 0, sizeof(*id));
    if (challenge) {
        *challenge = NULL;
    }
    if (!header) {
        return 0;
    }
    while (*header == ' ') {
        header++;
    }
    if (!strncasecmp(header, "Basic ", 6)) {
        return ws_auth_basic(cfg, header + 6, id);
    }
    if (!strncasecmp(header, "Bearer ", 7)) {
        return ws_auth_bearer(cfg, auth, header + 7, id);
    }
#ifdef REPOCTL_WITH_KERBEROS
    if (!strncasecmp(header, "Negotiate ", 10)) {
        return ws_auth_negotiate(cfg, header + 10, id, challenge);
    }
#endif
    return 0;
}

void ws_resolve_roles(const ws_config_t *cfg, ws_identity_t *id)
{
    const ws_user_t *u = ws_find_user(cfg, id->user);
    size_t i;
    size_t k;

    if (u) {
        for (i = 0; i < u->ngroups; i++) {
            ws_strv_push(&id->groups, &id->ngroups, u->groups[i]);
        }
        for (i = 0; i < u->nroles; i++) {
            ws_strv_push(&id->roles, &id->nroles, u->roles[i]);
        }
    }
    /* system groups through NSS: /etc/group, SSSD, LDAP, ... */
    {
        struct passwd pw;
        struct passwd *res = NULL;
        long sz = sysconf(_SC_GETPW_R_SIZE_MAX);
        char *buf;

        if (sz < 16384) {
            sz = 16384;
        }
        buf = (char *)malloc((size_t)sz);
        if (buf && getpwnam_r(id->user, &pw, buf, (size_t)sz, &res) == 0 && res) {
            int ng = 64;
            gid_t *gids = (gid_t *)malloc((size_t)ng * sizeof(gid_t));

            if (gids && getgrouplist(pw.pw_name, pw.pw_gid, gids, &ng) < 0) {
                gid_t *grown = (gid_t *)realloc(gids, (size_t)ng * sizeof(gid_t));
                gids = grown;
                if (gids && getgrouplist(pw.pw_name, pw.pw_gid, gids, &ng) < 0) {
                    ng = 0;
                }
            }
            for (i = 0; gids && i < (size_t)ng; i++) {
                struct group gr;
                struct group *gres = NULL;
                char *gbuf = (char *)malloc(65536);
                if (gbuf && getgrgid_r(gids[i], &gr, gbuf, 65536, &gres) == 0 && gres) {
                    ws_strv_push(&id->groups, &id->ngroups, gr.gr_name);
                }
                free(gbuf);
            }
            free(gids);
        }
        free(buf);
    }
    for (i = 0; i < cfg->nmaps; i++) {
        const ws_role_map_t *m = &cfg->maps[i];
        if (m->kind == WS_MAP_USER && !strcmp(m->subject, id->user)) {
            ws_strv_push(&id->roles, &id->nroles, m->role);
        } else if (m->kind == WS_MAP_GROUP) {
            for (k = 0; k < id->ngroups; k++) {
                if (!strcmp(m->subject, id->groups[k])) {
                    ws_strv_push(&id->roles, &id->nroles, m->role);
                }
            }
        }
    }
    if (!id->nroles && cfg->default_role) {
        ws_strv_push(&id->roles, &id->nroles, cfg->default_role);
    }
}

/* Role-based defaults (RBAC). */
static int ws_role_permits(const char *role, const char *op)
{
    const char *reader[] = { "ping", "status", "info", "whoami", "repos", "repo", "list",
                             "show", "files", "deps", "rdeps", "graph", "summary", "search",
                             "jobs", "groups", "usage", NULL };
    const char *maintainer[] = { "upload", "alias", "unalias", "increment", "disable",
                                 "enable", "render", "load", "migrate", "edit", "group", NULL };
    size_t i;

    if (!strcmp(role, "admin")) {
        return 1;
    }
    for (i = 0; reader[i]; i++) {
        if (!strcmp(reader[i], op)) {
            return 1;
        }
    }
    if (!strcmp(role, "maintainer")) {
        for (i = 0; maintainer[i]; i++) {
            if (!strcmp(maintainer[i], op)) {
                return 1;
            }
        }
    }
    return 0;
}

static int ws_rule_matches(const ws_acl_rule_t *r, const ws_identity_t *id, const char *op,
                           const char *repo)
{
    size_t i;
    int who = 0;
    int ops = 0;
    int repos = 0;

    if (!strcmp(r->who, "*")) {
        who = 1;
    } else if (!strncmp(r->who, "user:", 5)) {
        who = !strcmp(r->who + 5, id->user);
    } else if (!strncmp(r->who, "group:", 6)) {
        for (i = 0; i < id->ngroups && !who; i++) {
            who = !strcmp(r->who + 6, id->groups[i]);
        }
    } else if (!strncmp(r->who, "role:", 5)) {
        for (i = 0; i < id->nroles && !who; i++) {
            who = !strcmp(r->who + 5, id->roles[i]);
        }
    }
    for (i = 0; i < r->nops && !ops; i++) {
        ops = !strcmp(r->ops[i], "*") || !strcmp(r->ops[i], op);
    }
    for (i = 0; i < r->nrepos && !repos; i++) {
        repos = !strcmp(r->repos[i], "*") ||
                (repo && fnmatch(r->repos[i], repo, 0) == 0);
    }
    return who && ops && repos;
}

int ws_authorize(const ws_config_t *cfg, const ws_identity_t *id, const char *op,
                 const char *repo)
{
    size_t i;

    /* ACL: first matching rule decides */
    for (i = 0; i < cfg->nacl; i++) {
        if (ws_rule_matches(&cfg->acl[i], id, op, repo)) {
            return cfg->acl[i].allow;
        }
    }
    /* RBAC */
    for (i = 0; i < id->nroles; i++) {
        if (ws_role_permits(id->roles[i], op)) {
            return 1;
        }
    }
    return 0;
}
