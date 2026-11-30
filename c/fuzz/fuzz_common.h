/* fuzz_common.h -- shared by the libFuzzer targets. Hosted code. */
#ifndef FUZZ_COMMON_H
#define FUZZ_COMMON_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../monolink.h"

#define MUST(c) do { if (!(c)) { fprintf(stderr, "INVARIANT %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

/* A byte cursor over the fuzz input. */
typedef struct { const uint8_t *p; size_t n; } cur;
static inline uint8_t cu8(cur *c) { if (!c->n) { return 0; } c->n--; return *c->p++; }
static inline size_t ctake(cur *c, size_t k, const uint8_t **out) { if (k > c->n) { k = c->n; } *out = c->p; c->p += k; c->n -= k; return k; }

/* ---- an independent reference parser, written as plain string splitting ---- */
typedef struct { int ok; int utf8_only; size_t nf; size_t s[40], e[40]; } refp;

static int r_is(uint8_t c, const char *set) { for (; *set; set++) { if ((uint8_t)*set == c) { return 1; } } return 0; }
static int r_all(const uint8_t *p, size_t n, const char *set) { for (size_t i = 0; i < n; i++) { if (!r_is(p[i], set)) { return 0; } } return 1; }
#define LOW "abcdefghijklmnopqrstuvwxyz"
#define UP "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
#define DIG "0123456789"
static int r_addr(const uint8_t *p, size_t n)
{
    if (n < 1 || n > 63) { return 0; }
    size_t slash = n, dot = n;
    for (size_t i = 0; i < n; i++) { if (p[i] == '/') { slash = i; break; } }
    size_t from = 0;
    if (slash < n)
    {
        if (slash == 0 || !r_is(p[0], LOW DIG) || !r_all(p, slash, LOW DIG "_-")) { return 0; }
        from = slash + 1;
    }
    for (size_t i = from; i < n; i++) { if (p[i] == '.') { dot = i; break; } }
    if (dot < n)
    {
        size_t an = n - dot - 1;
        if (an == 0 || !r_is(p[dot + 1], LOW DIG) || !r_all(p + dot + 1, an, LOW DIG "_-")) { return 0; }
    }
    size_t nn = dot - from;
    if (nn < 1 || nn > 31 || !r_is(p[from], UP) || !r_all(p + from, nn, UP DIG "_")) { return 0; }
    return 1;
}
static int r_esc_ok(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        if (p[i] != '%') { continue; }
        if (n - i < 3) { return 0; }
        char a = (char)p[i + 1], b = (char)p[i + 2];
        if (a >= 'a' && a <= 'z') { a = (char)(a - 32); }
        if (b >= 'a' && b <= 'z') { b = (char)(b - 32); }
        if (!((a == '2' && b == '5') || (a == '3' && b == 'A'))) { return 0; }
        i += 2;
    }
    return 1;
}
/* strict UTF-8, by decoding: a code point in its shortest form, no surrogate, at most U+10FFFF */
static int r_utf8(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        uint32_t c = p[i], cp, need;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC0 && c < 0xE0) { need = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c < 0xF0) { need = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c < 0xF8) { need = 3; cp = c & 0x07; }
        else { return 0; }
        if (n - i <= need) { return 0; }
        for (uint32_t k = 1; k <= need; k++) { if ((p[i + k] & 0xC0) != 0x80) { return 0; } cp = (cp << 6) | (p[i + k] & 0x3F); }
        if (cp < (need == 1 ? 0x80u : need == 2 ? 0x800u : 0x10000u)) { return 0; }
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { return 0; }
        i += need + 1;
    }
    return 1;
}
static refp ref_parse(const uint8_t *p, size_t n, size_t maxf, int line)
{
    refp r; memset(&r, 0, sizeof r);
    if (maxf == 0 || maxf > 4096) { maxf = 4096; }
    if (n == 0 || n > maxf) { return r; }
    size_t st = 0;
    for (size_t i = 0; i <= n; i++)
    {
        if (i == n || p[i] == ':')
        {
            if (r.nf >= 22) { return r; }
            r.s[r.nf] = st; r.e[r.nf] = i; r.nf++; st = i + 1;
        }
    }
    if (r.nf < 6 || r.e[0] - r.s[0] != 1 || p[0] != '2') { return r; }
    size_t k;
    k = 1; if (r.e[k] - r.s[k] < 1 || r.e[k] - r.s[k] > 8 || !r_all(p + r.s[k], r.e[k] - r.s[k], LOW DIG)) { return r; }
    if (!r_addr(p + r.s[2], r.e[2] - r.s[2]) || !r_addr(p + r.s[3], r.e[3] - r.s[3])) { return r; }
    k = 4; if (r.e[k] - r.s[k] < 1 || r.e[k] - r.s[k] > 15 || !r_all(p + r.s[k], r.e[k] - r.s[k], UP)) { return r; }
    k = 5; if (r.e[k] - r.s[k] < 1 || r.e[k] - r.s[k] > 63 || !r_all(p + r.s[k], r.e[k] - r.s[k], UP LOW DIG "_.-")) { return r; }
    for (k = 6; k < r.nf; k++) { if (!r_esc_ok(p + r.s[k], r.e[k] - r.s[k])) { return r; } }
    if (line) { for (size_t i = 0; i < n; i++) { if (p[i] == '\n' || p[i] == '\r' || p[i] == 0) { return r; } } }
    for (k = 6; k < r.nf; k++) { if (!r_utf8(p + r.s[k], r.e[k] - r.s[k])) { r.utf8_only = 1; return r; } }
    r.ok = 1;
    return r;
}
#endif
