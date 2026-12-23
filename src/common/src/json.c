#include "rc_json.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct rc_jp {
    const char *p;
    const char *end;
    int depth;
} rc_jp_t;

static void rc_jp_ws(rc_jp_t *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) {
        j->p++;
    }
}

void rc_json_free(rc_json_t *v)
{
    size_t i;

    if (!v) {
        return;
    }
    for (i = 0; i < v->count; i++) {
        rc_json_free(v->items[i]);
        if (v->keys) {
            free(v->keys[i]);
        }
    }
    free(v->items);
    free(v->keys);
    free(v->string);
    free(v);
}

static int rc_put_utf8(char *out, size_t *o, unsigned long cp)
{
    if (cp == 0) {
        return -1;
    }
    if (cp < 0x80) {
        out[(*o)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*o)++] = (char)(0xC0 | (cp >> 6));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[(*o)++] = (char)(0xE0 | (cp >> 12));
        out[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*o)++] = (char)(0xF0 | (cp >> 18));
        out[(*o)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    }
    return 0;
}

static int rc_hex4(const char *p, unsigned long *out)
{
    int i;

    *out = 0;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        *out <<= 4;
        if (c >= '0' && c <= '9') {
            *out |= (unsigned long)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            *out |= (unsigned long)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            *out |= (unsigned long)(c - 'A' + 10);
        } else {
            return -1;
        }
    }
    return 0;
}

static char *rc_jp_string(rc_jp_t *j)
{
    const char *start;
    char *out;
    size_t o = 0;

    if (j->p >= j->end || *j->p != '"') {
        return NULL;
    }
    j->p++;
    start = j->p;
    while (j->p < j->end && *j->p != '"') {
        if (*j->p == '\\') {
            j->p++;
        }
        j->p++;
    }
    if (j->p >= j->end) {
        return NULL;
    }
    out = (char *)malloc((size_t)(j->p - start) * 2 + 1);
    if (!out) {
        return NULL;
    }
    j->p = start;
    while (*j->p != '"') {
        unsigned char c = (unsigned char)*j->p++;

        if (c < 0x20) {
            free(out);
            return NULL;
        }
        if (c != '\\') {
            out[o++] = (char)c;
            continue;
        }
        c = (unsigned char)*j->p++;
        switch (c) {
        case '"': out[o++] = '"'; break;
        case '\\': out[o++] = '\\'; break;
        case '/': out[o++] = '/'; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'n': out[o++] = '\n'; break;
        case 'r': out[o++] = '\r'; break;
        case 't': out[o++] = '\t'; break;
        case 'u': {
            unsigned long cp;
            if (j->end - j->p < 4 || rc_hex4(j->p, &cp) != 0) {
                free(out);
                return NULL;
            }
            j->p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned long lo;
                if (j->end - j->p < 6 || j->p[0] != '\\' || j->p[1] != 'u' ||
                    rc_hex4(j->p + 2, &lo) != 0 || lo < 0xDC00 || lo > 0xDFFF) {
                    free(out);
                    return NULL;
                }
                j->p += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            if (rc_put_utf8(out, &o, cp) != 0) {
                free(out);
                return NULL;
            }
            break;
        }
        default:
            free(out);
            return NULL;
        }
    }
    j->p++;
    out[o] = '\0';
    return out;
}

static rc_json_t *rc_jp_value(rc_jp_t *j);

static int rc_jp_push(rc_json_t *v, char *key, rc_json_t *item)
{
    rc_json_t **items = (rc_json_t **)realloc(v->items, (v->count + 1) * sizeof(*items));

    if (!items) {
        return -1;
    }
    v->items = items;
    if (v->type == RC_JSON_OBJECT) {
        char **keys = (char **)realloc(v->keys, (v->count + 1) * sizeof(*keys));
        if (!keys) {
            return -1;
        }
        v->keys = keys;
        v->keys[v->count] = key;
    }
    v->items[v->count++] = item;
    return 0;
}

static rc_json_t *rc_jp_container(rc_jp_t *j, rc_json_t *v, char close)
{
    j->p++;
    rc_jp_ws(j);
    if (j->p < j->end && *j->p == close) {
        j->p++;
        return v;
    }
    for (;;) {
        char *key = NULL;
        rc_json_t *item;

        rc_jp_ws(j);
        if (v->type == RC_JSON_OBJECT) {
            key = rc_jp_string(j);
            rc_jp_ws(j);
            if (!key || j->p >= j->end || *j->p != ':') {
                free(key);
                rc_json_free(v);
                return NULL;
            }
            j->p++;
        }
        item = rc_jp_value(j);
        if (!item || rc_jp_push(v, key, item) != 0) {
            free(key);
            rc_json_free(item);
            rc_json_free(v);
            return NULL;
        }
        rc_jp_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        if (j->p < j->end && *j->p == close) {
            j->p++;
            return v;
        }
        rc_json_free(v);
        return NULL;
    }
}

static rc_json_t *rc_jp_value(rc_jp_t *j)
{
    rc_json_t *v;

    rc_jp_ws(j);
    if (j->p >= j->end || ++j->depth > 32) {
        return NULL;
    }
    v = (rc_json_t *)calloc(1, sizeof(*v));
    if (!v) {
        return NULL;
    }
    switch (*j->p) {
    case '{':
        v->type = RC_JSON_OBJECT;
        v = rc_jp_container(j, v, '}');
        break;
    case '[':
        v->type = RC_JSON_ARRAY;
        v = rc_jp_container(j, v, ']');
        break;
    case '"':
        v->type = RC_JSON_STRING;
        v->string = rc_jp_string(j);
        if (!v->string) {
            rc_json_free(v);
            v = NULL;
        }
        break;
    case 't':
    case 'f':
    case 'n': {
        const char *word = *j->p == 't' ? "true" : *j->p == 'f' ? "false" : "null";
        size_t len = strlen(word);
        if ((size_t)(j->end - j->p) < len || memcmp(j->p, word, len)) {
            rc_json_free(v);
            v = NULL;
            break;
        }
        j->p += len;
        v->type = *word == 'n' ? RC_JSON_NULL : RC_JSON_BOOL;
        v->boolean = *word == 't';
        break;
    }
    default: {
        const char *s = j->p;
        char *tmp;
        char *endp;

        while (j->p < j->end && (isdigit((unsigned char)*j->p) || strchr("+-.eE", *j->p))) {
            j->p++;
        }
        if (j->p == s) {
            rc_json_free(v);
            v = NULL;
            break;
        }
        tmp = (char *)malloc((size_t)(j->p - s) + 1);
        if (!tmp) {
            rc_json_free(v);
            v = NULL;
            break;
        }
        memcpy(tmp, s, (size_t)(j->p - s));
        tmp[j->p - s] = '\0';
        v->type = RC_JSON_NUMBER;
        v->number = strtod(tmp, &endp);
        if (*endp) {
            rc_json_free(v);
            v = NULL;
        }
        free(tmp);
        break;
    }
    }
    j->depth--;
    return v;
}

rc_json_t *rc_json_parse(const char *text, size_t len)
{
    rc_jp_t j;
    rc_json_t *v;

    if (!text || memchr(text, '\0', len)) {
        return NULL;
    }
    j.p = text;
    j.end = text + len;
    j.depth = 0;
    v = rc_jp_value(&j);
    rc_jp_ws(&j);
    if (v && j.p != j.end) {
        rc_json_free(v);
        return NULL;
    }
    return v;
}

const rc_json_t *rc_json_get(const rc_json_t *object, const char *key)
{
    size_t i;

    if (!object || object->type != RC_JSON_OBJECT || !key) {
        return NULL;
    }
    for (i = 0; i < object->count; i++) {
        if (!strcmp(object->keys[i], key)) {
            return object->items[i];
        }
    }
    return NULL;
}

const char *rc_json_string(const rc_json_t *object, const char *key)
{
    const rc_json_t *v = rc_json_get(object, key);
    return v && v->type == RC_JSON_STRING ? v->string : NULL;
}

int rc_json_number(const rc_json_t *object, const char *key, double *out)
{
    const rc_json_t *v = rc_json_get(object, key);

    if (!v || v->type != RC_JSON_NUMBER || !out) {
        return -1;
    }
    *out = v->number;
    return 0;
}
