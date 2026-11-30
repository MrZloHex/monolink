/* rt_check.h -- invariants of ml_reqtab, shared by the unit test and the fuzz target.
 * Hosted code. Every check returns 0 when it holds; a failure prints why. */
#ifndef RT_CHECK_H
#define RT_CHECK_H
#include <stdio.h>
#include <string.h>
#include "../monolink.h"

#define RT_FAIL(...) do { fprintf(stderr, "rt invariant: " __VA_ARGS__); fputc('\n', stderr); return 1; } while (0)

static inline int rt_invariants(const ml_reqtab *t)
{
    uint32_t pend = 0, mark = 0;
    for (uint32_t i = 0; i < t->cap; i++)
    {
        const ml_slot *s = &t->slots[i];
        if (s->state > 3) { RT_FAIL("slot %u state %u", i, s->state); }
        if (s->state == 0) { continue; }
        if (s->id_len < 1 || s->id_len > ML_MAX_ID) { RT_FAIL("slot %u id_len %u", i, s->id_len); }
        for (unsigned k = 0; k < s->id_len; k++)
        {
            uint8_t c = s->id[k];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) { RT_FAIL("slot %u id byte %u", i, c); }
        }
        if (s->peer_len < 1 || s->peer_len > ML_MAX_ADDRESS) { RT_FAIL("slot %u peer_len %u", i, s->peer_len); }
        if (ml_address_parse(s->peer, s->peer_len, NULL) != ML_OK) { RT_FAIL("slot %u peer not an address", i); }
        for (uint32_t j = i + 1; j < t->cap; j++)
        {
            const ml_slot *o = &t->slots[j];
            if (o->state != 0 && o->id_len == s->id_len && memcmp(o->id, s->id, s->id_len) == 0)
            { RT_FAIL("slots %u and %u share id %.*s", i, j, (int)s->id_len, s->id); }
        }
        if (s->state == 1)
        {
            pend++;
            if (s->timeout == 0) { RT_FAIL("pending slot %u with timeout 0", i); }
            if (s->stream.state > 3 || s->stream.seen > ML_MAX_MORE) { RT_FAIL("slot %u stream state", i); }
            if (s->stream.state == 2 || s->stream.state == 3) { RT_FAIL("pending slot %u holds a finished stream", i); }
        }
        else { mark++; }
    }
    if (pend + mark > t->cap) { RT_FAIL("more live slots than slots"); }
    uint32_t p2, m2;
    ml_reqtab_counts(t, &p2, &m2);
    if (p2 != pend || m2 != mark) { RT_FAIL("counts disagree"); }
    return 0;
}

static inline const ml_slot *rt_find(const ml_reqtab *t, const uint8_t *id, size_t n)
{
    for (uint32_t i = 0; i < t->cap; i++)
    {
        const ml_slot *s = &t->slots[i];
        if (s->state != 0 && s->id_len == n && memcmp(s->id, id, n) == 0) { return s; }
    }
    return NULL;
}

/* A copy of every slot, to compare before and after an operation. */
typedef struct { ml_slot s[64]; uint32_t cap; uint64_t now; } rt_snap;

static inline void rt_take(rt_snap *o, const ml_reqtab *t)
{
    o->cap = t->cap > 64 ? 64 : t->cap;
    memcpy(o->s, t->slots, o->cap * sizeof(ml_slot));
    o->now = t->now;
}

/* Pending slots are identical (id, tag, deadline, stream progress) in a and b. */
static inline int rt_same_pending(const rt_snap *a, const rt_snap *b)
{
    for (uint32_t i = 0; i < a->cap; i++)
    {
        const ml_slot *x = &a->s[i], *y = &b->s[i];
        if ((x->state == 1) != (y->state == 1)) { return 0; }
        if (x->state == 1 && (x->id_len != y->id_len || memcmp(x->id, y->id, x->id_len) || x->tag != y->tag ||
                              x->deadline != y->deadline || x->stream.seen != y->stream.seen))
        { return 0; }
    }
    return 1;
}
#endif
