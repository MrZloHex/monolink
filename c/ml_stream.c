/* ml_stream.c -- streamed replies: receiver-side validation and sender-side planning. */
#include "ml_int.h"

/* ------------------------------------------------------------------ */
/* seq / count numerals                                                */
/* ------------------------------------------------------------------ */

/* A plain decimal: digits only, no sign, no leading zero ("0" itself is a
 * numeral). Value saturates at 1000 so that any longer number reads as
 * "over the cap" without overflowing anything. */
static bool numeral(const uint8_t *p, size_t n, uint32_t *v)
{
    uint32_t x = 0;
    if (n == 0) { return false; }
    if (n > 1u && p[0] == '0') { return false; }
    for (size_t i = 0; i < n; i++)
    {
        if (!ml_is_digit(p[i])) { return false; }
        if (x < 1000u) { x = x * 10u + (uint32_t)(p[i] - '0'); }
    }
    *v = (x > 1000u) ? 1000u : x;
    return true;
}

void ml_stream_init(ml_stream *s)
{
    if (s) { ml_zero(s, sizeof *s); }
}

static ml_status violate(ml_stream *s, ml_violation v, ml_stream_event *ev)
{
    if (s->state != ML_ST_VOID)
    {
        s->state = ML_ST_VOID;
        s->violation = (uint32_t)v;
    }
    *ev = ML_SE_VIOLATION;
    return ML_OK;
}

ml_status ml_stream_feed(ml_stream *s, const uint8_t *buf, const ml_frame *f, ml_stream_event *ev,
                         uint32_t *seq)
{
    if (!s || !f || !ev || !buf) { return ML_E_NULL; }
    if (seq) { *seq = 0; }
    *ev = ML_SE_VIOLATION;
    if (!ml_span_ok(f->noun, f->len) || !ml_span_ok(f->verb, f->len) || f->argc > ML_MAX_ARGS ||
        f->noun.len > ML_MAX_NOUN || s->state > ML_ST_VOID || s->noun_len > ML_MAX_NOUN)
    { return ML_E_BADARG; }

    if (s->state == ML_ST_VOID) { *ev = ML_SE_VIOLATION; return ML_OK; } /* first violation stays */
    if (s->state == ML_ST_DONE) { return violate(s, ML_VI_AFTER_END, ev); }

    const uint8_t *noun = buf + f->noun.off;
    size_t nl = f->noun.len;
    switch (ml_verb_of(buf, f))
    {
    case ML_VB_OK:
        if (s->state == ML_ST_PARTS) { return violate(s, ML_VI_MIXED, ev); }
        s->state = ML_ST_DONE;
        *ev = ML_SE_SINGLE;
        return ML_OK;

    case ML_VB_ERR:
        s->state = ML_ST_DONE;
        *ev = ML_SE_ERROR;
        return ML_OK;

    case ML_VB_MORE:
    {
        uint32_t n = 0;
        if (f->argc < 1u || !ml_span_ok(f->args[0], f->len) ||
            !numeral(buf + f->args[0].off, f->args[0].len, &n))
        { return violate(s, ML_VI_BAD_SEQ, ev); }
        if (n == 0u) { return violate(s, ML_VI_SEQ_ZERO, ev); }
        if (n > ML_MAX_MORE) { return violate(s, ML_VI_SEQ_CAP, ev); }
        if (s->state == ML_ST_PARTS && !ml_eq(noun, nl, s->noun, s->noun_len))
        { return violate(s, ML_VI_NOUN_CHANGED, ev); }
        uint32_t want = s->seen + 1u;
        if (n > want) { return violate(s, ML_VI_GAP, ev); }
        if (n < want) { return violate(s, ML_VI_DUPLICATE, ev); }
        /* seen is at most 64 here: want <= 64 because n <= 64 and n == want */
        if (s->state == ML_ST_IDLE)
        {
            ml_copy(s->noun, noun, nl);
            s->noun_len = (uint32_t)nl;
        }
        s->state = ML_ST_PARTS;
        s->seen = n;
        *ev = ML_SE_PART;
        if (seq) { *seq = n; }
        return ML_OK;
    }

    case ML_VB_END:
    {
        if (s->state == ML_ST_IDLE) { return violate(s, ML_VI_END_FIRST, ev); }
        uint32_t c = 0;
        if (f->argc != 1u || !ml_span_ok(f->args[0], f->len) ||
            !numeral(buf + f->args[0].off, f->args[0].len, &c) || c < 1u || c > ML_MAX_MORE)
        { return violate(s, ML_VI_BAD_END, ev); }
        if (!ml_eq(noun, nl, s->noun, s->noun_len)) { return violate(s, ML_VI_NOUN_CHANGED, ev); }
        if (c != s->seen) { return violate(s, ML_VI_COUNT_MISMATCH, ev); }
        s->state = ML_ST_DONE;
        *ev = ML_SE_END;
        if (seq) { *seq = c; }
        return ML_OK;
    }

    default:
        return violate(s, ML_VI_NOT_A_REPLY, ev);
    }
}

/* ------------------------------------------------------------------ */
/* Sender side                                                         */
/* ------------------------------------------------------------------ */

static size_t digits_of(uint32_t n) { return n >= 100u ? 3u : (n >= 10u ? 2u : 1u); }

/* Bytes of a MORE (or END) frame before any payload argument:
 * "2:" id ":" from ":" to ":MORE:" noun ":" seq. */
static size_t base_size(const ml_stream_out *o, uint32_t seq, bool end)
{
    /* each of id/from/to/noun is already validated: at most 63 */
    return 1u + 1u + o->id.n + 1u + o->from.n + 1u + o->to.n + 1u + (end ? 3u : 4u) + 1u + o->noun.n + 1u +
           digits_of(seq);
}

/* How many payload arguments the part starting at `from_arg` takes. */
static uint32_t take(const ml_stream_out *o, uint32_t from_arg, uint32_t seq)
{
    size_t size = base_size(o, seq, false);
    uint32_t k = 0;
    while (from_arg + k < o->argc && k < ML_MAX_ARGS - 1u)
    {
        size_t e = ml_escape_len(o->args[from_arg + k].p, o->args[from_arg + k].n);
        size_t add;
        if (e == SIZE_MAX || !ml_add_ok(e, 1u, &add) || !ml_add_ok(size, add, &add) ||
            add > o->max_frame)
        { break; }
        size = add;
        k++;
    }
    return k;
}

ml_status ml_stream_out_init(ml_stream_out *o, size_t max_frame, ml_str id, ml_str from, ml_str to,
                             ml_str noun, const ml_str *args, size_t argc)
{
    if (!o) { return ML_E_NULL; }
    ml_zero(o, sizeof *o);
    if ((!id.p && id.n) || (!from.p && from.n) || (!to.p && to.n) || (!noun.p && noun.n) ||
        (!args && argc))
    { return ML_E_NULL; }
    if (argc == 0) { return ML_ARGC; }
    if (argc > UINT32_MAX) { return ML_E_ARGS; }
    if (!ml_valid_id(id.p, id.n)) { return ML_E_ID; }
    if (ml_address_parse(from.p, from.n, NULL) != ML_OK || ml_address_parse(to.p, to.n, NULL) != ML_OK)
    { return ML_E_ADDRESS; }
    if (!ml_valid_noun(noun.p, noun.n)) { return ML_E_NOUN_SYNTAX; }
    for (size_t i = 0; i < argc; i++)
    {
        if (!args[i].p && args[i].n) { return ML_E_NULL; }
        if (!ml_utf8_valid(args[i].p, args[i].n)) { return ML_E_UTF8; } /* refused here, not halfway through */
    }
    o->id = id; o->from = from; o->to = to; o->noun = noun;
    o->args = args;
    o->argc = (uint32_t)argc;
    o->max_frame = (uint32_t)((max_frame == 0 || max_frame > ML_MAX_FRAME) ? ML_MAX_FRAME : max_frame);

    /* Plan: every part must fit, and there may be at most 64. */
    uint32_t at = 0, parts = 0;
    while (at < o->argc)
    {
        if (parts >= ML_MAX_MORE) { ml_zero(o, sizeof *o); return ML_E_TOO_LONG; }
        uint32_t k = take(o, at, parts + 1u);
        if (k == 0) { ml_zero(o, sizeof *o); return ML_E_TOO_LONG; } /* one argument fills a frame */
        at += k;
        parts++;
    }
    if (base_size(o, parts, true) > o->max_frame) { ml_zero(o, sizeof *o); return ML_E_TOO_LONG; }
    o->parts = parts;
    return ML_OK;
}

static size_t put_num(uint8_t *out, uint32_t n)
{
    size_t d = digits_of(n), i = d;
    while (i) { out[--i] = (uint8_t)('0' + n % 10u); n /= 10u; }
    return d;
}

ml_status ml_stream_out_next(ml_stream_out *o, uint8_t *dst, size_t cap, size_t *out_len)
{
    if (!o || (!dst && cap)) { return ML_E_NULL; }
    if (o->parts == 0 || o->emitted > o->parts) { return ML_E_NOTFOUND; }
    uint8_t num[4];
    ml_str argv[ML_MAX_ARGS];
    ml_msg m;
    ml_zero(&m, sizeof m);
    m.id = o->id; m.from = o->from; m.to = o->to; m.noun = o->noun;
    m.args = argv;
    uint32_t k = 0;
    if (o->emitted < o->parts)
    {
        uint32_t seq = o->emitted + 1u;
        m.verb = ML_LIT("MORE");
        k = take(o, o->next_arg, seq);
        argv[0].p = num;
        argv[0].n = put_num(num, seq);
        for (uint32_t i = 0; i < k; i++) { argv[i + 1u] = o->args[o->next_arg + i]; }
        m.argc = k + 1u;
    }
    else
    {
        m.verb = ML_LIT("END");
        argv[0].p = num;
        argv[0].n = put_num(num, o->parts);
        m.argc = 1u;
    }
    ml_status s = ml_build(dst, cap, o->max_frame, 0, &m, out_len);
    if (s != ML_OK) { return s; }
    o->next_arg += k;
    o->emitted++;
    return ML_OK;
}

uint32_t ml_stream_out_parts(const ml_stream_out *o) { return o ? o->parts : 0u; }
bool ml_stream_out_done(const ml_stream_out *o) { return !o || o->parts == 0u || o->emitted > o->parts; }
