#ifndef RC_JSON_H
#define RC_JSON_H

/* Minimal strict JSON reader (RFC 8259) for untrusted input (JWT claims). */

#include <stddef.h>

typedef enum rc_json_type {
    RC_JSON_NULL,
    RC_JSON_BOOL,
    RC_JSON_NUMBER,
    RC_JSON_STRING,
    RC_JSON_ARRAY,
    RC_JSON_OBJECT
} rc_json_type_t;

typedef struct rc_json {
    rc_json_type_t type;
    int boolean;
    double number;
    char *string;               /* STRING value (UTF-8, NUL-free) */
    char **keys;                /* OBJECT keys */
    struct rc_json **items;     /* ARRAY items / OBJECT values */
    size_t count;
} rc_json_t;

/* Returns NULL on syntax error, depth > 32 or embedded NUL characters. */
rc_json_t *rc_json_parse(const char *text, size_t len);
void rc_json_free(rc_json_t *value);
const rc_json_t *rc_json_get(const rc_json_t *object, const char *key);
const char *rc_json_string(const rc_json_t *object, const char *key);
/* 0 on success. */
int rc_json_number(const rc_json_t *object, const char *key, double *out);

#endif /* RC_JSON_H */
