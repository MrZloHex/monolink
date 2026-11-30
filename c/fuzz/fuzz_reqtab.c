/* the request table driven by arbitrary operation sequences, invariants checked after each */
#include "fuzz_common.h"
#include "../test/rt_check.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static ml_slot slots[6];
    ml_reqtab t;
    cur c = { data, size };
    size_t cap = 1 + cu8(&c) % 6;
    int has_self = cu8(&c) & 1;
    if (ml_reqtab_init(&t, slots, cap, (const uint8_t *)"ME", has_self ? 2u : 0u) != ML_OK) { return 0; }
    if (cu8(&c) & 1) { ml_reqtab_set_lifetimes(&t, 50 + cu8(&c), 5 + cu8(&c)); }
    static const char *ids[] = { "a", "b", "c", "d1", "e", "zz" };
    static const char *peers[] = { "SRV", "SRV.x", "dom/SRV", "OTHER", "ALL", "x" };
    uint64_t now = 0;
    while (c.n >= 4)
    {
        uint8_t op = cu8(&c) % 8, a = cu8(&c), b = cu8(&c), d = cu8(&c);
        uint64_t step = (uint64_t)b * (uint64_t)((d & 3) + 1);
        now = (a & 0x80) ? (now > step ? now - step : 0) : now + step;
        if ((a & 0x70) == 0x70) { now = UINT64_MAX - (d & 7); }
        const char *id = ids[a % 6];
        rt_snap before, after; rt_take(&before, &t);
        switch (op)
        {
        case 0: case 1:
        {
            const char *pe = peers[b % 6];
            uint8_t gen[9];
            const uint8_t *idp = (const uint8_t *)id; size_t idn = strlen(id);
            if (d & 0x80) { MUST(ml_reqtab_new_id(&t, ((uint64_t)a << 8) | b, gen) == ML_OK); MUST(!rt_find(&t, gen, 8)); idp = gen; idn = 8; }
            ml_status s = ml_reqtab_open(&t, idp, idn, (const uint8_t *)pe, strlen(pe), d, now, (d & 0x40) ? UINT64_MAX : 1u + d, NULL);
            if (s == ML_OK) { const ml_slot *sl = rt_find(&t, idp, idn); MUST(sl && sl->state == 1); }
            else { rt_take(&after, &t); MUST(rt_same_pending(&before, &after)); }
            break;
        }
        case 2: case 3: case 4:
        {
            static const char *vs[] = { "MORE", "END", "OK", "ERR", "MORE", "MORE", "PUB", "GET" };
            const char *v = vs[d % 8], *from = peers[b % 6];
            const char *to = (d & 0x20) ? "OTHERME" : "ME";
            char w[128];
            if (!strcmp(v, "MORE")) { snprintf(w, sizeof w, "2:%s:%s:%s:MORE:X:%u:p", id, from, to, 1u + (unsigned)(a & 3)); }
            else if (!strcmp(v, "END")) { snprintf(w, sizeof w, "2:%s:%s:%s:END:X:%u", id, from, to, 1u + (unsigned)(a & 3)); }
            else { snprintf(w, sizeof w, "2:%s:%s:%s:%s:X", id, from, to, v); }
            ml_frame f; ml_match m;
            if (ml_parse((const uint8_t *)w, strlen(w), 0, 0, &f) != ML_OK) { break; }
            const ml_slot *was = rt_find(&t, (const uint8_t *)id, strlen(id));
            uint32_t ws = was ? was->state : 0;
            MUST(ml_reqtab_feed(&t, (const uint8_t *)w, &f, now, &m) == ML_OK);
            const ml_slot *is = rt_find(&t, (const uint8_t *)id, strlen(id));
            switch (m.kind)
            {
            case ML_M_PROGRESS: MUST(ws == 1 && is && is->state == 1); break;
            case ML_M_DONE: MUST(ws == 1 && is && is->state == 3); break;
            case ML_M_VOID: MUST(ws == 1 && is && is->state == 2); break;
            case ML_M_SUPPRESS: MUST(ws >= 2 && is && is->state == ws); break;
            case ML_M_STRAY: MUST(ws >= 1); break;
            case ML_M_NONE: break;
            default: MUST(0);
            }
            break;
        }
        case 5:
        {
            ml_expired ex[6]; size_t n = 0;
            uint64_t prev = t.now;
            MUST(ml_reqtab_expire(&t, now, ex, 1 + (b % 6), &n) == ML_OK);
            MUST(t.now >= prev && n <= 6);
            for (size_t i = 0; i < n; i++) { const ml_slot *s = rt_find(&t, ex[i].id, ex[i].id_len); MUST(s && s->state == 2); }
            break;
        }
        case 6: ml_reqtab_cancel(&t, (const uint8_t *)id, strlen(id), now); break;
        default: ml_reqtab_retry(&t, (const uint8_t *)id, strlen(id), now, 1u + d); break;
        }
        MUST(rt_invariants(&t) == 0);
        MUST(ml_reqtab_next_deadline(&t) >= 0);
    }
    return 0;
}
