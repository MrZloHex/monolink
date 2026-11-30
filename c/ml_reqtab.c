/* ml_reqtab.c -- many requests in flight, late-reply suppression. */
#include "ml_int.h"

enum { SL_FREE = 0, SL_PENDING = 1, SL_LATE = 2, SL_CLOSED = 3 };

#define ID_SPACE 2821109907456ull /* 36^8 */

static uint64_t sat_add(uint64_t a, uint64_t b) { return (a > UINT64_MAX - b) ? UINT64_MAX : a + b; }

static uint64_t advance(ml_reqtab *t, uint64_t now)
{
    if (now > t->now) { t->now = now; }
    return t->now;
}

/* bubble/NODE of an address, the actor dropped; len 0 on a bad address. */
static size_t peer_key(const uint8_t *a, size_t n, uint8_t out[ML_MAX_ADDRESS + 1])
{
    ml_address ad;
    if (!a || ml_address_parse(a, n, &ad) != ML_OK) { return 0; }
    size_t o = 0;
    if (ad.bubble.len)
    {
        ml_copy(out, a + ad.bubble.off, ad.bubble.len);
        o = ad.bubble.len;
        out[o++] = '/';
    }
    ml_copy(out + o, a + ad.node.off, ad.node.len);
    o += ad.node.len;
    out[o] = 0;
    return o;
}

ml_status ml_reqtab_init(ml_reqtab *t, ml_slot *slots, size_t cap, const uint8_t *self, size_t self_len)
{
    if (!t || !slots || (!self && self_len)) { return ML_E_NULL; }
    if (cap < 1u || cap > (1u << 24) || cap > SIZE_MAX / sizeof(ml_slot)) { return ML_E_BADARG; }
    if (self_len > 0)
    {
        ml_address a;
        if (ml_address_parse(self, self_len, &a) != ML_OK || a.bubble.len || a.actor.len || self_len > ML_MAX_NODE)
        { return ML_E_ADDRESS; }
    }
    ml_zero(slots, cap * sizeof(ml_slot));
    ml_zero(t, sizeof *t);
    t->slots = slots;
    t->cap = (uint32_t)cap;
    t->self_len = (uint32_t)self_len;
    ml_copy(t->self, self, self_len);
    t->late_ms = ML_LATE_MS_DEFAULT;
    t->linger_ms = ML_LINGER_MS_DEFAULT;
    return ML_OK;
}

void ml_reqtab_set_lifetimes(ml_reqtab *t, uint64_t late_ms, uint64_t linger_ms)
{
    if (!t) { return; }
    t->late_ms = late_ms ? late_ms : ML_LATE_MS_DEFAULT;
    t->linger_ms = linger_ms ? linger_ms : ML_LINGER_MS_DEFAULT;
}

/* Index of the live slot holding id, or cap. */
static uint32_t find(const ml_reqtab *t, const uint8_t *id, size_t n)
{
    for (uint32_t i = 0; i < t->cap; i++)
    {
        const ml_slot *s = &t->slots[i];
        if (s->state != SL_FREE && ml_eq(s->id, s->id_len, id, n)) { return i; }
    }
    return t->cap;
}

static void sweep(ml_reqtab *t, uint64_t now)
{
    for (uint32_t i = 0; i < t->cap; i++)
    {
        ml_slot *s = &t->slots[i];
        /* a deadline of UINT64_MAX is "never" */
        if ((s->state == SL_LATE || s->state == SL_CLOSED) && s->deadline != UINT64_MAX && now >= s->deadline)
        { s->state = SL_FREE; }
    }
}

ml_status ml_reqtab_new_id(const ml_reqtab *t, uint64_t entropy, uint8_t out[ML_MAX_ID + 1])
{
    if (!t || !t->slots || !out) { return ML_E_NULL; }
    uint64_t base = entropy % ID_SPACE;
    for (uint64_t k = 0; k <= t->cap; k++)
    {
        uint64_t v = (base + k) % ID_SPACE;
        uint8_t id[ML_MAX_ID];
        for (size_t i = ML_MAX_ID; i > 0; i--)
        {
            unsigned d = (unsigned)(v % 36u);
            id[i - 1u] = (uint8_t)(d < 10u ? '0' + d : 'a' + (d - 10u));
            v /= 36u;
        }
        if (find(t, id, ML_MAX_ID) == t->cap)
        {
            ml_copy(out, id, ML_MAX_ID);
            out[ML_MAX_ID] = 0;
            return ML_OK;
        }
    }
    return ML_E_FULL;
}

/* A free slot: a free one, else the oldest CLOSED marker, else the oldest LATE one. */
static uint32_t take_slot(ml_reqtab *t)
{
    uint32_t best = t->cap;
    for (uint32_t i = 0; i < t->cap; i++)
    {
        if (t->slots[i].state == SL_FREE) { return i; }
    }
    for (uint32_t pass = 0; pass < 2; pass++)
    {
        uint32_t want = pass == 0 ? SL_CLOSED : SL_LATE;
        for (uint32_t i = 0; i < t->cap; i++)
        {
            const ml_slot *s = &t->slots[i];
            if (s->state == want && (best == t->cap || s->born < t->slots[best].born)) { best = i; }
        }
        if (best != t->cap) { t->evicted++; return best; }
    }
    return t->cap;
}

ml_status ml_reqtab_open(ml_reqtab *t, const uint8_t *id, size_t id_len, const uint8_t *to,
                        size_t to_len, uint32_t tag, uint64_t now, uint64_t timeout_ms,
                        uint32_t *slot_out)
{
    if (!t || !t->slots || (!id && id_len) || (!to && to_len)) { return ML_E_NULL; }
    if (!ml_valid_id(id, id_len)) { return ML_E_ID; }
    uint8_t key[ML_MAX_ADDRESS + 1];
    size_t kl = peer_key(to, to_len, key);
    if (kl == 0 || ml_address_is_all(to, to_len)) { return ML_E_ADDRESS; }
    if (timeout_ms == 0) { return ML_E_BADARG; }
    now = advance(t, now);
    sweep(t, now);
    if (find(t, id, id_len) != t->cap) { return ML_E_DUP; }
    uint32_t i = take_slot(t);
    if (i == t->cap) { return ML_E_FULL; }

    ml_slot *s = &t->slots[i];
    ml_zero(s, sizeof *s);
    s->state = SL_PENDING;
    s->tag = tag;
    ml_copy(s->id, id, id_len);
    s->id_len = (uint8_t)id_len;
    ml_copy(s->peer, key, kl);
    s->peer_len = (uint8_t)kl;
    s->timeout = timeout_ms;
    s->deadline = sat_add(now, timeout_ms);
    s->born = now;
    ml_stream_init(&s->stream);
    if (slot_out) { *slot_out = i; }
    return ML_OK;
}

ml_status ml_reqtab_retry(ml_reqtab *t, const uint8_t *id, size_t id_len, uint64_t now,
                         uint64_t timeout_ms)
{
    if (!t || !t->slots || (!id && id_len)) { return ML_E_NULL; }
    if (timeout_ms == 0) { return ML_E_BADARG; }
    now = advance(t, now);
    uint32_t i = find(t, id, id_len);
    if (i == t->cap || t->slots[i].state != SL_PENDING) { return ML_E_NOTFOUND; }
    ml_slot *s = &t->slots[i];
    s->timeout = timeout_ms;
    s->deadline = sat_add(now, timeout_ms);
    ml_stream_init(&s->stream);
    return ML_OK;
}

static void make_marker(ml_reqtab *t, ml_slot *s, uint32_t state, uint64_t now, uint64_t life)
{
    (void)t;
    s->state = state;
    s->deadline = sat_add(now, life);
    s->born = now;
}

ml_status ml_reqtab_cancel(ml_reqtab *t, const uint8_t *id, size_t id_len, uint64_t now)
{
    if (!t || !t->slots || (!id && id_len)) { return ML_E_NULL; }
    now = advance(t, now);
    uint32_t i = find(t, id, id_len);
    if (i == t->cap || t->slots[i].state != SL_PENDING) { return ML_E_NOTFOUND; }
    make_marker(t, &t->slots[i], SL_LATE, now, t->late_ms);
    return ML_OK;
}

ml_status ml_reqtab_feed(ml_reqtab *t, const uint8_t *buf, const ml_frame *f, uint64_t now, ml_match *m)
{
    if (!t || !t->slots || !buf || !f || !m) { return ML_E_NULL; }
    ml_zero(m, sizeof *m);
    m->kind = ML_M_NONE;
    if (!ml_span_ok(f->id, f->len) || !ml_span_ok(f->from, f->len) || !ml_span_ok(f->to, f->len) ||
        !ml_span_ok(f->verb, f->len) || f->id.len > ML_MAX_ID)
    { return ML_E_BADARG; }
    now = advance(t, now);

    switch (ml_verb_of(buf, f))
    {
    case ML_VB_OK: case ML_VB_ERR: case ML_VB_MORE: case ML_VB_END: break;
    default: return ML_OK; /* not a reply: not for the table */
    }

    if (t->self_len > 0)
    {
        ml_address to;
        if (ml_address_parse(buf + f->to.off, f->to.len, &to) != ML_OK ||
            !ml_eq(buf + f->to.off + to.node.off, to.node.len, t->self, t->self_len))
        { return ML_OK; }
    }
    sweep(t, now);
    uint32_t i = find(t, buf + f->id.off, f->id.len);
    if (i == t->cap) { return ML_OK; }
    ml_slot *s = &t->slots[i];

    uint8_t key[ML_MAX_ADDRESS + 1];
    size_t kl = peer_key(buf + f->from.off, f->from.len, key);
    if (kl == 0 || !ml_eq(key, kl, s->peer, s->peer_len)) { m->kind = ML_M_STRAY; return ML_OK; }

    if (s->state != SL_PENDING)
    {
        m->kind = ML_M_SUPPRESS; /* a marker is never spent */
        return ML_OK;
    }

    m->slot = i;
    m->tag = s->tag;
    ml_stream_event ev;
    uint32_t seq = 0;
    ml_status st = ml_stream_feed(&s->stream, buf, f, &ev, &seq);
    if (st != ML_OK) { return st; }
    m->event = (uint32_t)ev;
    m->seq = seq;
    switch (ev)
    {
    case ML_SE_PART:
        s->deadline = sat_add(now, s->timeout);
        m->kind = ML_M_PROGRESS;
        break;
    case ML_SE_VIOLATION:
        m->violation = s->stream.violation;
        t->voided++;
        make_marker(t, s, SL_LATE, now, t->late_ms);
        m->kind = ML_M_VOID;
        break;
    default: /* SINGLE, END, ERROR */
        make_marker(t, s, SL_CLOSED, now, t->linger_ms);
        m->kind = ML_M_DONE;
        break;
    }
    return ML_OK;
}

ml_status ml_reqtab_expire(ml_reqtab *t, uint64_t now, ml_expired *out, size_t cap, size_t *n)
{
    if (!t || !t->slots || (!out && cap)) { return ML_E_NULL; }
    now = advance(t, now);
    size_t k = 0;
    while (k < cap)
    {
        uint32_t best = t->cap;
        for (uint32_t i = 0; i < t->cap; i++)
        {
            const ml_slot *s = &t->slots[i];
            if (s->state == SL_PENDING && s->deadline != UINT64_MAX && s->deadline <= now &&
                (best == t->cap || s->deadline < t->slots[best].deadline))
            { best = i; }
        }
        if (best == t->cap) { break; }
        ml_slot *s = &t->slots[best];
        out[k].tag = s->tag;
        out[k].id_len = s->id_len;
        ml_zero(out[k].id, sizeof out[k].id);
        ml_copy(out[k].id, s->id, s->id_len);
        make_marker(t, s, SL_LATE, now, t->late_ms);
        k++;
    }
    sweep(t, now);
    if (n) { *n = k; }
    return ML_OK;
}

uint64_t ml_reqtab_next_deadline(const ml_reqtab *t)
{
    uint64_t best = UINT64_MAX;
    if (!t || !t->slots) { return best; }
    for (uint32_t i = 0; i < t->cap; i++)
    {
        if (t->slots[i].state == SL_PENDING && t->slots[i].deadline < best) { best = t->slots[i].deadline; }
    }
    return best;
}

void ml_reqtab_counts(const ml_reqtab *t, uint32_t *pending, uint32_t *markers)
{
    uint32_t p = 0, m = 0;
    if (t && t->slots)
    {
        for (uint32_t i = 0; i < t->cap; i++)
        {
            if (t->slots[i].state == SL_PENDING) { p++; }
            else if (t->slots[i].state != SL_FREE) { m++; }
        }
    }
    if (pending) { *pending = p; }
    if (markers) { *markers = m; }
}
