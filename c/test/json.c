#include "json.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *p; const char *e; int err; } rd;

static void ws(rd *r) { while (r->p < r->e && (*r->p == ' ' || *r->p == '\n' || *r->p == '\t' || *r->p == '\r')) { r->p++; } }
static int val(rd *r, jv *out);

static int hex4(rd *r, unsigned *v)
{
    *v = 0;
    for (int i = 0; i < 4; i++)
    {
        if (r->p >= r->e) { return 0; }
        char c = *r->p++;
        *v <<= 4;
        if (c >= '0' && c <= '9') { *v |= (unsigned)(c - '0'); }
        else if (c >= 'a' && c <= 'f') { *v |= (unsigned)(c - 'a' + 10); }
        else if (c >= 'A' && c <= 'F') { *v |= (unsigned)(c - 'A' + 10); }
        else { return 0; }
    }
    return 1;
}

static void put_utf8(char *s, size_t *n, unsigned cp)
{
    if (cp < 0x80) { s[(*n)++] = (char)cp; }
    else if (cp < 0x800) { s[(*n)++] = (char)(0xC0 | (cp >> 6)); s[(*n)++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { s[(*n)++] = (char)(0xE0 | (cp >> 12)); s[(*n)++] = (char)(0x80 | ((cp >> 6) & 63)); s[(*n)++] = (char)(0x80 | (cp & 63)); }
    else { s[(*n)++] = (char)(0xF0 | (cp >> 18)); s[(*n)++] = (char)(0x80 | ((cp >> 12) & 63)); s[(*n)++] = (char)(0x80 | ((cp >> 6) & 63)); s[(*n)++] = (char)(0x80 | (cp & 63)); }
}

static int str(rd *r, char **s, size_t *n)
{
    if (r->p >= r->e || *r->p != '"') { return 0; }
    r->p++;
    char *o = malloc((size_t)(r->e - r->p) + 8);
    size_t k = 0;
    while (r->p < r->e && *r->p != '"')
    {
        unsigned char c = (unsigned char)*r->p++;
        if (c != '\\') { o[k++] = (char)c; continue; }
        if (r->p >= r->e) { return 0; }
        c = (unsigned char)*r->p++;
        switch (c)
        {
        case 'n': o[k++] = '\n'; break;
        case 'r': o[k++] = '\r'; break;
        case 't': o[k++] = '\t'; break;
        case 'b': o[k++] = '\b'; break;
        case 'f': o[k++] = '\f'; break;
        case '/': case '\\': case '"': o[k++] = (char)c; break;
        case 'u':
        {
            unsigned cp;
            if (!hex4(r, &cp)) { return 0; }
            if (cp >= 0xD800 && cp < 0xDC00)
            {
                unsigned lo;
                if (r->p + 2 > r->e || r->p[0] != '\\' || r->p[1] != 'u') { return 0; }
                r->p += 2;
                if (!hex4(r, &lo) || lo < 0xDC00 || lo > 0xDFFF) { return 0; }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            put_utf8(o, &k, cp);
            break;
        }
        default: return 0;
        }
    }
    if (r->p >= r->e) { return 0; }
    r->p++;
    o[k] = 0;
    *s = o; *n = k;
    return 1;
}

static int val(rd *r, jv *out)
{
    memset(out, 0, sizeof *out);
    ws(r);
    if (r->p >= r->e) { return 0; }
    char c = *r->p;
    if (c == '"') { out->t = J_STR; return str(r, &out->s, &out->n); }
    if (c == '{' || c == '[')
    {
        int obj = c == '{';
        out->t = obj ? J_OBJ : J_ARR;
        r->p++;
        size_t cap = 4;
        out->items = malloc(cap * sizeof(jv));
        out->keys = obj ? malloc(cap * sizeof(char *)) : NULL;
        ws(r);
        if (r->p < r->e && *r->p == (obj ? '}' : ']')) { r->p++; return 1; }
        for (;;)
        {
            if (out->cnt == cap)
            {
                cap *= 2;
                out->items = realloc(out->items, cap * sizeof(jv));
                if (obj) { out->keys = realloc(out->keys, cap * sizeof(char *)); }
            }
            if (obj)
            {
                ws(r);
                char *k; size_t kn;
                if (!str(r, &k, &kn)) { return 0; }
                out->keys[out->cnt] = k;
                ws(r);
                if (r->p >= r->e || *r->p++ != ':') { return 0; }
            }
            if (!val(r, &out->items[out->cnt])) { return 0; }
            out->cnt++;
            ws(r);
            if (r->p >= r->e) { return 0; }
            if (*r->p == ',') { r->p++; continue; }
            if (*r->p == (obj ? '}' : ']')) { r->p++; return 1; }
            return 0;
        }
    }
    if (!strncmp(r->p, "true", 4) && r->e - r->p >= 4) { out->t = J_BOOL; out->b = 1; r->p += 4; return 1; }
    if (!strncmp(r->p, "false", 5) && r->e - r->p >= 5) { out->t = J_BOOL; r->p += 5; return 1; }
    if (!strncmp(r->p, "null", 4) && r->e - r->p >= 4) { out->t = J_NULL; r->p += 4; return 1; }
    char *end;
    out->t = J_NUM;
    out->num = strtod(r->p, &end);
    if (end == r->p) { return 0; }
    r->p = end;
    return 1;
}

int json_parse(const char *text, size_t len, jv *out)
{
    rd r = { text, text + len, 0 };
    if (!val(&r, out)) { return 0; }
    ws(&r);
    return r.p == r.e;
}

const jv *jget(const jv *o, const char *key)
{
    if (!o || o->t != J_OBJ) { return NULL; }
    for (size_t i = 0; i < o->cnt; i++) { if (!strcmp(o->keys[i], key)) { return &o->items[i]; } }
    return NULL;
}
