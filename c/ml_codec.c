/* ml_codec.c -- status, escaping, addresses, frames. monolink.h has the contract. */
#include "ml_int.h"

/* ------------------------------------------------------------------ */
/* Status                                                              */
/* ------------------------------------------------------------------ */

static const char *const wire_nouns[12] = {
    "OK", "VERB", "NOUN", "ARGC", "ARG", "NAC", "STATE", "BUSY", "TIMEOUT", "DENIED", "MEM",
    "INTERNAL"
};

const char *ml_code_noun(ml_status s)
{
    if ((int)s >= 1 && (int)s <= 11) { return wire_nouns[(int)s]; }
    return NULL;
}

bool ml_code_known(const uint8_t *noun, size_t len)
{
    if (!noun && len) { return false; }
    for (int i = 1; i <= 11; i++)
    {
        const char *w = wire_nouns[i];
        size_t n = 0;
        while (w[n]) { n++; }
        if (len == n)
        {
            size_t k = 0;
            while (k < n && noun[k] == (uint8_t)w[k]) { k++; }
            if (k == n) { return true; }
        }
    }
    return false;
}

const char *ml_status_name(ml_status s)
{
    if ((int)s >= 0 && (int)s <= 11)
    {
        return (s == ML_OK) ? "OK" : wire_nouns[(int)s];
    }
    switch (s)
    {
    case ML_E_NULL: return "E_NULL";
    case ML_E_BADARG: return "E_BADARG";
    case ML_E_SPACE: return "E_SPACE";
    case ML_E_OVERLAP: return "E_OVERLAP";
    case ML_E_EMPTY: return "E_EMPTY";
    case ML_E_VERSION: return "E_VERSION";
    case ML_E_SHORT: return "E_SHORT";
    case ML_E_TOO_LONG: return "E_TOO_LONG";
    case ML_E_ID: return "E_ID";
    case ML_E_ADDRESS: return "E_ADDRESS";
    case ML_E_VERB_SYNTAX: return "E_VERB_SYNTAX";
    case ML_E_NOUN_SYNTAX: return "E_NOUN_SYNTAX";
    case ML_E_ARGS: return "E_ARGS";
    case ML_E_ESCAPE: return "E_ESCAPE";
    case ML_E_CTRL: return "E_CTRL";
    case ML_E_NUMBER: return "E_NUMBER";
    case ML_E_TYPE: return "E_TYPE";
    case ML_E_PARAMS: return "E_PARAMS";
    case ML_E_STREAM: return "E_STREAM";
    case ML_E_DUP: return "E_DUP";
    case ML_E_FULL: return "E_FULL";
    case ML_E_NOTFOUND: return "E_NOTFOUND";
    case ML_E_UTF8: return "E_UTF8";
    default: return "?";
    }
}

/*
 * Status -> the ERR code to answer with.
 *   caller faults (NULL, BADARG, OVERLAP)        INTERNAL: our fault, not the request's
 *   SPACE                                        MEM
 *   EMPTY, VERSION                               VERB   (unanswerable: no id; for logs)
 *   SHORT, TOO_LONG, ID, ADDRESS, ESCAPE, CTRL, UTF8,
 *     NUMBER, TYPE, PARAMS, STREAM               ARG
 *   VERB_SYNTAX                                  VERB
 *   NOUN_SYNTAX                                  NOUN
 *   ARGS                                         ARGC
 *   DUP, FULL                                    BUSY
 *   NOTFOUND                                     NAC
 */
ml_status ml_wire_code(ml_status s)
{
    if (s == ML_OK) { return ML_OK; }
    if ((int)s >= 1 && (int)s <= 11) { return s; }
    switch (s)
    {
    case ML_E_NULL:
    case ML_E_BADARG:
    case ML_E_OVERLAP: return ML_INTERNAL;
    case ML_E_SPACE: return ML_MEM;
    case ML_E_EMPTY:
    case ML_E_VERSION:
    case ML_E_VERB_SYNTAX: return ML_VERB;
    case ML_E_NOUN_SYNTAX: return ML_NOUN;
    case ML_E_ARGS: return ML_ARGC;
    case ML_E_DUP:
    case ML_E_FULL: return ML_BUSY;
    case ML_E_NOTFOUND: return ML_NAC;
    case ML_E_SHORT:
    case ML_E_TOO_LONG:
    case ML_E_ID:
    case ML_E_ADDRESS:
    case ML_E_ESCAPE:
    case ML_E_CTRL:
    case ML_E_UTF8:
    case ML_E_NUMBER:
    case ML_E_TYPE:
    case ML_E_PARAMS:
    case ML_E_STREAM: return ML_ARG;
    default: return ML_INTERNAL;
    }
}

/* ------------------------------------------------------------------ */
/* UTF-8 (RFC 3629, strict)                                            */
/* ------------------------------------------------------------------ */

bool ml_utf8_valid(const uint8_t *s, size_t len)
{
    if (!s) { return len == 0; }
    size_t i = 0;
    while (i < len)
    {
        uint8_t c = s[i];
        if (c < 0x80u) { i++; continue; }
        size_t n;     /* continuation bytes that follow */
        uint8_t lo = 0x80u, hi = 0xBFu; /* the range of the first of them */
        if (c >= 0xC2u && c <= 0xDFu) { n = 1; }
        else if (c == 0xE0u) { n = 2; lo = 0xA0u; }          /* no overlong */
        else if (c == 0xEDu) { n = 2; hi = 0x9Fu; }          /* no surrogate */
        else if (c >= 0xE1u && c <= 0xEFu) { n = 2; }
        else if (c == 0xF0u) { n = 3; lo = 0x90u; }          /* no overlong */
        else if (c == 0xF4u) { n = 3; hi = 0x8Fu; }          /* nothing above U+10FFFF */
        else if (c >= 0xF1u && c <= 0xF3u) { n = 3; }
        else { return false; }                               /* 80..C1, F5..FF */
        if (len - i - 1u < n) { return false; }
        if (s[i + 1u] < lo || s[i + 1u] > hi) { return false; }
        for (size_t k = 2; k <= n; k++)
        {
            if (s[i + k] < 0x80u || s[i + k] > 0xBFu) { return false; }
        }
        i += n + 1u;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Field and record layers                                             */
/* ------------------------------------------------------------------ */

static size_t escape_len_as(const uint8_t *src, size_t len, uint8_t special)
{
    size_t n = 0;
    if (!src) { return 0; }
    for (size_t i = 0; i < len; i++)
    {
        size_t add = (src[i] == '%' || src[i] == special) ? 3u : 1u;
        if (n > SIZE_MAX - add) { return SIZE_MAX; }
        n += add;
    }
    return n;
}

size_t ml_escape_len(const uint8_t *src, size_t len) { return escape_len_as(src, len, ML_LAYER_FIELD); }
size_t ml_record_escape_len(const uint8_t *src, size_t len) { return escape_len_as(src, len, ML_LAYER_RECORD); }

static ml_status escape_as(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, uint8_t special,
                           size_t *out_len)
{
    if ((!src && len) || (!dst && cap)) { return ML_E_NULL; }
    if (ml_overlap(dst, cap, src, len)) { return ML_E_OVERLAP; }
    size_t o = 0;
    for (size_t i = 0; i < len; i++)
    {
        uint8_t c = src[i];
        if (c == '%' || c == special)
        {
            if (cap - o < 3u) { return ML_E_SPACE; } /* o <= cap always */
            dst[o++] = '%';
            if (c == '%') { dst[o++] = '2'; dst[o++] = '5'; }
            else if (c == ':') { dst[o++] = '3'; dst[o++] = 'A'; }
            else { dst[o++] = '7'; dst[o++] = 'C'; }
        }
        else
        {
            if (cap - o < 1u) { return ML_E_SPACE; }
            dst[o++] = c;
        }
    }
    if (o < cap) { dst[o] = 0; }
    if (out_len) { *out_len = o; }
    return ML_OK;
}

/* The decoded length, or ML_E_ESCAPE. Only %25 and the layer's code are known. */
static ml_status unescape_scan(const uint8_t *src, size_t len, uint8_t special, size_t *out_len)
{
    size_t o = 0;
    size_t i = 0;
    if (!src && len) { return ML_E_NULL; }
    while (i < len)
    {
        if (src[i] != '%') { i++; o++; continue; }
        if (len - i < 3u) { return ML_E_ESCAPE; }
        int hi = ml_hexval(src[i + 1u]);
        int lo = ml_hexval(src[i + 2u]);
        if (hi < 0 || lo < 0) { return ML_E_ESCAPE; }
        unsigned v = (unsigned)hi * 16u + (unsigned)lo;
        if (v != '%' && v != special) { return ML_E_ESCAPE; }
        i += 3u;
        o++;
    }
    if (out_len) { *out_len = o; }
    return ML_OK;
}

static ml_status unescape_as(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, uint8_t special,
                             size_t *out_len)
{
    if ((!src && len) || (!dst && cap)) { return ML_E_NULL; }
    if (dst != src && ml_overlap(dst, cap, src, len)) { return ML_E_OVERLAP; }
    /* Validate first, so a bad escape leaves the (possibly in-place) input
     * untouched, and so the length is known before anything is written. */
    size_t need = 0;
    ml_status s = unescape_scan(src, len, special, &need);
    if (s != ML_OK) { return s; }
    if (need > cap) { return ML_E_SPACE; }
    size_t o = 0;
    size_t i = 0;
    while (i < len)
    {
        uint8_t c = src[i];
        if (c == '%')
        {
            unsigned v = (unsigned)ml_hexval(src[i + 1u]) * 16u + (unsigned)ml_hexval(src[i + 2u]);
            c = (uint8_t)v;
            i += 3u;
        }
        else { i++; }
        dst[o++] = c; /* o <= i: in place never overtakes the reader */
    }
    if (o < cap) { dst[o] = 0; }
    if (out_len) { *out_len = o; }
    return ML_OK;
}

ml_status ml_escape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len)
{ return escape_as(dst, cap, src, len, ML_LAYER_FIELD, out_len); }
ml_status ml_record_escape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len)
{ return escape_as(dst, cap, src, len, ML_LAYER_RECORD, out_len); }
ml_status ml_unescape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len)
{ return unescape_as(dst, cap, src, len, ML_LAYER_FIELD, out_len); }
ml_status ml_record_unescape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len)
{ return unescape_as(dst, cap, src, len, ML_LAYER_RECORD, out_len); }
ml_status ml_unescaped_len(const uint8_t *src, size_t len, size_t *out_len)
{ return unescape_scan(src, len, ML_LAYER_FIELD, out_len); }
ml_status ml_record_unescaped_len(const uint8_t *src, size_t len, size_t *out_len)
{ return unescape_scan(src, len, ML_LAYER_RECORD, out_len); }

ml_status ml_record_split(const uint8_t *joined, size_t len, ml_span *parts, size_t cap, size_t *nparts)
{
    if ((!joined && len) || (!parts && cap)) { return ML_E_NULL; }
    if (len > UINT32_MAX) { return ML_E_TOO_LONG; }
    size_t n = 0, start = 0;
    for (size_t i = 0; i <= len; i++)
    {
        if (i == len || joined[i] == '|')
        {
            ml_status s = unescape_scan(joined + start, i - start, ML_LAYER_RECORD, NULL);
            if (s != ML_OK) { return s; }
            if (n >= cap) { return ML_E_SPACE; }
            parts[n].off = (uint32_t)start;
            parts[n].len = (uint32_t)(i - start);
            n++;
            start = i + 1u;
        }
    }
    if (nparts) { *nparts = n; }
    return ML_OK;
}

ml_status ml_record_join(uint8_t *dst, size_t cap, const ml_str *parts, size_t nparts, size_t *out_len)
{
    if ((!parts && nparts) || (!dst && cap)) { return ML_E_NULL; }
    size_t o = 0;
    for (size_t k = 0; k < nparts; k++)
    {
        if (k)
        {
            if (cap - o < 1u) { return ML_E_SPACE; }
            dst[o++] = '|';
        }
        size_t w = 0;
        ml_status s = escape_as(dst ? dst + o : NULL, cap - o, parts[k].p, parts[k].n, ML_LAYER_RECORD, &w);
        if (s != ML_OK) { return s; }
        o += w;
    }
    if (o < cap) { dst[o] = 0; }
    if (out_len) { *out_len = o; }
    return ML_OK;
}

/* ------------------------------------------------------------------ */
/* Grammar                                                             */
/* ------------------------------------------------------------------ */

/* bubbles and actors: [a-z0-9][a-z0-9_-]* */
static bool valid_name(const uint8_t *s, size_t len)
{
    if (len == 0 || !ml_is_alnum_lower(s[0])) { return false; }
    for (size_t i = 1; i < len; i++)
    {
        if (!(ml_is_alnum_lower(s[i]) || s[i] == '_' || s[i] == '-')) { return false; }
    }
    return true;
}

/* nodes: [A-Z][A-Z0-9_]*, at most 31 */
static bool valid_node(const uint8_t *s, size_t len)
{
    if (len == 0 || len > ML_MAX_NODE || !ml_is_upper(s[0])) { return false; }
    for (size_t i = 1; i < len; i++)
    {
        if (!(ml_is_upper(s[i]) || ml_is_digit(s[i]) || s[i] == '_')) { return false; }
    }
    return true;
}

ml_status ml_address_parse(const uint8_t *s, size_t len, ml_address *out)
{
    ml_address a;
    ml_zero(&a, sizeof a);
    if (out) { ml_zero(out, sizeof *out); }
    if (!s && len) { return ML_E_NULL; }
    if (len == 0 || len > ML_MAX_ADDRESS) { return ML_E_ADDRESS; }

    size_t start = 0;
    for (size_t i = 0; i < len; i++)
    {
        if (s[i] == '/')
        {
            if (!valid_name(s, i)) { return ML_E_ADDRESS; }
            a.bubble.off = 0;
            a.bubble.len = (uint32_t)i;
            start = i + 1u;
            break;
        }
    }
    size_t nend = len;
    for (size_t i = start; i < len; i++)
    {
        if (s[i] == '.')
        {
            if (!valid_name(s + i + 1u, len - i - 1u)) { return ML_E_ADDRESS; }
            a.actor.off = (uint32_t)(i + 1u);
            a.actor.len = (uint32_t)(len - i - 1u);
            nend = i;
            break;
        }
    }
    if (!valid_node(s + start, nend - start)) { return ML_E_ADDRESS; }
    a.node.off = (uint32_t)start;
    a.node.len = (uint32_t)(nend - start);
    if (out) { *out = a; }
    return ML_OK;
}

bool ml_address_is_all(const uint8_t *s, size_t len)
{
    return s && len == 3u && s[0] == 'A' && s[1] == 'L' && s[2] == 'L';
}

bool ml_valid_id(const uint8_t *s, size_t len)
{
    if (!s || len < 1u || len > ML_MAX_ID) { return false; }
    for (size_t i = 0; i < len; i++) { if (!ml_is_alnum_lower(s[i])) { return false; } }
    return true;
}

bool ml_valid_verb(const uint8_t *s, size_t len)
{
    if (!s || len < 1u || len > ML_MAX_VERB) { return false; }
    for (size_t i = 0; i < len; i++) { if (!ml_is_upper(s[i])) { return false; } }
    return true;
}

bool ml_valid_noun(const uint8_t *s, size_t len)
{
    if (!s || len < 1u || len > ML_MAX_NOUN) { return false; }
    for (size_t i = 0; i < len; i++)
    {
        uint8_t c = s[i];
        if (!(ml_is_upper(c) || ml_is_lower(c) || ml_is_digit(c) || c == '_' || c == '.' || c == '-'))
        { return false; }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

static size_t eff_max(size_t max_frame)
{
    return (max_frame == 0 || max_frame > ML_MAX_FRAME) ? (size_t)ML_MAX_FRAME : max_frame;
}

ml_status ml_parse(const uint8_t *buf, size_t len, size_t max_frame, uint32_t flags, ml_frame *out)
{
    if (!out) { return ML_E_NULL; }
    ml_zero(out, sizeof *out);
    if (!buf && len) { return ML_E_NULL; }
    if (len == 0) { return ML_E_EMPTY; }
    if (len > eff_max(max_frame)) { return ML_E_TOO_LONG; }
    if (flags & ~(uint32_t)ML_F_LINE) { return ML_E_BADARG; }

    /* The version field is exactly "2". */
    size_t first = 0;
    while (first < len && buf[first] != ':') { first++; }
    if (first != 1u || buf[0] != '2') { return ML_E_VERSION; }

    /* Field starts: at most 6 + 16 fields; one more colon is too many args. */
    size_t starts[6 + ML_MAX_ARGS];
    size_t ends[6 + ML_MAX_ARGS];
    size_t nf = 0;
    size_t st = 0;
    for (size_t i = 0; i <= len; i++)
    {
        if (i == len || buf[i] == ':')
        {
            if (nf == 6u + ML_MAX_ARGS) { return ML_E_ARGS; }
            starts[nf] = st;
            ends[nf] = i;
            nf++;
            st = i + 1u;
        }
    }
    if (nf < 6u) { return ML_E_SHORT; }

    /* header: [0] version, [1] id, [2] from, [3] to, [4] verb, [5] noun */
    if (!ml_valid_id(buf + starts[1], ends[1] - starts[1])) { return ML_E_ID; }
    if (ml_address_parse(buf + starts[2], ends[2] - starts[2], NULL) != ML_OK) { return ML_E_ADDRESS; }
    if (ml_address_parse(buf + starts[3], ends[3] - starts[3], NULL) != ML_OK) { return ML_E_ADDRESS; }
    if (!ml_valid_verb(buf + starts[4], ends[4] - starts[4])) { return ML_E_VERB_SYNTAX; }
    if (!ml_valid_noun(buf + starts[5], ends[5] - starts[5])) { return ML_E_NOUN_SYNTAX; }

    for (size_t k = 6; k < nf; k++)
    {
        if (unescape_scan(buf + starts[k], ends[k] - starts[k], ML_LAYER_FIELD, NULL) != ML_OK)
        { return ML_E_ESCAPE; }
    }
    if (flags & ML_F_LINE)
    {
        for (size_t i = 0; i < len; i++)
        {
            if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == 0) { return ML_E_CTRL; }
        }
    }
    for (size_t k = 6; k < nf; k++) /* the header is ASCII by now; escapes decode to ASCII */
    {
        if (!ml_utf8_valid(buf + starts[k], ends[k] - starts[k])) { return ML_E_UTF8; }
    }

    ml_span *hdr[5] = { &out->id, &out->from, &out->to, &out->verb, &out->noun };
    for (size_t k = 1; k < 6; k++)
    {
        hdr[k - 1u]->off = (uint32_t)starts[k];
        hdr[k - 1u]->len = (uint32_t)(ends[k] - starts[k]);
    }
    for (size_t k = 6; k < nf; k++)
    {
        out->args[k - 6u].off = (uint32_t)starts[k];
        out->args[k - 6u].len = (uint32_t)(ends[k] - starts[k]);
    }
    out->argc = (uint32_t)(nf - 6u);
    out->len = (uint32_t)len;
    return ML_OK;
}

bool ml_span_is(const uint8_t *buf, size_t buflen, ml_span s, const uint8_t *lit, size_t n)
{
    if (!buf || !ml_span_ok(s, buflen)) { return false; }
    return ml_eq(buf + s.off, s.len, lit, n);
}

ml_verb ml_verb_of(const uint8_t *buf, const ml_frame *f)
{
    static const struct { const char *name; ml_verb v; } tab[] = {
        { "PING", ML_VB_PING }, { "PONG", ML_VB_PONG }, { "OK", ML_VB_OK },     { "ERR", ML_VB_ERR },
        { "GET", ML_VB_GET },   { "SET", ML_VB_SET },   { "DO", ML_VB_DO },     { "PUB", ML_VB_PUB },
        { "REG", ML_VB_REG },   { "FIRE", ML_VB_FIRE }, { "AUTH", ML_VB_AUTH }, { "NEW", ML_VB_NEW },
        { "STOP", ML_VB_STOP }, { "MORE", ML_VB_MORE }, { "END", ML_VB_END },
    };
    if (!buf || !f || !ml_span_ok(f->verb, f->len)) { return ML_VB_OTHER; }
    for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++)
    {
        size_t n = 0;
        while (tab[i].name[n]) { n++; }
        if (ml_eq(buf + f->verb.off, f->verb.len, (const uint8_t *)tab[i].name, n)) { return tab[i].v; }
    }
    return ML_VB_OTHER;
}

/* ------------------------------------------------------------------ */
/* Build                                                               */
/* ------------------------------------------------------------------ */

static bool has_line_byte(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) { if (p[i] == '\n' || p[i] == '\r' || p[i] == 0) { return true; } }
    return false;
}

static ml_status build_check(const ml_msg *m, uint32_t flags, size_t *size)
{
    if (!m || !size) { return ML_E_NULL; }
    if (flags & ~(uint32_t)ML_F_LINE) { return ML_E_BADARG; }
    if ((!m->id.p && m->id.n) || (!m->from.p && m->from.n) || (!m->to.p && m->to.n) ||
        (!m->verb.p && m->verb.n) || (!m->noun.p && m->noun.n) || (!m->args && m->argc))
    { return ML_E_NULL; }
    if (m->argc > ML_MAX_ARGS) { return ML_E_ARGS; }
    if (!ml_valid_id(m->id.p, m->id.n)) { return ML_E_ID; }
    if (ml_address_parse(m->from.p, m->from.n, NULL) != ML_OK) { return ML_E_ADDRESS; }
    if (ml_address_parse(m->to.p, m->to.n, NULL) != ML_OK) { return ML_E_ADDRESS; }
    if (!ml_valid_verb(m->verb.p, m->verb.n)) { return ML_E_VERB_SYNTAX; }
    if (!ml_valid_noun(m->noun.p, m->noun.n)) { return ML_E_NOUN_SYNTAX; }

    /* "2" + ":" id ":" from ":" to ":" verb ":" noun */
    size_t n = 1u;
    size_t hl = m->id.n + m->from.n + m->to.n + m->verb.n + m->noun.n; /* each <= 63: cannot wrap */
    n += 5u + hl;
    for (uint32_t i = 0; i < m->argc; i++)
    {
        if (!m->args[i].p && m->args[i].n) { return ML_E_NULL; }
        size_t e = ml_escape_len(m->args[i].p, m->args[i].n);
        if (e == SIZE_MAX || !ml_add_ok(n, 1u, &n) || !ml_add_ok(n, e, &n)) { return ML_E_TOO_LONG; }
        if ((flags & ML_F_LINE) && has_line_byte(m->args[i].p, m->args[i].n)) { return ML_E_CTRL; }
    }
    for (uint32_t i = 0; i < m->argc; i++)
    {
        if (!ml_utf8_valid(m->args[i].p, m->args[i].n)) { return ML_E_UTF8; }
    }
    *size = n;
    return ML_OK;
}

ml_status ml_build_size(size_t max_frame, uint32_t flags, const ml_msg *m, size_t *out_len)
{
    size_t n = 0;
    ml_status s = build_check(m, flags, &n);
    if (s != ML_OK) { return s; }
    if (n > eff_max(max_frame)) { return ML_E_TOO_LONG; }
    if (out_len) { *out_len = n; }
    return ML_OK;
}

ml_status ml_build(uint8_t *dst, size_t cap, size_t max_frame, uint32_t flags, const ml_msg *m,
                   size_t *out_len)
{
    size_t need = 0;
    ml_status s = ml_build_size(max_frame, flags, m, &need);
    if (s != ML_OK) { return s; }
    if ((!dst && cap)) { return ML_E_NULL; }
    if (need > cap) { return ML_E_SPACE; }

    const ml_str *hdr[5] = { &m->id, &m->from, &m->to, &m->verb, &m->noun };
    for (size_t i = 0; i < 5; i++)
    {
        if (ml_overlap(dst, cap, hdr[i]->p, hdr[i]->n)) { return ML_E_OVERLAP; }
    }
    for (uint32_t i = 0; i < m->argc; i++)
    {
        if (ml_overlap(dst, cap, m->args[i].p, m->args[i].n)) { return ML_E_OVERLAP; }
    }

    size_t o = 0;
    dst[o++] = '2';
    for (size_t i = 0; i < 5; i++)
    {
        dst[o++] = ':';
        ml_copy(dst + o, hdr[i]->p, hdr[i]->n);
        o += hdr[i]->n;
    }
    for (uint32_t i = 0; i < m->argc; i++)
    {
        dst[o++] = ':';
        size_t w = 0;
        s = escape_as(dst + o, cap - o, m->args[i].p, m->args[i].n, ML_LAYER_FIELD, &w);
        if (s != ML_OK) { return s; }
        o += w;
    }
    if (o != need) { return ML_INTERNAL; } /* cannot happen: the size was computed by the same rules */
    if (o < cap) { dst[o] = 0; }
    if (out_len) { *out_len = o; }
    return ML_OK;
}
