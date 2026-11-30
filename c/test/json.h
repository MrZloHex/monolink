#ifndef JSON_H
#define JSON_H
#include <stddef.h>
/* A small JSON reader for the conformance table. Strings may hold any byte,
 * including NUL (from \u0000); lengths are explicit. Memory is never freed:
 * a test process is short. */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;
typedef struct jv {
    jtype t;
    int b;
    double num;
    char *s; size_t n;           /* string */
    struct jv *items; size_t cnt; /* array elements / object values */
    char **keys;                  /* object keys (NUL terminated) */
} jv;
int  json_parse(const char *text, size_t len, jv *out);
const jv *jget(const jv *o, const char *key);
#endif
