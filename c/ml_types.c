/* ml_types.c -- integers, time, durations, types, REG. monolink.h has the contract. */
#include "ml_int.h"

/* ------------------------------------------------------------------ */
/* Integers                                                            */
/* ------------------------------------------------------------------ */

ml_status ml_parse_i64(const uint8_t *s, size_t len, int64_t *out)
{
    if (!out) { return ML_E_NULL; }
    *out = 0;
    if (!s && len) { return ML_E_NULL; }
    size_t i = 0;
    bool neg = false;
    if (len > 0 && (s[0] == '+' || s[0] == '-'))
    {
        neg = (s[0] == '-');
        i = 1;
    }
    if (i >= len) { return ML_E_NUMBER; }
    const uint64_t limit = neg ? (uint64_t)1 << 63 : ((uint64_t)1 << 63) - 1u;
    uint64_t v = 0;
    for (; i < len; i++)
    {
        if (!ml_is_digit(s[i])) { return ML_E_NUMBER; }
        uint64_t d = (uint64_t)(s[i] - '0');
        if (v > (limit - d) / 10u) { return ML_E_NUMBER; }
        v = v * 10u + d;
    }
    if (neg) { *out = (v == ((uint64_t)1 << 63)) ? INT64_MIN : -(int64_t)v; }
    else { *out = (int64_t)v; }
    return ML_OK;
}

size_t ml_format_i64(int64_t v, uint8_t *out)
{
    uint8_t tmp[ML_I64_CHARS];
    size_t n = 0;
    bool neg = v < 0;
    uint64_t u = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    do { tmp[n++] = (uint8_t)('0' + (unsigned)(u % 10u)); u /= 10u; } while (u);
    size_t o = 0;
    if (neg) { out[o++] = '-'; }
    while (n) { out[o++] = tmp[--n]; }
    return o;
}

/* ------------------------------------------------------------------ */
/* time: RFC 3339, strict profile                                      */
/* ------------------------------------------------------------------ */

static int two(const uint8_t *p)
{
    if (!ml_is_digit(p[0]) || !ml_is_digit(p[1])) { return -1; }
    return (p[0] - '0') * 10 + (p[1] - '0');
}

static bool is_leap(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

static int days_in(int month, int year)
{
    static const int d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month == 2 && is_leap(year)) { return 29; }
    return d[month - 1];
}

ml_status ml_time_canon(const uint8_t *v, size_t n, uint8_t *out, size_t cap, size_t *out_len)
{
    if (n < 20u) { return ML_E_TYPE; }
    for (size_t k = 0; k < 4; k++) { if (!ml_is_digit(v[k])) { return ML_E_TYPE; } }
    int year = (v[0] - '0') * 1000 + (v[1] - '0') * 100 + (v[2] - '0') * 10 + (v[3] - '0');
    int month = two(v + 5), day = two(v + 8), hour = two(v + 11), min = two(v + 14), sec = two(v + 17);
    if (month < 1 || month > 12 || day < 1 || hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 ||
        sec > 59)
    { return ML_E_TYPE; }
    if (day > days_in(month, year)) { return ML_E_TYPE; }
    if (!(v[4] == '-' && v[7] == '-' && v[10] == 'T' && v[13] == ':' && v[16] == ':')) { return ML_E_TYPE; }

    size_t i = 19;
    if (v[i] == '.')
    {
        size_t j = i + 1u;
        while (j < n && ml_is_digit(v[j])) { j++; }
        if (j == i + 1u) { return ML_E_TYPE; } /* "." with no digit */
        i = j;
    }
    uint8_t sign = 'Z';
    int hh = 0, mm = 0;
    if (n - i == 1u && v[i] == 'Z') { /* UTC */ }
    else
    {
        if (n - i != 6u) { return ML_E_TYPE; }
        if (!((v[i] == '+' || v[i] == '-') && v[i + 3u] == ':')) { return ML_E_TYPE; }
        hh = two(v + i + 1u);
        mm = two(v + i + 4u);
        if (hh < 0 || hh > 23 || mm < 0 || mm > 59) { return ML_E_TYPE; }
        sign = (hh == 0 && mm == 0) ? (uint8_t)'Z' : v[i];
    }

    uint8_t t[25];
    size_t o = 0;
    t[o++] = (uint8_t)('0' + year / 1000);
    t[o++] = (uint8_t)('0' + year / 100 % 10);
    t[o++] = (uint8_t)('0' + year / 10 % 10);
    t[o++] = (uint8_t)('0' + year % 10);
    const int f[5] = { month, day, hour, min, sec };
    const uint8_t sepc[5] = { '-', '-', 'T', ':', ':' };
    for (size_t k = 0; k < 5; k++)
    {
        t[o++] = sepc[k];
        t[o++] = (uint8_t)('0' + f[k] / 10);
        t[o++] = (uint8_t)('0' + f[k] % 10);
    }
    if (sign == 'Z') { t[o++] = 'Z'; }
    else
    {
        t[o++] = sign;
        t[o++] = (uint8_t)('0' + hh / 10);
        t[o++] = (uint8_t)('0' + hh % 10);
        t[o++] = ':';
        t[o++] = (uint8_t)('0' + mm / 10);
        t[o++] = (uint8_t)('0' + mm % 10);
    }
    if (cap < o) { return ML_E_SPACE; }
    if (!out && o) { return ML_E_NULL; }
    ml_copy(out, t, o);
    if (o < cap) { out[o] = 0; }
    if (out_len) { *out_len = o; }
    return ML_OK;
}

/* ------------------------------------------------------------------ */
/* dur: Go's ParseDuration and Duration.String                         */
/* ------------------------------------------------------------------ */

#define TWO63 ((uint64_t)1 << 63)

/* The unit at v[0..n) in ns, or 0. "us", "µs" (C2 B5), "μs" (CE BC), ns, ms, s, m, h. */
static uint64_t dur_unit(const uint8_t *u, size_t n)
{
    if (n == 1u)
    {
        if (u[0] == 's') { return (uint64_t)1000000000u; }
        if (u[0] == 'm') { return (uint64_t)60u * 1000000000u; }
        if (u[0] == 'h') { return (uint64_t)3600u * 1000000000u; }
    }
    else if (n == 2u)
    {
        if (u[1] == 's')
        {
            if (u[0] == 'n') { return 1u; }
            if (u[0] == 'u') { return 1000u; }
            if (u[0] == 'm') { return 1000000u; }
        }
    }
    else if (n == 3u && u[2] == 's')
    {
        if ((u[0] == 0xC2 && u[1] == 0xB5) || (u[0] == 0xCE && u[1] == 0xBC)) { return 1000u; }
    }
    return 0;
}

/* Go's Duration.String: the magnitude u and sign, into the tail of buf[32]; returns start. */
static size_t fmt_frac(uint8_t *buf, size_t w, uint64_t *vp, int prec)
{
    uint64_t v = *vp;
    bool print = false;
    for (int i = 0; i < prec; i++)
    {
        unsigned digit = (unsigned)(v % 10u);
        print = print || digit != 0u;
        if (print) { buf[--w] = (uint8_t)('0' + digit); }
        v /= 10u;
    }
    if (print) { buf[--w] = '.'; }
    *vp = v;
    return w;
}

static size_t fmt_uint(uint8_t *buf, size_t w, uint64_t v)
{
    if (v == 0) { buf[--w] = '0'; }
    else { while (v > 0) { buf[--w] = (uint8_t)('0' + (unsigned)(v % 10u)); v /= 10u; } }
    return w;
}

static size_t dur_format(uint8_t *buf /* 32 */, uint64_t u, bool neg)
{
    size_t w = 32;
    if (u < 1000000000u)
    {
        int prec;
        buf[--w] = 's';
        --w;
        if (u == 0) { buf[w] = '0'; return w; }
        else if (u < 1000u) { prec = 0; buf[w] = 'n'; }
        else if (u < 1000000u)
        {
            prec = 3;
            --w; /* "µ" is two bytes */
            buf[w] = 0xC2;
            buf[w + 1u] = 0xB5;
        }
        else { prec = 6; buf[w] = 'm'; }
        w = fmt_frac(buf, w, &u, prec);
        w = fmt_uint(buf, w, u);
    }
    else
    {
        buf[--w] = 's';
        w = fmt_frac(buf, w, &u, 9);
        w = fmt_uint(buf, w, u % 60u);
        u /= 60u;
        if (u > 0)
        {
            buf[--w] = 'm';
            w = fmt_uint(buf, w, u % 60u);
            u /= 60u;
            if (u > 0)
            {
                buf[--w] = 'h';
                w = fmt_uint(buf, w, u);
            }
        }
    }
    if (neg) { buf[--w] = '-'; }
    return w;
}

ml_status ml_dur_canon(const uint8_t *v, size_t n, uint8_t *out, size_t cap, size_t *out_len)
{
    size_t i = 0;
    bool neg = false;
    uint64_t d = 0;
    if (n > 0 && (v[0] == '-' || v[0] == '+'))
    {
        neg = (v[0] == '-');
        i = 1;
    }
    if (n - i == 0u) { return ML_E_TYPE; }
    if (!(n - i == 1u && v[i] == '0'))
    {
        while (i < n)
        {
            uint64_t whole = 0, frac = 0;
            double scale = 1.0;
            if (!(v[i] == '.' || ml_is_digit(v[i]))) { return ML_E_TYPE; }
            size_t pstart = i;
            while (i < n && ml_is_digit(v[i]))
            {
                if (whole > TWO63 / 10u) { return ML_E_TYPE; }
                whole = whole * 10u + (uint64_t)(v[i] - '0');
                if (whole > TWO63) { return ML_E_TYPE; }
                i++;
            }
            bool pre = i != pstart;
            bool post = false;
            if (i < n && v[i] == '.')
            {
                i++;
                size_t fs = i;
                bool overflow = false;
                while (i < n && ml_is_digit(v[i]))
                {
                    if (!overflow)
                    {
                        if (frac > (TWO63 - 1u) / 10u) { overflow = true; }
                        else
                        {
                            uint64_t y = frac * 10u + (uint64_t)(v[i] - '0');
                            if (y > TWO63) { overflow = true; }
                            else { frac = y; scale *= 10.0; }
                        }
                    }
                    i++;
                }
                post = i != fs;
            }
            if (!pre && !post) { return ML_E_TYPE; }
            size_t us = i;
            while (i < n && !(v[i] == '.' || ml_is_digit(v[i]))) { i++; }
            if (i == us) { return ML_E_TYPE; }
            uint64_t unit = dur_unit(v + us, i - us);
            if (unit == 0) { return ML_E_TYPE; }
            if (whole > TWO63 / unit) { return ML_E_TYPE; }
            whole *= unit;
            if (frac > 0)
            {
                /* f/scale < 1, so the product is below unit <= 3.6e12: it fits. */
                double add = (double)frac * ((double)unit / scale);
                if (!(add >= 0.0 && add < 9.0e18)) { return ML_E_TYPE; }
                whole += (uint64_t)add;
                if (whole > TWO63) { return ML_E_TYPE; }
            }
            /* Go adds first and compares after, which wraps at 2^64 (see conformance). */
            if (whole > TWO63 - d) { return ML_E_TYPE; }
            d += whole;
        }
        if (!neg && d > TWO63 - 1u) { return ML_E_TYPE; }
    }
    uint8_t buf[32];
    size_t w = dur_format(buf, d, neg && d != 0);
    size_t len = 32u - w;
    if (cap < len) { return ML_E_SPACE; }
    if (!out) { return ML_E_NULL; }
    ml_copy(out, buf + w, len);
    if (len < cap) { out[len] = 0; }
    if (out_len) { *out_len = len; }
    return ML_OK;
}

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

static bool lit_eq(const uint8_t *p, size_t n, const char *s)
{
    size_t k = 0;
    while (s[k]) { k++; }
    return ml_eq(p, n, (const uint8_t *)s, k);
}

/* The enum's non-empty parts must each be well-formed record text. */
static ml_status enum_values_ok(const uint8_t *p, size_t n)
{
    size_t start = 0;
    for (size_t i = 0; i <= n; i++)
    {
        if (i == n || p[i] == '|')
        {
            if (i == start) { return ML_E_PARAMS; } /* an empty value */
            if (ml_record_unescaped_len(p + start, i - start, NULL) != ML_OK) { return ML_E_PARAMS; }
            start = i + 1u;
        }
    }
    return ML_OK;
}

ml_status ml_type_parse(const uint8_t *kind, size_t klen, const uint8_t *params, size_t plen,
                        ml_type *out)
{
    if (!out) { return ML_E_NULL; }
    ml_zero(out, sizeof *out);
    if ((!kind && klen) || (!params && plen)) { return ML_E_NULL; }

    uint32_t k;
    if (lit_eq(kind, klen, "none")) { k = ML_K_NONE; }
    else if (lit_eq(kind, klen, "bool")) { k = ML_K_BOOL; }
    else if (lit_eq(kind, klen, "int")) { k = ML_K_INT; }
    else if (lit_eq(kind, klen, "str")) { k = ML_K_STR; }
    else if (lit_eq(kind, klen, "enum")) { k = ML_K_ENUM; }
    else if (lit_eq(kind, klen, "time")) { k = ML_K_TIME; }
    else if (lit_eq(kind, klen, "dur")) { k = ML_K_DUR; }
    else if (lit_eq(kind, klen, "blob")) { k = ML_K_BLOB; }
    else { return ML_E_PARAMS; }

    ml_type t;
    ml_zero(&t, sizeof t);
    t.kind = k;
    switch (k)
    {
    case ML_K_INT:
    {
        size_t bar = plen;
        for (size_t i = 0; i < plen; i++)
        {
            if (params[i] == '|') { if (bar != plen) { return ML_E_PARAMS; } bar = i; }
            if (params[i] == '%') { return ML_E_PARAMS; } /* an escape cannot spell a digit */
        }
        if (bar == plen) { return ML_E_PARAMS; }
        if (ml_parse_i64(params, bar, &t.min) != ML_OK ||
            ml_parse_i64(params + bar + 1u, plen - bar - 1u, &t.max) != ML_OK || t.min > t.max)
        { return ML_E_PARAMS; }
        break;
    }
    case ML_K_ENUM:
    {
        ml_status s = enum_values_ok(params, plen);
        if (s != ML_OK) { return s; }
        t.values.p = params;
        t.values.n = plen;
        break;
    }
    case ML_K_STR:
        if (plen > 0)
        {
            int64_t m;
            if (ml_parse_i64(params, plen, &m) != ML_OK || m < 0) { return ML_E_PARAMS; }
            t.max_len = (m > (int64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)m;
        }
        break;
    default:
        if (plen != 0) { return ML_E_PARAMS; }
        break;
    }
    ml_copy((uint8_t *)out, (const uint8_t *)&t, sizeof t); /* not `*out = t`: a compiler may call memcpy */
    return ML_OK;
}

static bool is_blob(const uint8_t *v, size_t n)
{
    static const uint8_t pre[7] = { 's', 'h', 'a', '2', '5', '6', '.' };
    if (n != 7u + 64u) { return false; }
    for (size_t i = 0; i < 7; i++) { if (v[i] != pre[i]) { return false; } }
    for (size_t i = 7; i < n; i++)
    {
        if (!(ml_is_digit(v[i]) || (v[i] >= 'a' && v[i] <= 'f'))) { return false; }
    }
    return true;
}

static uint8_t fold(uint8_t c) { return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32u) : c; }

/* Is the decoded form of record part p equal to v, ignoring ASCII case? */
static bool part_eq_fold(const uint8_t *p, size_t pn, const uint8_t *v, size_t vn)
{
    size_t i = 0, k = 0;
    while (i < pn)
    {
        uint8_t c = p[i];
        if (c == '%')
        {
            if (pn - i < 3u) { return false; }
            c = (uint8_t)((unsigned)ml_hexval(p[i + 1u]) * 16u + (unsigned)ml_hexval(p[i + 2u]));
            i += 3u;
        }
        else { i++; }
        if (k >= vn || fold(c) != fold(v[k])) { return false; }
        k++;
    }
    return k == vn;
}

static ml_status emit(uint8_t *out, size_t cap, size_t *out_len, const uint8_t *s, size_t n)
{
    if (cap < n) { return ML_E_SPACE; }
    if (!out && n) { return ML_E_NULL; }
    if (n) { ml_copy(out, s, n); }
    if (n < cap) { out[n] = 0; }
    if (out_len) { *out_len = n; }
    return ML_OK;
}

ml_status ml_type_check(const ml_type *t, const uint8_t *v, size_t vlen, uint8_t *out, size_t cap,
                        size_t *out_len)
{
    if (!t) { return ML_E_NULL; }
    if ((!v && vlen) || (!out && cap)) { return ML_E_NULL; }
    if (ml_overlap(out, cap, v, vlen)) { return ML_E_OVERLAP; }
    switch (t->kind)
    {
    case ML_K_NONE:
        if (vlen != 0) { return ML_E_TYPE; }
        return emit(out, cap, out_len, v, 0);
    case ML_K_BOOL:
    {
        if (vlen == 2u && ml_upper(v[0]) == 'O' && ml_upper(v[1]) == 'N')
        { return emit(out, cap, out_len, (const uint8_t *)"ON", 2); }
        if (vlen == 3u && ml_upper(v[0]) == 'O' && ml_upper(v[1]) == 'F' && ml_upper(v[2]) == 'F')
        { return emit(out, cap, out_len, (const uint8_t *)"OFF", 3); }
        return ML_E_TYPE;
    }
    case ML_K_INT:
    {
        int64_t n;
        if (ml_parse_i64(v, vlen, &n) != ML_OK || n < t->min || n > t->max) { return ML_E_TYPE; }
        uint8_t tmp[ML_I64_CHARS];
        size_t l = ml_format_i64(n, tmp);
        return emit(out, cap, out_len, tmp, l);
    }
    case ML_K_STR:
        if (t->max_len > 0 && vlen > t->max_len) { return ML_E_TYPE; }
        for (size_t i = 0; i < vlen; i++) { if (v[i] < 0x20u || v[i] == 0x7Fu) { return ML_E_TYPE; } }
        return emit(out, cap, out_len, v, vlen);
    case ML_K_ENUM:
    {
        const uint8_t *p = t->values.p;
        size_t pn = t->values.n;
        if (!p && pn) { return ML_E_NULL; }
        size_t start = 0;
        for (size_t i = 0; i <= pn; i++)
        {
            if (i == pn || p[i] == '|')
            {
                if (i > start && part_eq_fold(p + start, i - start, v, vlen))
                {
                    size_t w = 0;
                    if (cap < vlen) { return ML_E_SPACE; }
                    ml_status s = ml_record_unescape(out, cap, p + start, i - start, &w);
                    if (s != ML_OK) { return s; }
                    if (out_len) { *out_len = w; }
                    return ML_OK;
                }
                start = i + 1u;
            }
        }
        return ML_E_TYPE;
    }
    case ML_K_TIME: return ml_time_canon(v, vlen, out, cap, out_len);
    case ML_K_DUR: return ml_dur_canon(v, vlen, out, cap, out_len);
    case ML_K_BLOB:
        if (!is_blob(v, vlen)) { return ML_E_TYPE; }
        return emit(out, cap, out_len, v, vlen);
    default: return ML_E_BADARG;
    }
}

/* ------------------------------------------------------------------ */
/* REG                                                                 */
/* ------------------------------------------------------------------ */

static bool printable(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) { if (p[i] < 0x20u || p[i] == 0x7Fu) { return false; } }
    return true;
}

static bool valid_product(const uint8_t *p, size_t n)
{
    if (n < 1u || n > ML_MAX_NODE || !ml_is_alnum_lower(p[0])) { return false; }
    for (size_t i = 1; i < n; i++)
    {
        if (!(ml_is_alnum_lower(p[i]) || p[i] == '_' || p[i] == '.' || p[i] == '-')) { return false; }
    }
    return true;
}

ml_status ml_reg_parse(const uint8_t *buf, const ml_frame *f, uint8_t *scratch, size_t scratch_cap,
                       ml_reg *out)
{
    if (!out) { return ML_E_NULL; }
    ml_zero(out, sizeof *out);
    if (!buf || !f || (!scratch && scratch_cap)) { return ML_E_NULL; }
    if (!ml_span_ok(f->verb, f->len) || !ml_span_ok(f->noun, f->len) || f->argc > ML_MAX_ARGS)
    { return ML_E_BADARG; }
    if (!ml_eq(buf + f->verb.off, f->verb.len, (const uint8_t *)"REG", 3)) { return ML_VERB; }

    const uint8_t *noun = buf + f->noun.off;
    size_t nl = f->noun.len;
    uint32_t want, which;
    if (lit_eq(noun, nl, "NODE")) { which = ML_REG_NODE; want = 4; }
    else if (lit_eq(noun, nl, "PROP")) { which = ML_REG_PROP; want = 5; }
    else if (lit_eq(noun, nl, "ACT")) { which = ML_REG_ACT; want = 4; }
    else { return ML_NOUN; }
    if (f->argc != want) { return ML_ARGC; }

    /* Decode every argument into scratch, each followed by a NUL. */
    ml_span dec[5];
    ml_zero(dec, sizeof dec);
    size_t o = 0;
    for (uint32_t i = 0; i < want; i++)
    {
        if (!ml_span_ok(f->args[i], f->len)) { return ML_E_BADARG; }
        size_t w = 0;
        if (o > scratch_cap) { return ML_E_SPACE; }
        ml_status s = ml_unescape(scratch + o, scratch_cap - o, buf + f->args[i].off, f->args[i].len, &w);
        if (s == ML_E_ESCAPE) { return ML_ARG; }
        if (s != ML_OK) { return s; }
        if (o > UINT32_MAX - w) { return ML_E_SPACE; }
        dec[i].off = (uint32_t)o;
        dec[i].len = (uint32_t)w;
        o += w;
        if (o >= scratch_cap) { return ML_E_SPACE; } /* room for the NUL that ml_unescape did not write */
        scratch[o] = 0;
        o++;
    }
#define ARG(i) (scratch + dec[i].off)
#define ARGN(i) ((size_t)dec[i].len)

    ml_reg r;
    ml_zero(&r, sizeof r);
    r.reg = which;
    if (which == ML_REG_NODE)
    {
        if (ARGN(0) != 1u || ARG(0)[0] < '0' || ARG(0)[0] > '3') { return ML_ARG; }
        r.class_id = (uint32_t)(ARG(0)[0] - '0');
        if (!valid_product(ARG(1), ARGN(1))) { return ML_ARG; }
        if (ARGN(2) < 1u || ARGN(2) > 32u || !printable(ARG(2), ARGN(2))) { return ML_ARG; }
        /* plain decimal: 2..4 digits, no sign, no leading zero */
        if (ARGN(3) < 2u || ARGN(3) > 4u || ARG(3)[0] == '0') { return ML_ARG; }
        uint32_t mf = 0;
        for (size_t i = 0; i < ARGN(3); i++)
        {
            if (!ml_is_digit(ARG(3)[i])) { return ML_ARG; }
            mf = mf * 10u + (uint32_t)(ARG(3)[i] - '0');
        }
        if (mf < ML_MIN_FRAME_DECL || mf > ML_MAX_FRAME) { return ML_ARG; }
        if (r.class_id == 0u && mf > ML_MAX_FRAME_LEAF) { return ML_ARG; }
        r.max_frame = mf;
        r.product = dec[1];
        r.version = dec[2];
    }
    else
    {
        /* PROP: name kind params access desc;  ACT: name kind params desc */
        if (!ml_valid_noun(ARG(0), ARGN(0))) { return ML_ARG; }
        ml_type ty;
        if (ml_type_parse(ARG(1), ARGN(1), ARG(2), ARGN(2), &ty) != ML_OK) { return ML_ARG; }
        r.name = dec[0];
        ml_copy((uint8_t *)&r.type, (const uint8_t *)&ty, sizeof ty);
        if (which == ML_REG_PROP)
        {
            if (ty.kind == ML_K_NONE) { return ML_ARG; }
            const uint8_t *a = ARG(3);
            size_t an = ARGN(3);
            if (!(lit_eq(a, an, "r") || lit_eq(a, an, "rw") || lit_eq(a, an, "rc") || lit_eq(a, an, "rwc")))
            { return ML_ARG; }
            r.writable = (an >= 2u && a[1] == 'w') ? 1u : 0u;
            r.confirm = (a[an - 1u] == 'c') ? 1u : 0u;
            r.desc = dec[4];
        }
        else { r.desc = dec[3]; }
    }
#undef ARG
#undef ARGN
    ml_copy((uint8_t *)out, (const uint8_t *)&r, sizeof r);
    return ML_OK;
}
