#include "docker_int.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct dk_jp {
    const char *p;
    const char *end;
} dk_jp_t;

static void dk_ws(dk_jp_t *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) {
        j->p++;
    }
}

void dk_json_free(dk_json_t *v)
{
    size_t i;

    if (!v) {
        return;
    }
    for (i = 0; i < v->count; i++) {
        dk_json_free(v->items[i]);
        if (v->keys) {
            free(v->keys[i]);
        }
    }
    free(v->items);
    free(v->keys);
    free(v->text);
    free(v);
}

static int dk_push(dk_json_t *v, char *key, dk_json_t *item)
{
    if (v->count == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        dk_json_t **items;

        if (cap > SIZE_MAX / sizeof(*items)) {
            return -1;
        }
        items = (dk_json_t **)realloc(v->items, cap * sizeof(*items));
        if (!items) {
            return -1;
        }
        v->items = items;
        if (v->type == DK_JOBJ) {
            char **keys = (char **)realloc(v->keys, cap * sizeof(*keys));
            if (!keys) {
                return -1;
            }
            v->keys = keys;
        }
        v->cap = cap;
    }
    v->items[v->count] = item;
    if (v->type == DK_JOBJ) {
        v->keys[v->count] = key;
    }
    v->count++;
    return 0;
}

static int dk_hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    int i;

    for (i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= (unsigned)(c - 'A' + 10);
        } else {
            return -1;
        }
    }
    *out = v;
    return 0;
}

static size_t dk_utf8(unsigned cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static char *dk_string(dk_jp_t *j)
{
    const char *start;
    char *out;
    size_t n = 0;

    if (j->p >= j->end || *j->p != '"') {
        return NULL;
    }
    j->p++;
    start = j->p;
    /* output is never longer than the escaped input */
    while (j->p < j->end && *j->p != '"') {
        if (*j->p == '\\') {
            j->p++;
        }
        j->p++;
    }
    if (j->p >= j->end) {
        return NULL;
    }
    out = (char *)malloc((size_t)(j->p - start) + 1);
    if (!out) {
        return NULL;
    }
    j->p = start;
    while (*j->p != '"') {
        unsigned char c = (unsigned char)*j->p;

        if (c < 0x20) {
            free(out);
            return NULL;
        }
        if (c != '\\') {
            out[n++] = (char)c;
            j->p++;
            continue;
        }
        j->p++;
        switch (*j->p) {
        case '"': out[n++] = '"'; break;
        case '\\': out[n++] = '\\'; break;
        case '/': out[n++] = '/'; break;
        case 'b': out[n++] = '\b'; break;
        case 'f': out[n++] = '\f'; break;
        case 'n': out[n++] = '\n'; break;
        case 'r': out[n++] = '\r'; break;
        case 't': out[n++] = '\t'; break;
        case 'u': {
            unsigned cp;
            if (j->end - j->p < 5 || dk_hex4(j->p + 1, &cp)) {
                free(out);
                return NULL;
            }
            j->p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && j->end - j->p >= 7 &&
                j->p[1] == '\\' && j->p[2] == 'u') {
                unsigned lo;
                if (!dk_hex4(j->p + 3, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    j->p += 6;
                }
            }
            if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                cp = 0xFFFD; /* no embedded NUL, no lone surrogates */
            }
            /* \uXXXX is 6 input bytes, at most 4 output bytes */
            n += dk_utf8(cp, out + n);
            break;
        }
        default:
            free(out);
            return NULL;
        }
        j->p++;
    }
    j->p++;
    out[n] = '\0';
    return out;
}

static dk_json_t *dk_value(dk_jp_t *j, int depth);

static dk_json_t *dk_new(dk_jtype_t t)
{
    dk_json_t *v = (dk_json_t *)calloc(1, sizeof(*v));
    if (v) {
        v->type = t;
    }
    return v;
}

static dk_json_t *dk_container(dk_jp_t *j, int depth, int object)
{
    dk_json_t *v = dk_new(object ? DK_JOBJ : DK_JARR);
    char close = object ? '}' : ']';

    if (!v) {
        return NULL;
    }
    j->p++;
    dk_ws(j);
    if (j->p < j->end && *j->p == close) {
        j->p++;
        return v;
    }
    for (;;) {
        char *key = NULL;
        dk_json_t *item;

        dk_ws(j);
        if (object) {
            key = dk_string(j);
            if (!key) {
                dk_json_free(v);
                return NULL;
            }
            dk_ws(j);
            if (j->p >= j->end || *j->p != ':') {
                free(key);
                dk_json_free(v);
                return NULL;
            }
            j->p++;
        }
        item = dk_value(j, depth + 1);
        if (!item || dk_push(v, key, item)) {
            free(key);
            dk_json_free(item);
            dk_json_free(v);
            return NULL;
        }
        dk_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        if (j->p < j->end && *j->p == close) {
            j->p++;
            return v;
        }
        dk_json_free(v);
        return NULL;
    }
}

static int dk_lit(dk_jp_t *j, const char *lit)
{
    size_t n = strlen(lit);
    if ((size_t)(j->end - j->p) >= n && !memcmp(j->p, lit, n)) {
        j->p += n;
        return 1;
    }
    return 0;
}

static dk_json_t *dk_value(dk_jp_t *j, int depth)
{
    dk_json_t *v;

    if (depth > DK_JSON_MAX_DEPTH) {
        return NULL;
    }
    dk_ws(j);
    if (j->p >= j->end) {
        return NULL;
    }
    switch (*j->p) {
    case '{':
        return dk_container(j, depth, 1);
    case '[':
        return dk_container(j, depth, 0);
    case '"':
        v = dk_new(DK_JSTR);
        if (v && !(v->text = dk_string(j))) {
            dk_json_free(v);
            v = NULL;
        }
        return v;
    default:
        break;
    }
    if (dk_lit(j, "true") || dk_lit(j, "false")) {
        v = dk_new(DK_JBOOL);
        if (v) {
            v->boolean = j->p[-1] == 'e' && j->p[-2] == 'u';
        }
        return v;
    }
    if (dk_lit(j, "null")) {
        return dk_new(DK_JNULL);
    }
    {
        const char *s = j->p;
        while (j->p < j->end && (strchr("+-.eE", *j->p) || (*j->p >= '0' && *j->p <= '9'))) {
            j->p++;
        }
        if (j->p == s || j->p - s > 64) {
            return NULL;
        }
        v = dk_new(DK_JNUM);
        if (!v) {
            return NULL;
        }
        v->text = (char *)malloc((size_t)(j->p - s) + 1);
        if (!v->text) {
            dk_json_free(v);
            return NULL;
        }
        memcpy(v->text, s, (size_t)(j->p - s));
        v->text[j->p - s] = '\0';
        return v;
    }
}

int dk_json_parse(const char *text, size_t len, dk_json_t **out)
{
    dk_jp_t j;
    dk_json_t *v;

    if (!text || !out || len > DK_JSON_MAX_SIZE) {
        return -1;
    }
    *out = NULL;
    j.p = text;
    j.end = text + len;
    v = dk_value(&j, 0);
    if (!v) {
        return -1;
    }
    dk_ws(&j);
    if (j.p != j.end) {
        dk_json_free(v);
        return -1;
    }
    *out = v;
    return 0;
}

const dk_json_t *dk_json_get(const dk_json_t *obj, const char *key)
{
    size_t i;

    if (!obj || obj->type != DK_JOBJ || !key) {
        return NULL;
    }
    for (i = 0; i < obj->count; i++) {
        if (!strcmp(obj->keys[i], key)) {
            return obj->items[i];
        }
    }
    return NULL;
}

const char *dk_json_str(const dk_json_t *obj, const char *key)
{
    const dk_json_t *v = dk_json_get(obj, key);
    return v && v->type == DK_JSTR ? v->text : NULL;
}

const dk_json_t *dk_json_at(const dk_json_t *arr, size_t index)
{
    return arr && arr->type == DK_JARR && index < arr->count ? arr->items[index] : NULL;
}
