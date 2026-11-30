/*
 * ml_wasm.c -- the WebAssembly face of the monolink core (monoweb, ts/).
 *
 * The core itself (ml_codec.c, ml_types.c, ml_stream.c, ml_reqtab.c) is not
 * touched. This file only flattens it for a host that can pass numbers and
 * read memory, and nothing else: no libc, no import, no allocation but the
 * arena below.
 *
 *   MEMORY   One fixed linear memory, never grown. A bump arena of MLW_ARENA
 *            bytes: mlw_reset() empties it, mlw_alloc(n) takes n bytes (8
 *            aligned) or returns 0. The host copies an input in, calls, reads
 *            the output out, resets. The request table (and the standalone
 *            stream pool) are static: they outlive a reset.
 *   RETURNS  A function that yields a length or a count returns it as a
 *            non-negative int32; on failure the negative of its ml_status.
 *            Every pointer and length the host passes is trusted to lie in
 *            the arena (the host validates; the core validates the rest).
 *   RESULTS  What does not fit a return value is left in `res`, a static
 *            array of u32 whose address is mlw_res(). Offsets (RES_*) are
 *            part of the contract with ts/src/core.ts.
 *   TIME     Milliseconds as doubles (a JS number); NaN and negatives are 0.
 *   LAYOUT   ml_str is two u32 (pointer, length) and ml_span two u32 (offset,
 *            length) on wasm32: the host builds arrays of them directly.
 */
#include "../monolink.h"

#define EXPORT(n) __attribute__((export_name(n)))

_Static_assert(sizeof(void *) == 4, "wasm32 only");
_Static_assert(sizeof(ml_str) == 8 && sizeof(ml_span) == 8, "ml_str and ml_span are two u32");

/* ---- arena -------------------------------------------------------- */

#define MLW_ARENA (1u << 20)
static uint8_t arena[MLW_ARENA] __attribute__((aligned(16)));
static uint32_t arena_top;

static uint32_t addr(const void *p) { return (uint32_t)(uintptr_t)p; }
static const uint8_t *P(uint32_t a) { return (const uint8_t *)(uintptr_t)a; }
static uint8_t *W(uint32_t a) { return (uint8_t *)(uintptr_t)a; }

EXPORT("mlw_reset") void mlw_reset(void) { arena_top = 0; }

EXPORT("mlw_alloc") uint32_t mlw_alloc(uint32_t n)
{
    uint32_t r = (n + 7u) & ~7u;
    if (r < n || r > MLW_ARENA - arena_top) { return 0; }
    uint32_t p = addr(&arena[arena_top]);
    arena_top += r;
    return p;
}

EXPORT("mlw_arena_free") uint32_t mlw_arena_free(void) { return MLW_ARENA - arena_top; }

/* ---- results ------------------------------------------------------ */

/* frame (mlw_parse, mlw_tab_feed, mlw_stream_feed) */
#define RES_ID      0   /* id, from, to, verb, noun: off,len each: 0..9   */
#define RES_ARGC    10
#define RES_LEN     11
#define RES_ARGS    12  /* 16 spans: 12..43                                */
#define RES_VERB    44  /* ml_verb                                         */
/* match / stream event */
#define RES_KIND    48  /* ml_match_kind (tab) or ml_stream_event (stream) */
#define RES_EVENT   49
#define RES_VIOL    50
#define RES_SEQ     51
#define RES_SLOT    52
#define RES_TAG     53
#define RES_STATE   54  /* stream state                                    */
/* counts */
#define RES_PENDING 56
#define RES_MARKERS 57
#define RES_EVICTED 58
#define RES_VOIDED  59
/* address: bubble, node, actor spans 0..5 (overlaps frame: not both) */
/* reg */
#define RES_REG     0   /* see mlw_reg_parse */

static uint32_t res[96];
EXPORT("mlw_res") uint32_t mlw_res(void) { return addr(res); }

static int32_t ret(ml_status st, size_t n)
{
    if (st != ML_OK) { return -(int32_t)st; }
    if (n > 0x7fffffffu) { return -(int32_t)ML_E_SPACE; }
    return (int32_t)n;
}

static uint64_t ms(double v)
{
    if (!(v > 0.0)) { return 0; }
    if (v >= 18446744073709549568.0) { return UINT64_MAX; }
    return (uint64_t)v;
}

static void put_frame(const ml_frame *f, const uint8_t *buf)
{
    res[RES_ID + 0] = f->id.off;   res[RES_ID + 1] = f->id.len;
    res[RES_ID + 2] = f->from.off; res[RES_ID + 3] = f->from.len;
    res[RES_ID + 4] = f->to.off;   res[RES_ID + 5] = f->to.len;
    res[RES_ID + 6] = f->verb.off; res[RES_ID + 7] = f->verb.len;
    res[RES_ID + 8] = f->noun.off; res[RES_ID + 9] = f->noun.len;
    res[RES_ARGC] = f->argc;
    res[RES_LEN] = f->len;
    for (uint32_t i = 0; i < ML_MAX_ARGS; i++)
    {
        res[RES_ARGS + 2 * i] = i < f->argc ? f->args[i].off : 0;
        res[RES_ARGS + 2 * i + 1] = i < f->argc ? f->args[i].len : 0;
    }
    res[RES_VERB] = (uint32_t)ml_verb_of(buf, f);
}

/* ---- information -------------------------------------------------- */

EXPORT("mlw_version") uint32_t mlw_version(void)
{
    return ((uint32_t)ML_VERSION_MAJOR << 16) | ((uint32_t)ML_VERSION_MINOR << 8) | (uint32_t)ML_VERSION_PATCH;
}

/* The limits, by index: frame, leaf frame, args, address, node, id, verb, noun, more, min declared, window. */
EXPORT("mlw_limit") uint32_t mlw_limit(uint32_t i)
{
    static const uint32_t v[] = { ML_MAX_FRAME, ML_MAX_FRAME_LEAF, ML_MAX_ARGS, ML_MAX_ADDRESS, ML_MAX_NODE,
                                  ML_MAX_ID, ML_MAX_VERB, ML_MAX_NOUN, ML_MAX_MORE, ML_MIN_FRAME_DECL,
                                  ML_DEFAULT_WINDOW };
    return i < sizeof v / sizeof v[0] ? v[i] : 0;
}

EXPORT("mlw_status_name") uint32_t mlw_status_name(uint32_t s) { return addr(ml_status_name((ml_status)s)); }
EXPORT("mlw_wire_code") uint32_t mlw_wire_code(uint32_t s) { return (uint32_t)ml_wire_code((ml_status)s); }
EXPORT("mlw_code_noun") uint32_t mlw_code_noun(uint32_t s) { return addr(ml_code_noun((ml_status)s)); }
EXPORT("mlw_code_known") uint32_t mlw_code_known(uint32_t p, uint32_t n) { return ml_code_known(P(p), n) ? 1u : 0u; }

/* ---- escaping ----------------------------------------------------- */

EXPORT("mlw_escape_len") int32_t mlw_escape_len(uint32_t s, uint32_t n)
{
    size_t r = ml_escape_len(P(s), n);
    return r > 0x7fffffffu ? 0x7fffffff : (int32_t)r;
}
EXPORT("mlw_record_escape_len") int32_t mlw_record_escape_len(uint32_t s, uint32_t n)
{
    size_t r = ml_record_escape_len(P(s), n);
    return r > 0x7fffffffu ? 0x7fffffff : (int32_t)r;
}
EXPORT("mlw_escape") int32_t mlw_escape(uint32_t s, uint32_t n, uint32_t d, uint32_t cap)
{
    size_t o = 0; ml_status st = ml_escape(W(d), cap, P(s), n, &o); return ret(st, o);
}
EXPORT("mlw_unescape") int32_t mlw_unescape(uint32_t s, uint32_t n, uint32_t d, uint32_t cap)
{
    size_t o = 0; ml_status st = ml_unescape(W(d), cap, P(s), n, &o); return ret(st, o);
}
EXPORT("mlw_record_escape") int32_t mlw_record_escape(uint32_t s, uint32_t n, uint32_t d, uint32_t cap)
{
    size_t o = 0; ml_status st = ml_record_escape(W(d), cap, P(s), n, &o); return ret(st, o);
}
EXPORT("mlw_record_unescape") int32_t mlw_record_unescape(uint32_t s, uint32_t n, uint32_t d, uint32_t cap)
{
    size_t o = 0; ml_status st = ml_record_unescape(W(d), cap, P(s), n, &o); return ret(st, o);
}
/* spans: cap ml_span at `spans`; returns the number of parts */
EXPORT("mlw_record_split") int32_t mlw_record_split(uint32_t s, uint32_t n, uint32_t spans, uint32_t cap)
{
    size_t np = 0; ml_status st = ml_record_split(P(s), n, (ml_span *)(uintptr_t)spans, cap, &np); return ret(st, np);
}
/* strs: nparts ml_str at `strs` */
EXPORT("mlw_record_join") int32_t mlw_record_join(uint32_t d, uint32_t cap, uint32_t strs, uint32_t nparts)
{
    size_t o = 0; ml_status st = ml_record_join(W(d), cap, (const ml_str *)(uintptr_t)strs, nparts, &o); return ret(st, o);
}

/* ---- addresses and header grammar --------------------------------- */

/* 0 and res[0..5] = bubble, node, actor spans (offset, length) */
EXPORT("mlw_address_parse") int32_t mlw_address_parse(uint32_t s, uint32_t n)
{
    ml_address a;
    ml_status st = ml_address_parse(P(s), n, &a);
    if (st != ML_OK) { return ret(st, 0); }
    res[0] = a.bubble.off; res[1] = a.bubble.len;
    res[2] = a.node.off;   res[3] = a.node.len;
    res[4] = a.actor.off;  res[5] = a.actor.len;
    return 0;
}
EXPORT("mlw_address_is_all") uint32_t mlw_address_is_all(uint32_t s, uint32_t n) { return ml_address_is_all(P(s), n) ? 1u : 0u; }
EXPORT("mlw_valid_id") uint32_t mlw_valid_id(uint32_t s, uint32_t n) { return ml_valid_id(P(s), n) ? 1u : 0u; }
EXPORT("mlw_valid_verb") uint32_t mlw_valid_verb(uint32_t s, uint32_t n) { return ml_valid_verb(P(s), n) ? 1u : 0u; }
EXPORT("mlw_valid_noun") uint32_t mlw_valid_noun(uint32_t s, uint32_t n) { return ml_valid_noun(P(s), n) ? 1u : 0u; }

/* ---- frames ------------------------------------------------------- */

/* 0 and the frame in res[RES_*] */
EXPORT("mlw_parse") int32_t mlw_parse(uint32_t buf, uint32_t len, uint32_t max_frame, uint32_t flags)
{
    ml_frame f;
    ml_status st = ml_parse(P(buf), len, max_frame, flags, &f);
    if (st != ML_OK) { return ret(st, 0); }
    put_frame(&f, P(buf));
    return 0;
}

/* args: argc ml_str at `args` (unescaped values). Returns the frame's length. */
EXPORT("mlw_build")
int32_t mlw_build(uint32_t dst, uint32_t cap, uint32_t max_frame, uint32_t flags,
                  uint32_t id, uint32_t idn, uint32_t from, uint32_t fromn, uint32_t to, uint32_t ton,
                  uint32_t verb, uint32_t verbn, uint32_t noun, uint32_t nounn, uint32_t args, uint32_t argc)
{
    ml_msg m;
    m.id.p = P(id);     m.id.n = idn;
    m.from.p = P(from); m.from.n = fromn;
    m.to.p = P(to);     m.to.n = ton;
    m.verb.p = P(verb); m.verb.n = verbn;
    m.noun.p = P(noun); m.noun.n = nounn;
    m.args = (const ml_str *)(uintptr_t)args;
    m.argc = argc;
    size_t o = 0;
    ml_status st = ml_build(W(dst), cap, max_frame, flags, &m, &o);
    return ret(st, o);
}

/* ---- values and REG ----------------------------------------------- */

/* Parse the type, check the value, write its canonical form. A bad type is -E_PARAMS. */
EXPORT("mlw_value")
int32_t mlw_value(uint32_t kind, uint32_t klen, uint32_t params, uint32_t plen, uint32_t v, uint32_t vlen,
                  uint32_t dst, uint32_t cap)
{
    ml_type t;
    ml_status st = ml_type_parse(P(kind), klen, P(params), plen, &t);
    if (st != ML_OK) { return ret(st, 0); }
    size_t o = 0;
    st = ml_type_check(&t, P(v), vlen, W(dst), cap, &o);
    return ret(st, o);
}

/* Parse and validate a REG frame. scratch receives the decoded text; every
 * span in the result indexes it. res[RES_REG..]:
 *   0 reg  1 class  2 max_frame  3 writable  4 confirm
 *   5,6 product  7,8 version  9,10 name  11,12 desc   (offset, length)
 *   13 type kind  14 type max_len  15,16 min (lo, hi)  17,18 max (lo, hi)
 *   19,20 enum values (offset into scratch, length) */
EXPORT("mlw_reg_parse") int32_t mlw_reg_parse(uint32_t buf, uint32_t len, uint32_t scratch, uint32_t scratch_cap)
{
    ml_frame f; ml_reg r;
    ml_status st = ml_parse(P(buf), len, 0, 0, &f);
    if (st != ML_OK) { return ret(st, 0); }
    st = ml_reg_parse(P(buf), &f, W(scratch), scratch_cap, &r);
    if (st != ML_OK) { return ret(st, 0); }
    uint32_t *o = &res[RES_REG];
    o[0] = r.reg; o[1] = r.class_id; o[2] = r.max_frame; o[3] = r.writable; o[4] = r.confirm;
    o[5] = r.product.off; o[6] = r.product.len;
    o[7] = r.version.off; o[8] = r.version.len;
    o[9] = r.name.off;    o[10] = r.name.len;
    o[11] = r.desc.off;   o[12] = r.desc.len;
    o[13] = r.type.kind;  o[14] = r.type.max_len;
    o[15] = (uint32_t)((uint64_t)r.type.min & 0xffffffffu); o[16] = (uint32_t)((uint64_t)r.type.min >> 32);
    o[17] = (uint32_t)((uint64_t)r.type.max & 0xffffffffu); o[18] = (uint32_t)((uint64_t)r.type.max >> 32);
    o[19] = r.type.values.p ? addr(r.type.values.p) - scratch : 0;
    o[20] = (uint32_t)r.type.values.n;
    return 0;
}

/* ---- standalone stream reassembly --------------------------------- */

#define MLW_STREAMS 64
static ml_stream streams[MLW_STREAMS];
static uint8_t streams_used[MLW_STREAMS];

/* a handle 1..64, or 0 when all are taken */
EXPORT("mlw_stream_new") uint32_t mlw_stream_new(void)
{
    for (uint32_t i = 0; i < MLW_STREAMS; i++)
    {
        if (!streams_used[i]) { streams_used[i] = 1; ml_stream_init(&streams[i]); return i + 1; }
    }
    return 0;
}
EXPORT("mlw_stream_free") void mlw_stream_free(uint32_t h)
{
    if (h >= 1 && h <= MLW_STREAMS) { streams_used[h - 1] = 0; }
}
/* Parse the frame (max_frame as for mlw_parse) and feed it. 0 with res[RES_KIND]
 * the event, res[RES_SEQ], res[RES_VIOL], res[RES_STATE] and the frame; or the
 * negative parse status, the stream untouched. */
EXPORT("mlw_stream_feed") int32_t mlw_stream_feed(uint32_t h, uint32_t buf, uint32_t len, uint32_t max_frame)
{
    if (h < 1 || h > MLW_STREAMS || !streams_used[h - 1]) { return -(int32_t)ML_E_NOTFOUND; }
    ml_frame f;
    ml_status st = ml_parse(P(buf), len, max_frame, 0, &f);
    if (st != ML_OK) { return ret(st, 0); }
    ml_stream *s = &streams[h - 1];
    ml_stream_event ev = ML_SE_VIOLATION; uint32_t seq = 0;
    st = ml_stream_feed(s, P(buf), &f, &ev, &seq);
    if (st != ML_OK) { return ret(st, 0); }
    put_frame(&f, P(buf));
    res[RES_KIND] = (uint32_t)ev; res[RES_SEQ] = seq; res[RES_VIOL] = s->violation; res[RES_STATE] = s->state;
    return 0;
}

/* ---- the request table -------------------------------------------- */

#define MLW_SLOTS 1024
static ml_slot slots[MLW_SLOTS];
static ml_reqtab tab;
static uint8_t tab_ready;
static ml_expired expd[16];

/* cap slots (1..1024: the window plus memory of recent ids); self is this
 * node's name. late_ms and linger_ms 0 keep the defaults. Resets the table. */
EXPORT("mlw_tab_init") int32_t mlw_tab_init(uint32_t self, uint32_t selfn, uint32_t cap, double late_ms, double linger_ms)
{
    tab_ready = 0;
    if (cap < 1 || cap > MLW_SLOTS) { return -(int32_t)ML_E_BADARG; }
    ml_status st = ml_reqtab_init(&tab, slots, cap, P(self), selfn);
    if (st != ML_OK) { return ret(st, 0); }
    ml_reqtab_set_lifetimes(&tab, ms(late_ms), ms(linger_ms));
    tab_ready = 1;
    return 0;
}

#define NEED_TAB() do { if (!tab_ready) { return -(int32_t)ML_E_NOTFOUND; } } while (0)

/* eight [0-9a-z] and a NUL at out (9 bytes) */
EXPORT("mlw_tab_new_id") int32_t mlw_tab_new_id(uint32_t lo, uint32_t hi, uint32_t out)
{
    NEED_TAB();
    return ret(ml_reqtab_new_id(&tab, ((uint64_t)hi << 32) | lo, W(out)), 0);
}
/* the slot index */
EXPORT("mlw_tab_open")
int32_t mlw_tab_open(uint32_t id, uint32_t idn, uint32_t to, uint32_t ton, uint32_t tag, double now, double timeout)
{
    NEED_TAB();
    uint32_t slot = 0;
    ml_status st = ml_reqtab_open(&tab, P(id), idn, P(to), ton, tag, ms(now), ms(timeout), &slot);
    return ret(st, slot);
}
EXPORT("mlw_tab_retry") int32_t mlw_tab_retry(uint32_t id, uint32_t idn, double now, double timeout)
{
    NEED_TAB();
    return ret(ml_reqtab_retry(&tab, P(id), idn, ms(now), ms(timeout)), 0);
}
EXPORT("mlw_tab_cancel") int32_t mlw_tab_cancel(uint32_t id, uint32_t idn, double now)
{
    NEED_TAB();
    return ret(ml_reqtab_cancel(&tab, P(id), idn, ms(now)), 0);
}
/* Parse and route one frame. 0 with res[RES_KIND] the ml_match_kind, RES_EVENT,
 * RES_VIOL, RES_SEQ, RES_SLOT, RES_TAG, and the frame; or the parse status
 * (a frame that does not parse is nobody's). */
EXPORT("mlw_tab_feed") int32_t mlw_tab_feed(uint32_t buf, uint32_t len, uint32_t max_frame, double now)
{
    NEED_TAB();
    ml_frame f;
    ml_status st = ml_parse(P(buf), len, max_frame, 0, &f);
    if (st != ML_OK) { return ret(st, 0); }
    ml_match m;
    st = ml_reqtab_feed(&tab, P(buf), &f, ms(now), &m);
    if (st != ML_OK) { return ret(st, 0); }
    put_frame(&f, P(buf));
    res[RES_KIND] = m.kind; res[RES_EVENT] = m.event; res[RES_VIOL] = m.violation;
    res[RES_SEQ] = m.seq; res[RES_SLOT] = m.slot; res[RES_TAG] = m.tag;
    return 0;
}
/* Up to 16 timed-out requests: returns n; expired(i) is at mlw_expired() +
 * stride i (mlw_expired_stride): u32 tag at 0, the id at mlw_expired_off_id,
 * its length (u8) at mlw_expired_off_id_len. Call again while n == 16. */
EXPORT("mlw_tab_expire") int32_t mlw_tab_expire(double now)
{
    NEED_TAB();
    size_t n = 0;
    ml_status st = ml_reqtab_expire(&tab, ms(now), expd, 16, &n);
    return ret(st, n);
}
EXPORT("mlw_expired") uint32_t mlw_expired(void) { return addr(expd); }
EXPORT("mlw_expired_stride") uint32_t mlw_expired_stride(void) { return (uint32_t)sizeof(ml_expired); }
EXPORT("mlw_expired_off_id_len") uint32_t mlw_expired_off_id_len(void) { return (uint32_t)__builtin_offsetof(ml_expired, id_len); }
EXPORT("mlw_expired_off_id") uint32_t mlw_expired_off_id(void) { return (uint32_t)__builtin_offsetof(ml_expired, id); }
/* The earliest deadline of a pending request in ms, or -1 when none waits. */
EXPORT("mlw_tab_next_deadline") double mlw_tab_next_deadline(void)
{
    if (!tab_ready) { return -1.0; }
    uint64_t d = ml_reqtab_next_deadline(&tab);
    return d == UINT64_MAX ? -1.0 : (double)d;
}
/* returns pending; res[RES_PENDING..RES_VOIDED] */
EXPORT("mlw_tab_counts") int32_t mlw_tab_counts(void)
{
    NEED_TAB();
    uint32_t p = 0, k = 0;
    ml_reqtab_counts(&tab, &p, &k);
    res[RES_PENDING] = p; res[RES_MARKERS] = k;
    res[RES_EVICTED] = (uint32_t)tab.evicted; res[RES_VOIDED] = (uint32_t)tab.voided;
    return (int32_t)p;
}
