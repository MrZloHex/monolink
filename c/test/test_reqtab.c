/* Unit tests: the request table. */
#include "t.h"
#include "rt_check.h"

static ml_frame F;
static ml_status parse(const char *w) { return ml_parse(U(w), strlen(w), 0, 0, &F); }

static ml_match feedw(ml_reqtab *t, const char *w, uint64_t now)
{
    ml_match m;
    CHECK_ST(parse(w), ML_OK);
    CHECK_ST(ml_reqtab_feed(t, U(w), &F, now, &m), ML_OK);
    CHECK(rt_invariants(t) == 0);
    return m;
}

static ml_status open_(ml_reqtab *t, const char *id, const char *to, uint32_t tag, uint64_t now, uint64_t to_ms)
{
    ml_status s = ml_reqtab_open(t, U(id), strlen(id), U(to), strlen(to), tag, now, to_ms, NULL);
    CHECK(rt_invariants(t) == 0);
    return s;
}

#define W 4
static ml_slot slots[8];
static ml_reqtab tab;
static void init(size_t cap, const char *self)
{
    CHECK_ST(ml_reqtab_init(&tab, slots, cap, U(self), strlen(self)), ML_OK);
}

static void t_basic(void)
{
    GROUP("reqtab basic");
    init(W, "ME");
    CHECK_ST(open_(&tab, "a1", "SRV", 7, 1000, 500), ML_OK);
    CHECK_ST(open_(&tab, "a2", "dom/OTHER", 8, 1000, 500), ML_OK);
    ml_match m = feedw(&tab, "2:a1:SRV:ME:OK:X:1", 1100);
    CHECK_U(m.kind, ML_M_DONE); CHECK_U(m.event, ML_SE_SINGLE); CHECK_U(m.tag, 7);
    /* answered requests are remembered: a duplicate reply is swallowed, not delivered or spent */
    m = feedw(&tab, "2:a1:SRV:ME:OK:X:1", 1200);  CHECK_U(m.kind, ML_M_SUPPRESS);
    m = feedw(&tab, "2:a1:SRV:ME:OK:X:1", 1200);  CHECK_U(m.kind, ML_M_SUPPRESS);
    /* unknown id, wrong destination, non-replies */
    m = feedw(&tab, "2:zz:SRV:ME:OK:X:1", 1100);  CHECK_U(m.kind, ML_M_NONE);
    m = feedw(&tab, "2:a2:OTHER:OTHERME:OK:X:1", 1100); CHECK_U(m.kind, ML_M_NONE);
    m = feedw(&tab, "2:a2:SRV:ME:PUB:X:1", 1100); CHECK_U(m.kind, ML_M_NONE);
    m = feedw(&tab, "2:a2:SRV:ME:GET:X", 1100);   CHECK_U(m.kind, ML_M_NONE);
    m = feedw(&tab, "2:a2:SRV:ALL:OK:X", 1100);   CHECK_U(m.kind, ML_M_NONE);
    /* a2 was sent to dom/OTHER: a reply from SRV, or from this bubble's OTHER, is a stray */
    m = feedw(&tab, "2:a2:SRV:ME:OK:X:1", 1100);  CHECK_U(m.kind, ML_M_STRAY);
    m = feedw(&tab, "2:a2:OTHER:ME:OK:X:1", 1100); CHECK_U(m.kind, ML_M_STRAY);
    m = feedw(&tab, "2:a2:dom/OTHER:ME:OK:X:1", 1100); CHECK_U(m.kind, ML_M_DONE); CHECK_U(m.tag, 8);
    /* the actor of the replying node does not matter, nor of the addressee */
    CHECK_ST(open_(&tab, "b1", "SRV.mzh", 1, 2000, 100), ML_OK);
    m = feedw(&tab, "2:b1:SRV.other:ME.mzh:OK:X:1", 2010); CHECK_U(m.kind, ML_M_DONE);
    /* an ERR completes */
    CHECK_ST(open_(&tab, "b2", "SRV", 2, 2000, 100), ML_OK);
    m = feedw(&tab, "2:b2:SRV:ME:ERR:BUSY:x", 2010); CHECK_U(m.kind, ML_M_DONE); CHECK_U(m.event, ML_SE_ERROR);

    /* argument errors */
    init(W, "ME");
    CHECK_ST(open_(&tab, "", "SRV", 0, 0, 1), ML_E_ID);
    CHECK_ST(open_(&tab, "A", "SRV", 0, 0, 1), ML_E_ID);
    CHECK_ST(open_(&tab, "123456789", "SRV", 0, 0, 1), ML_E_ID);
    CHECK_ST(open_(&tab, "a", "srv", 0, 0, 1), ML_E_ADDRESS);
    CHECK_ST(open_(&tab, "a", "", 0, 0, 1), ML_E_ADDRESS);
    CHECK_ST(open_(&tab, "a", "ALL", 0, 0, 1), ML_E_ADDRESS);
    CHECK_ST(open_(&tab, "a", "SRV", 0, 0, 0), ML_E_BADARG);
    CHECK_ST(ml_reqtab_open(&tab, NULL, 1, U("SRV"), 3, 0, 0, 1, NULL), ML_E_NULL);
    CHECK_ST(ml_reqtab_open(NULL, U("a"), 1, U("SRV"), 3, 0, 0, 1, NULL), ML_E_NULL);
    CHECK_ST(ml_reqtab_init(&tab, NULL, 4, U("ME"), 2), ML_E_NULL);
    CHECK_ST(ml_reqtab_init(&tab, slots, 0, U("ME"), 2), ML_E_BADARG);
    CHECK_ST(ml_reqtab_init(&tab, slots, (1u << 24) + 1u, U("ME"), 2), ML_E_BADARG);
    CHECK_ST(ml_reqtab_init(&tab, slots, 4, U("me"), 2), ML_E_ADDRESS);
    CHECK_ST(ml_reqtab_init(&tab, slots, 4, U("ME.x"), 4), ML_E_ADDRESS);
    CHECK_ST(ml_reqtab_init(&tab, slots, 4, U("d/ME"), 4), ML_E_ADDRESS);
    CHECK_ST(ml_reqtab_init(&tab, slots, 4, NULL, 0), ML_OK);
    uint32_t p, k;
    ml_reqtab_counts(&tab, &p, &k); CHECK_U(p, 0); CHECK_U(k, 0);
}

static void t_ids_and_collisions(void)
{
    GROUP("reqtab ids");
    init(W, "ME");
    CHECK_ST(open_(&tab, "a1", "SRV", 0, 100, 1000), ML_OK);
    CHECK_ST(open_(&tab, "a1", "SRV", 0, 100, 1000), ML_E_DUP);
    CHECK_ST(open_(&tab, "a1", "OTHER", 0, 100, 1000), ML_E_DUP);     /* same id, other peer: still a clash */
    ml_expired ex[4]; size_t n;
    CHECK_ST(ml_reqtab_expire(&tab, 1100, ex, 4, &n), ML_OK);
    CHECK_U(n, 1);
    CHECK_ST(open_(&tab, "a1", "SRV", 0, 1100, 1000), ML_E_DUP);     /* late-marked: not reusable */
    /* ... until the marker is gone */
    CHECK_ST(open_(&tab, "a1", "SRV", 0, 1100 + ML_LATE_MS_DEFAULT, 1000), ML_OK);

    /* completed ids linger, then go */
    init(W, "ME");
    CHECK_ST(open_(&tab, "c1", "SRV", 0, 0, 1000), ML_OK);
    feedw(&tab, "2:c1:SRV:ME:OK:X", 10);
    CHECK_ST(open_(&tab, "c1", "SRV", 0, 20, 1000), ML_E_DUP);
    CHECK_ST(open_(&tab, "c1", "SRV", 0, 10 + ML_LINGER_MS_DEFAULT - 1, 1000), ML_E_DUP);
    CHECK_ST(open_(&tab, "c1", "SRV", 0, 10 + ML_LINGER_MS_DEFAULT, 1000), ML_OK);
    ml_reqtab_set_lifetimes(&tab, 5000, 7);
    CHECK_U(tab.late_ms, 5000); CHECK_U(tab.linger_ms, 7);
    ml_reqtab_set_lifetimes(&tab, 0, 0);
    CHECK_U(tab.late_ms, ML_LATE_MS_DEFAULT);

    /* new_id: format, entropy dependence, never an id in use */
    init(8, "ME");
    uint8_t id[9];
    CHECK_ST(ml_reqtab_new_id(&tab, 0, id), ML_OK);
    CHECK(memcmp(id, "00000000", 9) == 0);
    CHECK_ST(ml_reqtab_new_id(&tab, 35, id), ML_OK);   CHECK(memcmp(id, "0000000z", 9) == 0);
    CHECK_ST(ml_reqtab_new_id(&tab, 36, id), ML_OK);   CHECK(memcmp(id, "00000010", 9) == 0);
    CHECK_ST(ml_reqtab_new_id(&tab, UINT64_MAX, id), ML_OK);
    CHECK(ml_valid_id(id, 8) && id[8] == 0);
    /* 36^8 wraps: entropy = 36^8 - 1 is "zzzzzzzz", 36^8 is "00000000" */
    CHECK_ST(ml_reqtab_new_id(&tab, 2821109907455ull, id), ML_OK);  CHECK(memcmp(id, "zzzzzzzz", 9) == 0);
    CHECK_ST(ml_reqtab_new_id(&tab, 2821109907456ull, id), ML_OK);  CHECK(memcmp(id, "00000000", 9) == 0);
    /* collisions are stepped over: occupy the first 5 candidates (some pending, some late, some closed) */
    for (int i = 0; i < 5; i++)
    {
        char c[9]; snprintf(c, sizeof c, "0000000%c", '0' + i);
        CHECK_ST(open_(&tab, c, "SRV", (uint32_t)i, 0, 10), ML_OK);
    }
    ml_reqtab_cancel(&tab, U("00000001"), 8, 1);
    feedw(&tab, "2:00000002:SRV:ME:OK:X", 1);
    CHECK_ST(ml_reqtab_new_id(&tab, 0, id), ML_OK);
    CHECK(memcmp(id, "00000005", 9) == 0);
    /* 2^64-1 mod 36^8 steps too */
    CHECK_ST(ml_reqtab_new_id(NULL, 0, id), ML_E_NULL);
    CHECK_ST(ml_reqtab_new_id(&tab, 0, NULL), ML_E_NULL);
    /* a table of 8 slots always finds one, even full of markers */
    init(8, "ME");
    for (int i = 0; i < 8; i++)
    {
        char c[9]; snprintf(c, sizeof c, "0000000%c", '0' + i);
        open_(&tab, c, "SRV", 0, 0, 10);
    }
    CHECK_ST(ml_reqtab_new_id(&tab, 0, id), ML_OK);
    CHECK(memcmp(id, "00000008", 9) == 0);
}

static void t_window_and_eviction(void)
{
    GROUP("reqtab window");
    init(W, "ME");
    for (int i = 0; i < W; i++)
    {
        char c[3] = { 'a', (char)('0' + i), 0 };
        CHECK_ST(open_(&tab, c, "SRV", (uint32_t)i, 100, 1000), ML_OK);
    }
    /* a full window of pending requests: BUSY, and nothing is disturbed */
    rt_snap before, after;
    rt_take(&before, &tab);
    CHECK_ST(open_(&tab, "zz", "SRV", 99, 100, 1000), ML_E_FULL);
    rt_take(&after, &tab);
    CHECK(rt_same_pending(&before, &after));
    /* answer one: the room is a CLOSED marker, which gives way */
    feedw(&tab, "2:a2:SRV:ME:OK:X", 110);
    CHECK_ST(open_(&tab, "zz", "SRV", 99, 120, 1000), ML_OK);
    CHECK_U(tab.evicted, 1);
    CHECK(rt_find(&tab, U("a2"), 2) == NULL);

    /* CLOSED goes before LATE, oldest first; PENDING never */
    init(W, "ME");
    open_(&tab, "l1", "SRV", 1, 0, 1000);
    open_(&tab, "l2", "SRV", 2, 0, 1000);
    open_(&tab, "c1", "SRV", 3, 0, 1000);
    open_(&tab, "p1", "SRV", 4, 0, 1000);
    ml_reqtab_cancel(&tab, U("l1"), 2, 10);
    ml_reqtab_cancel(&tab, U("l2"), 2, 11);
    feedw(&tab, "2:c1:SRV:ME:OK:X", 20);
    CHECK_ST(open_(&tab, "n1", "SRV", 5, 30, 1000), ML_OK);
    CHECK(rt_find(&tab, U("c1"), 2) == NULL);             /* the closed one was taken */
    CHECK(rt_find(&tab, U("l1"), 2) && rt_find(&tab, U("l2"), 2));
    CHECK_ST(open_(&tab, "n2", "SRV", 6, 31, 1000), ML_OK);
    CHECK(rt_find(&tab, U("l1"), 2) == NULL);             /* then the oldest late one */
    CHECK(rt_find(&tab, U("l2"), 2) != NULL);
    CHECK_ST(open_(&tab, "n3", "SRV", 7, 32, 1000), ML_OK);
    CHECK_ST(open_(&tab, "n4", "SRV", 8, 33, 1000), ML_E_FULL);
    CHECK_U(tab.evicted, 3);

    /* a window of one */
    init(1, "ME");
    CHECK_ST(open_(&tab, "a", "SRV", 0, 0, 10), ML_OK);
    CHECK_ST(open_(&tab, "b", "SRV", 0, 0, 10), ML_E_FULL);
    feedw(&tab, "2:a:SRV:ME:OK:X", 1);
    CHECK_ST(open_(&tab, "b", "SRV", 0, 2, 10), ML_OK);
}

static void t_late_stream(void)
{
    GROUP("reqtab late stream");
    init(W, "ME");
    CHECK_ST(open_(&tab, "q1", "SRV", 5, 0, 100), ML_OK);
    ml_expired ex[2]; size_t n;
    CHECK_ST(ml_reqtab_expire(&tab, 100, ex, 2, &n), ML_OK);
    CHECK_U(n, 1); CHECK_U(ex[0].tag, 5); CHECK(bytes_eq(ex[0].id, ex[0].id_len, U("q1"), 2));
    /* a whole late stream, MORE... END, is swallowed -- the first frame does not spend the marker */
    char w[64];
    for (unsigned i = 1; i <= 64; i++)
    {
        snprintf(w, sizeof w, "2:q1:SRV:ME:MORE:X:%u:secret", i);
        ml_match m = feedw(&tab, w, 200 + i);
        CHECK_U(m.kind, ML_M_SUPPRESS);
    }
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:END:X:64", 300).kind, ML_M_SUPPRESS);
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:OK:X:1", 301).kind, ML_M_SUPPRESS);      /* duplicate and later frames too */
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:ERR:BUSY", 302).kind, ML_M_SUPPRESS);
    /* an unrelated sender with the id neither consumes it nor is delivered */
    CHECK_U(feedw(&tab, "2:q1:EVIL:ME:OK:X:1", 303).kind, ML_M_STRAY);
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:OK:X:1", 304).kind, ML_M_SUPPRESS);
    /* and it is forgotten after its lifetime, not before; it is NOT extended by traffic */
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:OK:X:1", 100 + ML_LATE_MS_DEFAULT - 1).kind, ML_M_SUPPRESS);
    CHECK_U(feedw(&tab, "2:q1:SRV:ME:OK:X:1", 100 + ML_LATE_MS_DEFAULT).kind, ML_M_NONE);
    uint32_t p, k;
    ml_reqtab_counts(&tab, &p, &k); CHECK_U(k, 0);

    /* cancel makes a late marker too */
    init(W, "ME");
    open_(&tab, "q2", "SRV", 0, 0, 100);
    CHECK_ST(ml_reqtab_cancel(&tab, U("q2"), 2, 5), ML_OK);
    CHECK_ST(ml_reqtab_cancel(&tab, U("q2"), 2, 5), ML_E_NOTFOUND);
    CHECK_ST(ml_reqtab_cancel(&tab, U("nope"), 4, 5), ML_E_NOTFOUND);
    CHECK_U(feedw(&tab, "2:q2:SRV:ME:MORE:X:1:a", 6).kind, ML_M_SUPPRESS);
    CHECK_ST(ml_reqtab_expire(&tab, 1000, ex, 2, &n), ML_OK); CHECK_U(n, 0);   /* cancelled: never reported expired */

    /* a void stream: the asker hears once, and the rest of it is swallowed */
    init(W, "ME");
    open_(&tab, "v1", "SRV", 9, 0, 1000);
    CHECK_U(feedw(&tab, "2:v1:SRV:ME:MORE:X:1:a", 10).kind, ML_M_PROGRESS);
    ml_match m = feedw(&tab, "2:v1:SRV:ME:MORE:X:3:c", 11);
    CHECK_U(m.kind, ML_M_VOID); CHECK_U(m.violation, ML_VI_GAP); CHECK_U(m.tag, 9);
    CHECK_U(tab.voided, 1);
    CHECK_U(feedw(&tab, "2:v1:SRV:ME:MORE:X:2:b", 12).kind, ML_M_SUPPRESS);
    CHECK_U(feedw(&tab, "2:v1:SRV:ME:END:X:3", 13).kind, ML_M_SUPPRESS);
    CHECK_ST(ml_reqtab_expire(&tab, 5000, ex, 2, &n), ML_OK); CHECK_U(n, 0);   /* the asker was already told */

    /* a completed stream: frames after END are swallowed for the linger time */
    init(W, "ME");
    open_(&tab, "s1", "SRV", 3, 0, 1000);
    CHECK_U(feedw(&tab, "2:s1:SRV:ME:MORE:X:1:a", 1).kind, ML_M_PROGRESS);
    CHECK_U(feedw(&tab, "2:s1:SRV:ME:MORE:X:2:b", 2).kind, ML_M_PROGRESS);
    m = feedw(&tab, "2:s1:SRV:ME:END:X:2", 3);
    CHECK_U(m.kind, ML_M_DONE); CHECK_U(m.event, ML_SE_END); CHECK_U(m.seq, 2);
    CHECK_U(feedw(&tab, "2:s1:SRV:ME:MORE:X:3:c", 4).kind, ML_M_SUPPRESS);
}

static void t_timeouts(void)
{
    GROUP("reqtab time");
    init(W, "ME");
    ml_expired ex[W]; size_t n;
    open_(&tab, "t0", "SRV", 0, 50, 100);    /* due 150 */
    open_(&tab, "t3", "SRV", 3, 100, 300);   /* due 400 */
    open_(&tab, "t1", "SRV", 1, 100, 100);   /* due 200 */
    open_(&tab, "t2", "SRV", 2, 100, 100);   /* due 200 */
    CHECK_U(ml_reqtab_next_deadline(&tab), 150);
    CHECK_ST(ml_reqtab_expire(&tab, 149, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_ST(ml_reqtab_expire(&tab, 150, ex, W, &n), ML_OK); CHECK_U(n, 1); CHECK_U(ex[0].tag, 0);
    CHECK_U(ml_reqtab_next_deadline(&tab), 200);
    /* ordering: by deadline, ties by slot; and the cap per call leaves the rest pending */
    CHECK_ST(ml_reqtab_expire(&tab, 1000, ex, 1, &n), ML_OK); CHECK_U(n, 1); CHECK_U(ex[0].tag, 1);
    CHECK_ST(ml_reqtab_expire(&tab, 1000, ex, W, &n), ML_OK); CHECK_U(n, 2); CHECK_U(ex[0].tag, 2); CHECK_U(ex[1].tag, 3);
    CHECK_ST(ml_reqtab_expire(&tab, 1000, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_U(ml_reqtab_next_deadline(&tab), UINT64_MAX);
    CHECK_ST(ml_reqtab_expire(&tab, 1000, NULL, 0, &n), ML_OK);
    CHECK_ST(ml_reqtab_expire(&tab, 1000, NULL, 1, &n), ML_E_NULL);

    /* each MORE restarts the timeout; END and a single OK end it */
    init(W, "ME");
    open_(&tab, "m1", "SRV", 1, 0, 100);
    CHECK_U(feedw(&tab, "2:m1:SRV:ME:MORE:X:1:a", 90).kind, ML_M_PROGRESS);    /* due 190 */
    CHECK_ST(ml_reqtab_expire(&tab, 150, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_U(ml_reqtab_next_deadline(&tab), 190);
    CHECK_U(feedw(&tab, "2:m1:SRV:ME:MORE:X:2:a", 180).kind, ML_M_PROGRESS);   /* due 280 */
    CHECK_ST(ml_reqtab_expire(&tab, 279, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_ST(ml_reqtab_expire(&tab, 280, ex, W, &n), ML_OK); CHECK_U(n, 1);
    /* a timed-out stream's remaining parts are late */
    CHECK_U(feedw(&tab, "2:m1:SRV:ME:MORE:X:3:a", 290).kind, ML_M_SUPPRESS);

    /* the clock going backwards is ignored: no early expiry, no longer wait */
    init(W, "ME");
    open_(&tab, "b1", "SRV", 1, 1000, 100);       /* due 1100 */
    CHECK_ST(ml_reqtab_expire(&tab, 10, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_U(tab.now, 1000);
    open_(&tab, "b2", "SRV", 2, 5, 100);          /* "now" is clamped to 1000: due 1100, not 105 */
    CHECK_U(ml_reqtab_next_deadline(&tab), 1100);
    CHECK_ST(ml_reqtab_expire(&tab, 1099, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_ST(ml_reqtab_expire(&tab, 0, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_ST(ml_reqtab_expire(&tab, 1100, ex, W, &n), ML_OK); CHECK_U(n, 2);

    /* deadlines saturate rather than wrap */
    init(W, "ME");
    open_(&tab, "s1", "SRV", 1, UINT64_MAX - 5, 100);
    CHECK_U(ml_reqtab_next_deadline(&tab), UINT64_MAX);
    open_(&tab, "s2", "SRV", 2, 10, UINT64_MAX);
    CHECK_U(tab.now, UINT64_MAX - 5);              /* the clock had already been there */
    init(W, "ME");
    open_(&tab, "s2", "SRV", 2, 10, UINT64_MAX);
    CHECK_U(ml_reqtab_next_deadline(&tab), UINT64_MAX);
    CHECK_ST(ml_reqtab_expire(&tab, UINT64_MAX - 1, ex, W, &n), ML_OK); CHECK_U(n, 0);
    CHECK_ST(ml_reqtab_expire(&tab, UINT64_MAX, ex, W, &n), ML_OK); CHECK_U(n, 0);   /* UINT64_MAX means never */
    /* an answered request at the end of time lingers to the end of time */
    CHECK_U(feedw(&tab, "2:s2:SRV:ME:OK:X", UINT64_MAX).kind, ML_M_DONE);
    CHECK_U(feedw(&tab, "2:s2:SRV:ME:OK:X", UINT64_MAX).kind, ML_M_SUPPRESS);

    /* retry: same id, deadline re-armed, stream progress forgotten */
    init(W, "ME");
    open_(&tab, "r1", "SRV", 1, 0, 100);
    feedw(&tab, "2:r1:SRV:ME:MORE:X:1:a", 50);
    CHECK_ST(ml_reqtab_retry(&tab, U("r1"), 2, 60, 100), ML_OK);
    CHECK_U(ml_reqtab_next_deadline(&tab), 160);
    CHECK_U(feedw(&tab, "2:r1:SRV:ME:MORE:X:1:a", 70).kind, ML_M_PROGRESS);   /* seq 1 is next again */
    CHECK_ST(ml_reqtab_retry(&tab, U("r1"), 2, 60, 0), ML_E_BADARG);
    CHECK_ST(ml_reqtab_retry(&tab, U("nope"), 4, 60, 10), ML_E_NOTFOUND);
    ml_reqtab_cancel(&tab, U("r1"), 2, 80);
    CHECK_ST(ml_reqtab_retry(&tab, U("r1"), 2, 90, 10), ML_E_NOTFOUND);       /* a late id is not revived */
}

static void t_hub_mode(void)
{
    GROUP("reqtab hub mode");
    /* no self: `to` is not checked (the hub keeps a table per asker) */
    CHECK_ST(ml_reqtab_init(&tab, slots, W, NULL, 0), ML_OK);
    open_(&tab, "h1", "SRV", 1, 0, 100);
    CHECK_U(feedw(&tab, "2:h1:SRV:WHOEVER.x:OK:X", 1).kind, ML_M_DONE);
    /* with self, a reply to somebody else is not ours */
    init(W, "ME");
    open_(&tab, "h2", "SRV", 1, 0, 100);
    CHECK_U(feedw(&tab, "2:h2:SRV:YOU:OK:X", 1).kind, ML_M_NONE);
    CHECK_U(feedw(&tab, "2:h2:SRV:ME.x:OK:X", 1).kind, ML_M_DONE);
}

/* a randomized walk: any operation order keeps the invariants, and results agree with the table */
static void t_random_walk(void)
{
    GROUP("reqtab random");
    uint64_t st = 99;
    static ml_slot big[8];
    long ops = 0;
    for (int run = 0; run < 400; run++)
    {
        ml_reqtab_init(&tab, big, 1 + rnd(&st) % 8, U("ME"), 2);
        uint64_t now = rnd(&st) % 1000;
        static const char *peers[] = { "SRV", "SRV.x", "dom/SRV", "OTHER" };
        for (int step = 0; step < 300; step++, ops++)
        {
            uint64_t r = rnd(&st);
            now = (r & 1) ? now + rnd(&st) % 500 : (rnd(&st) % 5 == 0 ? now - (now ? rnd(&st) % now : 0) : now);
            char id[3] = { (char)('a' + (rnd(&st) % 3)), (char)('0' + rnd(&st) % 4), 0 };
            rt_snap b, a;
            rt_take(&b, &tab);
            switch (rnd(&st) % 6)
            {
            case 0:
            {
                const char *pp = peers[rnd(&st) % 4];
                ml_status s = ml_reqtab_open(&tab, U(id), 2, U(pp), strlen(pp), (uint32_t)step, now, 1 + rnd(&st) % 400, NULL);
                if (s != ML_OK) { rt_take(&a, &tab); CHECK(rt_same_pending(&b, &a)); }
                else { CHECK(rt_find(&tab, U(id), 2) && rt_find(&tab, U(id), 2)->state == 1); }
                break;
            }
            case 1: case 2:
            {
                static const char *vs[] = { "OK", "ERR", "MORE", "END", "MORE", "MORE" };
                const char *v = vs[rnd(&st) % 6];
                char w[96];
                const char *from = peers[rnd(&st) % 4];
                size_t fl = strlen(from);
                if (!strcmp(v, "MORE")) { snprintf(w, sizeof w, "2:%s:%.*s:ME:MORE:X:%u:p", id, (int)fl, from, (unsigned)(1 + rnd(&st) % 4)); }
                else if (!strcmp(v, "END")) { snprintf(w, sizeof w, "2:%s:%.*s:ME:END:X:%u", id, (int)fl, from, (unsigned)(1 + rnd(&st) % 4)); }
                else { snprintf(w, sizeof w, "2:%s:%.*s:ME:%s:X", id, (int)fl, from, v); }
                ml_frame f; ml_match m;
                CHECK_ST(ml_parse(U(w), strlen(w), 0, 0, &f), ML_OK);
                const ml_slot *was = rt_find(&tab, U(id), 2);
                uint32_t was_state = was ? was->state : 0;
                CHECK_ST(ml_reqtab_feed(&tab, U(w), &f, now, &m), ML_OK);
                const ml_slot *is = rt_find(&tab, U(id), 2);
                switch (m.kind)
                {
                case ML_M_PROGRESS: CHECK(was_state == 1 && is && is->state == 1 && is->tag == m.tag); break;
                case ML_M_DONE: CHECK(was_state == 1 && is && is->state == 3); break;
                case ML_M_VOID: CHECK(was_state == 1 && is && is->state == 2); break;
                case ML_M_SUPPRESS: CHECK(was_state >= 2 && is && is->state == was_state); break;
                case ML_M_STRAY: CHECK(was_state >= 1); break;
                case ML_M_NONE: CHECK(was_state == 0 || !is || was_state == 0); break;
                default: CHECK(0);
                }
                break;
            }
            case 3:
            {
                ml_expired ex[8]; size_t n = 99;
                uint64_t before_now = tab.now;
                CHECK_ST(ml_reqtab_expire(&tab, now, ex, 1 + rnd(&st) % 8, &n), ML_OK);
                CHECK(tab.now >= before_now);
                for (size_t i = 0; i < n; i++)
                {
                    const ml_slot *s = rt_find(&tab, ex[i].id, ex[i].id_len);
                    CHECK(s && s->state == 2);
                }
                break;
            }
            case 4: ml_reqtab_cancel(&tab, U(id), 2, now); break;
            default: ml_reqtab_retry(&tab, U(id), 2, now, 1 + rnd(&st) % 300); break;
            }
            CHECK(rt_invariants(&tab) == 0);
            if (t_failed) { return; }
        }
    }
    printf("  reqtab random walk: %ld operations\n", ops);
}

void test_reqtab(void)
{
    t_basic();
    t_ids_and_collisions();
    t_window_and_eviction();
    t_late_stream();
    t_timeouts();
    t_hub_mode();
    t_random_walk();
}
