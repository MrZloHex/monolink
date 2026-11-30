/* bridge.c -- see bridge.h. Hosted C: it may use libc; the core it calls does not. */
#include "bridge.h"

#include <stdlib.h>
#include <string.h>

static ml_str piece(const uint8_t **p, uint32_t n)
{
    ml_str s = { NULL, n };
    if (n > 0u) {
        s.p = *p;
        *p += n;
    }
    return s;
}

ml_status mlgo_decode(const uint8_t *buf, size_t len, size_t max_frame, uint32_t flags,
                      uint8_t *out, size_t out_cap, mlgo_msg *m)
{
    ml_frame f;
    memset(m, 0, sizeof *m);
    if (out == NULL) { return ML_E_NULL; }
    ml_status st = ml_parse(buf, len, max_frame, flags, &f);
    if (st != ML_OK) { return st; }

    const ml_span hs[5] = { f.id, f.from, f.to, f.verb, f.noun };
    ml_span *dst[5] = { &m->id, &m->from, &m->to, &m->verb, &m->noun };
    size_t o = 0;
    for (size_t i = 0; i < 5; i++) {
        if (hs[i].len > out_cap - o) { return ML_E_SPACE; }
        if (hs[i].len > 0u) { memcpy(out + o, buf + hs[i].off, hs[i].len); }
        dst[i]->off = (uint32_t)o;
        dst[i]->len = hs[i].len;
        o += hs[i].len;
    }
    for (uint32_t i = 0; i < f.argc; i++) {
        size_t w = 0;
        st = ml_unescape(out + o, out_cap - o, buf + f.args[i].off, f.args[i].len, &w);
        if (st != ML_OK) { return st; }
        m->args[i].off = (uint32_t)o;
        m->args[i].len = (uint32_t)w;
        o += w;
    }
    m->argc = f.argc;
    m->decoded = (uint32_t)o;
    return ML_OK;
}

ml_status mlgo_build(uint8_t *dst, size_t cap, size_t max_frame, uint32_t flags,
                     const uint8_t *pack, const uint32_t *lens, uint32_t argc, size_t *out_len)
{
    if (argc > ML_MAX_ARGS) { return ML_E_ARGS; }
    if (lens == NULL) { return ML_E_NULL; }
    const uint8_t *p = pack;
    ml_str args[ML_MAX_ARGS];
    ml_msg m;
    memset(&m, 0, sizeof m);
    m.id = piece(&p, lens[0]);
    m.from = piece(&p, lens[1]);
    m.to = piece(&p, lens[2]);
    m.verb = piece(&p, lens[3]);
    m.noun = piece(&p, lens[4]);
    for (uint32_t i = 0; i < argc; i++) { args[i] = piece(&p, lens[5u + i]); }
    m.args = argc ? args : NULL;
    m.argc = argc;
    return ml_build(dst, cap, max_frame, flags, &m, out_len);
}

ml_status mlgo_stream_plan(size_t max_frame, const uint8_t *pack, const uint32_t *lens, uint32_t argc,
                           uint8_t *out, size_t out_cap, uint32_t *flens, uint32_t *nframes)
{
    if (lens == NULL || out == NULL || flens == NULL || nframes == NULL) { return ML_E_NULL; }
    if (argc > MLGO_MAX_PAYLOAD_ARGS) { return ML_MEM; }
    ml_str *args = malloc((argc ? argc : 1u) * sizeof *args);
    if (args == NULL) { return ML_MEM; }
    const uint8_t *p = pack;
    ml_str id = piece(&p, lens[0]);
    ml_str from = piece(&p, lens[1]);
    ml_str to = piece(&p, lens[2]);
    ml_str noun = piece(&p, lens[3]);
    for (uint32_t i = 0; i < argc; i++) { args[i] = piece(&p, lens[4u + i]); }

    ml_stream_out so;
    ml_status st = ml_stream_out_init(&so, max_frame, id, from, to, noun, args, argc);
    size_t o = 0;
    uint32_t n = 0;
    while (st == ML_OK) {
        size_t w = 0;
        st = ml_stream_out_next(&so, out + o, out_cap - o, &w);
        if (st == ML_E_NOTFOUND) { st = ML_OK; break; }
        if (st != ML_OK) { break; }
        /* ML_MAX_MORE parts and the END are ML_MAX_MORE + 1 frames: one more is a bug */
        if (n >= ML_MAX_MORE + 1u) { st = ML_INTERNAL; break; }
        flens[n++] = (uint32_t)w;
        o += w;
    }
    free(args);
    *nframes = (st == ML_OK) ? n : 0u;
    return st;
}

ml_status mlgo_record_join(uint8_t *dst, size_t cap, const uint8_t *pack, const uint32_t *lens,
                           uint32_t n, size_t *out_len)
{
    ml_str *parts = malloc((n ? n : 1u) * sizeof *parts);
    if (parts == NULL) { return ML_MEM; }
    const uint8_t *p = pack;
    for (uint32_t i = 0; i < n; i++) { parts[i] = piece(&p, lens[i]); }
    ml_status st = ml_record_join(dst, cap, parts, n, out_len);
    free(parts);
    return st;
}

ml_status mlgo_record_split(const uint8_t *joined, size_t len, uint8_t *out, size_t out_cap,
                            ml_span *parts, size_t cap, size_t *nparts)
{
    if (out == NULL || parts == NULL || nparts == NULL) { return ML_E_NULL; }
    ml_status st = ml_record_split(joined, len, parts, cap, nparts);
    if (st != ML_OK) { return st; }
    size_t o = 0;
    for (size_t i = 0; i < *nparts; i++) {
        size_t w = 0;
        st = ml_record_unescape(out + o, out_cap - o, joined + parts[i].off, parts[i].len, &w);
        if (st != ML_OK) { return st; }
        parts[i].off = (uint32_t)o;
        parts[i].len = (uint32_t)w;
        o += w;
    }
    return ML_OK;
}

ml_status mlgo_type_check(uint32_t kind, uint32_t max_len, int64_t min, int64_t max,
                          const uint8_t *values, size_t vlen, const uint8_t *v, size_t n,
                          uint8_t *out, size_t cap, size_t *out_len)
{
    ml_type t;
    memset(&t, 0, sizeof t);
    t.kind = kind;
    t.max_len = max_len;
    t.min = min;
    t.max = max;
    t.values.p = vlen ? values : NULL;
    t.values.n = vlen;
    return ml_type_check(&t, v, n, out, cap, out_len);
}

ml_status mlgo_type_parse(const uint8_t *kind, size_t klen, const uint8_t *params, size_t plen,
                          uint32_t *kind_out, uint32_t *max_len, int64_t *min, int64_t *max)
{
    ml_type t;
    ml_status st = ml_type_parse(kind, klen, params, plen, &t);
    if (st != ML_OK) { return st; }
    *kind_out = t.kind;
    *max_len = t.max_len;
    *min = t.min;
    *max = t.max;
    return ML_OK;
}

ml_status mlgo_reg_parse(const uint8_t *buf, size_t len, uint8_t *scratch, size_t scratch_cap,
                         mlgo_reg *out)
{
    ml_frame f;
    ml_reg r;
    memset(out, 0, sizeof *out);
    if (scratch == NULL) { return ML_E_NULL; }
    ml_status st = ml_parse(buf, len, 0, 0, &f);
    if (st != ML_OK) { return st; }
    memset(&r, 0, sizeof r);
    st = ml_reg_parse(buf, &f, scratch, scratch_cap, &r);
    if (st != ML_OK) { return st; }
    out->reg = r.reg;
    out->class_id = r.class_id;
    out->max_frame = r.max_frame;
    out->writable = r.writable;
    out->confirm = r.confirm;
    out->kind = r.type.kind;
    out->max_len = r.type.max_len;
    out->min = r.type.min;
    out->max = r.type.max;
    out->product = r.product;
    out->version = r.version;
    out->name = r.name;
    out->desc = r.desc;
    if (r.type.values.p != NULL) {
        out->values.off = (uint32_t)(r.type.values.p - scratch);
        out->values.len = (uint32_t)r.type.values.n;
    }
    return ML_OK;
}

ml_status mlgo_stream_feed(ml_stream *s, const uint8_t *buf, size_t len, uint32_t *ev, uint32_t *seq)
{
    ml_frame f;
    ml_stream_event e = ML_SE_VIOLATION;
    uint32_t q = 0;
    ml_status st = ml_parse(buf, len, 0, 0, &f);
    if (st != ML_OK) { return st; }
    st = ml_stream_feed(s, buf, &f, &e, &q);
    *ev = (uint32_t)e;
    *seq = q;
    return st;
}

void mlgo_get_limits(mlgo_limits *l)
{
    l->max_frame = ML_MAX_FRAME;
    l->max_frame_leaf = ML_MAX_FRAME_LEAF;
    l->min_frame_decl = ML_MIN_FRAME_DECL;
    l->max_args = ML_MAX_ARGS;
    l->max_address = ML_MAX_ADDRESS;
    l->max_node = ML_MAX_NODE;
    l->max_id = ML_MAX_ID;
    l->max_verb = ML_MAX_VERB;
    l->max_noun = ML_MAX_NOUN;
    l->max_more = ML_MAX_MORE;
    l->default_window = ML_DEFAULT_WINDOW;
}

struct mlgo_tab {
    ml_reqtab t;
    ml_slot  *slots;
};

mlgo_tab *mlgo_tab_new(const uint8_t *self, size_t self_len, uint32_t cap, ml_status *st)
{
    mlgo_tab *t = calloc(1, sizeof *t);
    if (t == NULL) { *st = ML_MEM; return NULL; }
    t->slots = calloc(cap ? cap : 1u, sizeof *t->slots);
    if (t->slots == NULL) { free(t); *st = ML_MEM; return NULL; }
    *st = ml_reqtab_init(&t->t, t->slots, cap, self, self_len);
    if (*st != ML_OK) { free(t->slots); free(t); return NULL; }
    return t;
}

void mlgo_tab_free(mlgo_tab *t)
{
    if (t == NULL) { return; }
    free(t->slots);
    free(t);
}

ml_status mlgo_tab_new_id(const mlgo_tab *t, uint64_t entropy, uint8_t out[ML_MAX_ID + 1])
{
    return ml_reqtab_new_id(&t->t, entropy, out);
}

ml_status mlgo_tab_open(mlgo_tab *t, const uint8_t *id, size_t id_len, const uint8_t *to, size_t to_len,
                        uint32_t tag, uint64_t now, uint64_t timeout_ms)
{
    return ml_reqtab_open(&t->t, id, id_len, to, to_len, tag, now, timeout_ms, NULL);
}

ml_status mlgo_tab_cancel(mlgo_tab *t, const uint8_t *id, size_t id_len, uint64_t now)
{
    return ml_reqtab_cancel(&t->t, id, id_len, now);
}

ml_status mlgo_tab_retry(mlgo_tab *t, const uint8_t *id, size_t id_len, uint64_t now, uint64_t timeout_ms)
{
    return ml_reqtab_retry(&t->t, id, id_len, now, timeout_ms);
}

void mlgo_tab_forget(mlgo_tab *t, const uint8_t *id, size_t id_len)
{
    for (uint32_t i = 0; i < t->t.cap; i++) {
        ml_slot *s = &t->slots[i];
        if ((s->state == 2u || s->state == 3u) && s->id_len == id_len && memcmp(s->id, id, id_len) == 0) {
            s->state = 0u;
        }
    }
}

ml_status mlgo_tab_feed(mlgo_tab *t, const uint8_t *buf, size_t len, uint64_t now, ml_match *m)
{
    ml_frame f;
    memset(m, 0, sizeof *m);
    ml_status st = ml_parse(buf, len, 0, 0, &f);
    if (st != ML_OK) { return st; }
    return ml_reqtab_feed(&t->t, buf, &f, now, m);
}

ml_status mlgo_tab_expire(mlgo_tab *t, uint64_t now, ml_expired *out, size_t cap, size_t *n)
{
    return ml_reqtab_expire(&t->t, now, out, cap, n);
}

uint64_t mlgo_tab_next_deadline(const mlgo_tab *t) { return ml_reqtab_next_deadline(&t->t); }

void mlgo_tab_counts(const mlgo_tab *t, uint32_t *pending, uint32_t *markers, uint64_t *evicted,
                     uint64_t *voided)
{
    ml_reqtab_counts(&t->t, pending, markers);
    *evicted = t->t.evicted;
    *voided = t->t.voided;
}
