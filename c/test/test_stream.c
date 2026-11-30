/* Unit tests: streamed replies, receiver and sender. */
#include "t.h"

typedef struct { ml_stream_event ev; uint32_t seq; ml_violation vi; ml_status st; } fr;

static fr feed(ml_stream *s, const char *wire)
{
    ml_frame f;
    fr r;
    memset(&r, 0, sizeof r);
    ml_status ps = ml_parse(U(wire), strlen(wire), 0, 0, &f);
    if (ps != ML_OK) { r.st = ps; fprintf(stderr, "feed: %s did not parse (%s)\n", wire, ml_status_name(ps)); t_failed++; return r; }
    r.st = ml_stream_feed(s, U(wire), &f, &r.ev, &r.seq);
    r.vi = (ml_violation)s->violation;
    return r;
}

#define H "2:a1:SRV:ME:"

static void run(const char *name, const char *const *frames, size_t n, const char *last_event, ml_violation vi)
{
    GROUP(name);
    ml_stream s;
    ml_stream_init(&s);
    fr r = { 0, 0, 0, 0 };
    for (size_t i = 0; i < n; i++)
    {
        r = feed(&s, frames[i]);
        CHECK_ST(r.st, ML_OK);
        if (i + 1 < n) { CHECK(r.ev != ML_SE_VIOLATION); }
    }
    if (!strcmp(last_event, "violation")) { CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(r.vi, vi); CHECK_U(s.state, ML_ST_VOID); }
    else if (!strcmp(last_event, "single")) { CHECK(r.ev == ML_SE_SINGLE); CHECK_U(s.state, ML_ST_DONE); }
    else if (!strcmp(last_event, "part")) { CHECK(r.ev == ML_SE_PART); CHECK_U(s.state, ML_ST_PARTS); }
    else if (!strcmp(last_event, "end")) { CHECK(r.ev == ML_SE_END); CHECK_U(s.state, ML_ST_DONE); }
    else if (!strcmp(last_event, "error")) { CHECK(r.ev == ML_SE_ERROR); CHECK_U(s.state, ML_ST_DONE); }
}

#define RUN(name, last, vi, ...) do { const char *fs_[] = { __VA_ARGS__ }; run(name, fs_, sizeof fs_ / sizeof fs_[0], last, vi); } while (0)

static void t_receiver(void)
{
    RUN("single OK", "single", 0, H "OK:X:1");
    RUN("one MORE then END", "end", 0, H "MORE:X:1:a", H "END:X:1");
    RUN("three parts", "end", 0, H "MORE:X:1:a:b", H "MORE:X:2:c", H "MORE:X:3", H "END:X:3");
    RUN("MORE with only seq (zero payload) is legal", "end", 0, H "MORE:X:1", H "END:X:1");
    RUN("ERR first", "error", 0, H "ERR:BUSY:no");
    RUN("ERR mid stream", "error", 0, H "MORE:X:1:a", H "MORE:X:2:b", H "ERR:INTERNAL");
    RUN("ERR with a different noun is fine", "error", 0, H "MORE:X:1:a", H "ERR:STATE");
    RUN("part in progress", "part", 0, H "MORE:X:1:a");

    RUN("gap: starts at 2", "violation", ML_VI_GAP, H "MORE:X:2:a");
    RUN("gap mid stream", "violation", ML_VI_GAP, H "MORE:X:1:a", H "MORE:X:3:b");
    RUN("duplicate", "violation", ML_VI_DUPLICATE, H "MORE:X:1:a", H "MORE:X:1:a");
    RUN("out of order backwards", "violation", ML_VI_DUPLICATE, H "MORE:X:1:a", H "MORE:X:2:a", H "MORE:X:1:a");
    RUN("noun changes", "violation", ML_VI_NOUN_CHANGED, H "MORE:X:1:a", H "MORE:Y:2:b");
    RUN("noun case matters", "violation", ML_VI_NOUN_CHANGED, H "MORE:X:1:a", H "MORE:x:2:b");
    RUN("noun prefix is not the noun", "violation", ML_VI_NOUN_CHANGED, H "MORE:XY:1:a", H "MORE:X:2:b");
    RUN("END noun changes", "violation", ML_VI_NOUN_CHANGED, H "MORE:X:1:a", H "END:Y:1");
    RUN("count too low", "violation", ML_VI_COUNT_MISMATCH, H "MORE:X:1:a", H "MORE:X:2:b", H "END:X:1");
    RUN("count too high", "violation", ML_VI_COUNT_MISMATCH, H "MORE:X:1:a", H "END:X:2");
    RUN("END first", "violation", ML_VI_END_FIRST, H "END:X:1");
    RUN("END count zero", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X:0");
    RUN("END count 65", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X:65");
    RUN("END without count", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X");
    RUN("END with extra args", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X:1:x");
    RUN("END count not a number", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X:one");
    RUN("END count leading zero", "violation", ML_VI_BAD_END, H "MORE:X:1:a", H "END:X:01");
    RUN("MORE after END", "violation", ML_VI_AFTER_END, H "MORE:X:1:a", H "END:X:1", H "MORE:X:2:b");
    RUN("END after END", "violation", ML_VI_AFTER_END, H "MORE:X:1:a", H "END:X:1", H "END:X:1");
    RUN("OK after END", "violation", ML_VI_AFTER_END, H "MORE:X:1:a", H "END:X:1", H "OK:X:1");
    RUN("MORE after single OK", "violation", ML_VI_AFTER_END, H "OK:X:1", H "MORE:X:1:a");
    RUN("OK after OK", "violation", ML_VI_AFTER_END, H "OK:X:1", H "OK:X:1");
    RUN("MORE after ERR", "violation", ML_VI_AFTER_END, H "ERR:BUSY", H "MORE:X:1:a");
    RUN("ERR after END", "violation", ML_VI_AFTER_END, H "MORE:X:1:a", H "END:X:1", H "ERR:BUSY");
    RUN("OK after MORE", "violation", ML_VI_MIXED, H "MORE:X:1:a", H "OK:X:1");
    RUN("not a reply: PUB", "violation", ML_VI_NOT_A_REPLY, H "PUB:X:1");
    RUN("not a reply: GET mid stream", "violation", ML_VI_NOT_A_REPLY, H "MORE:X:1:a", H "GET:X");

    /* seq edge cases, first frame and mid stream */
    RUN("seq missing", "violation", ML_VI_BAD_SEQ, H "MORE:X");
    RUN("seq empty", "violation", ML_VI_BAD_SEQ, H "MORE:X:");
    RUN("seq zero", "violation", ML_VI_SEQ_ZERO, H "MORE:X:0");
    RUN("seq 00", "violation", ML_VI_BAD_SEQ, H "MORE:X:00");
    RUN("seq 01", "violation", ML_VI_BAD_SEQ, H "MORE:X:01");
    RUN("seq 064", "violation", ML_VI_BAD_SEQ, H "MORE:X:064");
    RUN("seq +1", "violation", ML_VI_BAD_SEQ, H "MORE:X:+1");
    RUN("seq -1", "violation", ML_VI_BAD_SEQ, H "MORE:X:-1");
    RUN("seq 1.0", "violation", ML_VI_BAD_SEQ, H "MORE:X:1.0");
    RUN("seq 0x1", "violation", ML_VI_BAD_SEQ, H "MORE:X:0x1");
    RUN("seq 1e0", "violation", ML_VI_BAD_SEQ, H "MORE:X:1e0");
    RUN("seq with space", "violation", ML_VI_BAD_SEQ, H "MORE:X:1%25");
    RUN("seq unicode digit", "violation", ML_VI_BAD_SEQ, H "MORE:X:\xD9\xA1");
    RUN("seq 65", "violation", ML_VI_SEQ_CAP, H "MORE:X:65");
    RUN("seq 100", "violation", ML_VI_SEQ_CAP, H "MORE:X:100");
    RUN("seq 1000", "violation", ML_VI_SEQ_CAP, H "MORE:X:1000");
    RUN("seq 2^32", "violation", ML_VI_SEQ_CAP, H "MORE:X:4294967296");
    RUN("seq 2^64", "violation", ML_VI_SEQ_CAP, H "MORE:X:18446744073709551616");
    RUN("seq 2^64 + 1", "violation", ML_VI_SEQ_CAP, H "MORE:X:18446744073709551617");
    RUN("seq 2^63", "violation", ML_VI_SEQ_CAP, H "MORE:X:9223372036854775808");
    RUN("seq huge", "violation", ML_VI_SEQ_CAP, H "MORE:X:99999999999999999999999999999999999999999999");
    RUN("seq that wraps 32 bits to 1", "violation", ML_VI_SEQ_CAP, H "MORE:X:4294967297");
    RUN("seq that wraps 64 bits to 1", "violation", ML_VI_SEQ_CAP, H "MORE:X:18446744073709551617");
    RUN("seq 64 as the first", "violation", ML_VI_GAP, H "MORE:X:64");
    RUN("seq 2 as 1 + 1", "violation", ML_VI_GAP, H "MORE:X:2");

    /* the cap: 64 parts and END is legal; a 65th part is not */
    GROUP("cap");
    {
        ml_stream s;
        char w[96];
        ml_stream_init(&s);
        for (unsigned i = 1; i <= 64; i++)
        {
            snprintf(w, sizeof w, H "MORE:X:%u:p", i);
            fr r = feed(&s, w);
            CHECK(r.ev == ML_SE_PART); CHECK_U(r.seq, i);
        }
        CHECK_U(s.seen, 64);
        fr r = feed(&s, H "MORE:X:65:p");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(r.vi, ML_VI_SEQ_CAP);
        ml_stream_init(&s);
        for (unsigned i = 1; i <= 64; i++) { snprintf(w, sizeof w, H "MORE:X:%u:p", i); feed(&s, w); }
        r = feed(&s, H "MORE:X:64:p");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(r.vi, ML_VI_DUPLICATE);
        ml_stream_init(&s);
        for (unsigned i = 1; i <= 64; i++) { snprintf(w, sizeof w, H "MORE:X:%u:p", i); feed(&s, w); }
        r = feed(&s, H "END:X:64");
        CHECK(r.ev == ML_SE_END); CHECK_U(r.seq, 64);
    }

    /* the first violation is kept; later frames are violations too and do not change it */
    GROUP("sticky violation");
    {
        ml_stream s;
        ml_stream_init(&s);
        feed(&s, H "MORE:X:1:a");
        fr r = feed(&s, H "MORE:X:3:b");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(s.violation, ML_VI_GAP);
        r = feed(&s, H "MORE:X:2:b");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(s.violation, ML_VI_GAP);
        r = feed(&s, H "END:X:1");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(s.violation, ML_VI_GAP);
        r = feed(&s, H "OK:X:1");
        CHECK(r.ev == ML_SE_VIOLATION); CHECK_U(s.violation, ML_VI_GAP);
    }

    /* the noun of an OK is not pinned; of a stream it is the first part's; ERR's is free */
    GROUP("nouns");
    {
        ml_stream s;
        ml_stream_init(&s);
        CHECK(feed(&s, H "OK:ANYTHING:1").ev == ML_SE_SINGLE);
        ml_stream_init(&s);
        CHECK(feed(&s, H "MORE:AGENDA.LIST:1:a").ev == ML_SE_PART);
        CHECK(feed(&s, H "MORE:AGENDA.LIST:2:a").ev == ML_SE_PART);
        CHECK(feed(&s, H "END:AGENDA.LIST:2").ev == ML_SE_END);
        char n63[64]; memset(n63, 'n', 63); n63[63] = 0;
        char w[200];
        ml_stream_init(&s);
        snprintf(w, sizeof w, H "MORE:%s:1:a", n63); CHECK(feed(&s, w).ev == ML_SE_PART);
        snprintf(w, sizeof w, H "END:%s:1", n63); CHECK(feed(&s, w).ev == ML_SE_END);
    }

    /* a handcrafted frame that was never parsed is refused, not trusted */
    GROUP("bad calls");
    {
        ml_stream s; ml_frame f; ml_stream_event ev;
        ml_stream_init(&s);
        const char *w = H "MORE:X:1:a";
        ml_parse(U(w), strlen(w), 0, 0, &f);
        f.noun.off = 1000;
        CHECK_ST(ml_stream_feed(&s, U(w), &f, &ev, NULL), ML_E_BADARG);
        ml_parse(U(w), strlen(w), 0, 0, &f);
        f.args[0].len = 0xFFFFFFF0u;
        CHECK_ST(ml_stream_feed(&s, U(w), &f, &ev, NULL), ML_OK);   /* bad span in args[0] -> bad seq, not a read */
        CHECK(ev == ML_SE_VIOLATION);
        ml_stream_init(&s);
        ml_parse(U(w), strlen(w), 0, 0, &f);
        CHECK_ST(ml_stream_feed(NULL, U(w), &f, &ev, NULL), ML_E_NULL);
        CHECK_ST(ml_stream_feed(&s, NULL, &f, &ev, NULL), ML_E_NULL);
        CHECK_ST(ml_stream_feed(&s, U(w), NULL, &ev, NULL), ML_E_NULL);
        CHECK_ST(ml_stream_feed(&s, U(w), &f, NULL, NULL), ML_E_NULL);
        s.state = 99;
        CHECK_ST(ml_stream_feed(&s, U(w), &f, &ev, NULL), ML_E_BADARG);
    }
}

/* ---------- sender side ---------- */

static void t_sender(void)
{
    GROUP("sender");
    ml_stream_out o;
    uint8_t out[4200];
    size_t n;
    ml_str id = ML_LIT("a1"), from = ML_LIT("SRV"), to = ML_LIT("ME"), noun = ML_LIT("X");
    ml_str args[3] = { ML_LIT("one"), ML_LIT("two:2"), ML_LIT("three") };

    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, args, 3), ML_OK);
    CHECK_U(ml_stream_out_parts(&o), 1);
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:a1:SRV:ME:MORE:X:1:one:two%3A2:three"), n));
    CHECK(!ml_stream_out_done(&o));
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:a1:SRV:ME:END:X:1"), 19));
    CHECK(ml_stream_out_done(&o));
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_E_NOTFOUND);

    /* empty payload: a single OK, not a stream */
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, args, 0), ML_ARGC);
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_E_NOTFOUND);
    /* bad header */
    CHECK_ST(ml_stream_out_init(&o, 0, ML_LIT("A"), from, to, noun, args, 3), ML_E_ID);
    CHECK_ST(ml_stream_out_init(&o, 0, id, ML_LIT("srv"), to, noun, args, 3), ML_E_ADDRESS);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, ML_LIT("ALL.x.y"), noun, args, 3), ML_E_ADDRESS);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, ML_LIT("X:Y"), args, 3), ML_E_NOUN_SYNTAX);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, NULL, 3), ML_E_NULL);
    CHECK_ST(ml_stream_out_init(NULL, 0, id, from, to, noun, args, 3), ML_E_NULL);

    /* 16 payload args: 15 + 1 over two parts */
    ml_str sixteen[16];
    for (int i = 0; i < 16; i++) { sixteen[i] = (ml_str){ U("v"), 1 }; }
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, sixteen, 15), ML_OK); CHECK_U(ml_stream_out_parts(&o), 1);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, sixteen, 16), ML_OK); CHECK_U(ml_stream_out_parts(&o), 2);

    /* an argument that cannot fit alone */
    static uint8_t big[5000];
    memset(big, 'x', sizeof big);
    ml_str bigarg[1] = { { big, 4080 } };           /* "2:a1:SRV:ME:MORE:X:1:" = 21 -> 4101 */
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, bigarg, 1), ML_E_TOO_LONG);
    bigarg[0].n = 4075;                                  /* 4096 */
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, bigarg, 1), ML_OK);
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_OK); CHECK_U(n, 4096);
    bigarg[0].n = 4076;
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, bigarg, 1), ML_E_TOO_LONG);
    bigarg[0].n = 491;                                   /* 512 with the leaf limit */
    CHECK_ST(ml_stream_out_init(&o, ML_MAX_FRAME_LEAF, id, from, to, noun, bigarg, 1), ML_OK);
    bigarg[0].n = 492;
    CHECK_ST(ml_stream_out_init(&o, ML_MAX_FRAME_LEAF, id, from, to, noun, bigarg, 1), ML_E_TOO_LONG);

    /* the part cap: 64 parts of one big argument each is fine, 65 is not */
    ml_str many[65];
    for (int i = 0; i < 65; i++) { many[i] = (ml_str){ big, 4000 }; }
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, many, 64), ML_OK); CHECK_U(ml_stream_out_parts(&o), 64);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, many, 65), ML_E_TOO_LONG);
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_E_NOTFOUND);  /* failed init leaves nothing to emit */
    /* 64*15 = 960 one-byte args fit 64 parts exactly; 961 do not */
    static ml_str tiny[1000];
    for (int i = 0; i < 1000; i++) { tiny[i] = (ml_str){ U("v"), 1 }; }
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, tiny, 960), ML_OK); CHECK_U(ml_stream_out_parts(&o), 64);
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, tiny, 961), ML_E_TOO_LONG);

    /* END must fit too: a tiny limit with long addresses */
    char a63[64]; memset(a63, 'b', 20); a63[20] = '/'; memset(a63 + 21, 'A', 31); a63[52] = '.'; memset(a63 + 53, 'c', 10); a63[63] = 0;
    ml_str la = { U(a63), 63 };
    CHECK_ST(ml_stream_out_init(&o, 100, id, la, la, noun, args, 1), ML_E_TOO_LONG);

    /* cap too small: nothing advances; retrying with room works */
    CHECK_ST(ml_stream_out_init(&o, 0, id, from, to, noun, args, 3), ML_OK);
    CHECK_ST(ml_stream_out_next(&o, out, 10, &n), ML_E_SPACE);
    CHECK_ST(ml_stream_out_next(&o, out, sizeof out, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:a1:SRV:ME:MORE:X:1:one:two%3A2:three"), SL("2:a1:SRV:ME:MORE:X:1:one:two%3A2:three")));

    /* round trip: random payloads, random limits; emit, parse, feed, reassemble */
    uint64_t st = 12345;
    static uint8_t pool[600000];
    for (size_t i = 0; i < sizeof pool; i++) { pool[i] = (uint8_t)(rnd(&st) & 0x7Fu); /* ASCII: an argument is UTF-8 and a cut would split a character */ if (pool[i] % 7 == 0) { pool[i] = ':'; } else if (pool[i] % 11 == 0) { pool[i] = '%'; } }
    long streams = 0;
    for (int trial = 0; trial < 3000; trial++)
    {
        static ml_str payload[200];
        size_t argc = 1 + rnd(&st) % 200;
        size_t maxf = (rnd(&st) % 3 == 0) ? 512 : (rnd(&st) % 2 ? 4096 : 64 + rnd(&st) % 1500);
        size_t at = 0, total = 0;
        for (size_t i = 0; i < argc; i++)
        {
            size_t l = rnd(&st) % 4 == 0 ? rnd(&st) % 2000 : rnd(&st) % 40;
            payload[i] = (ml_str){ pool + at, l };
            at += l; total += l;
            if (at + 2100 > sizeof pool) { at = 0; }
        }
        ml_status is = ml_stream_out_init(&o, maxf, id, from, to, noun, payload, argc);
        if (is != ML_OK)
        {
            CHECK_ST(is, ML_E_TOO_LONG);
            /* it must be true that the payload cannot be sent: some arg alone does not fit, or >64 parts */
            continue;
        }
        streams++;
        ml_stream s; ml_stream_init(&s);
        size_t got_args = 0;
        uint32_t parts = ml_stream_out_parts(&o);
        CHECK(parts >= 1 && parts <= 64);
        int ended = 0;
        for (;;)
        {
            ml_status ns = ml_stream_out_next(&o, out, sizeof out, &n);
            if (ns == ML_E_NOTFOUND) { break; }
            CHECK_ST(ns, ML_OK);
            if (ns != ML_OK) { break; }
            CHECK(n <= maxf);
            ml_frame f;
            CHECK_ST(ml_parse(out, n, maxf, 0, &f), ML_OK);
            ml_stream_event ev; uint32_t sq;
            CHECK_ST(ml_stream_feed(&s, out, &f, &ev, &sq), ML_OK);
            CHECK(ev == ML_SE_PART || ev == ML_SE_END);
            if (ev == ML_SE_PART)
            {
                CHECK(f.argc >= 2);
                for (uint32_t k = 1; k < f.argc; k++)
                {
                    uint8_t d[4200]; size_t dl;
                    CHECK_ST(ml_unescape(d, sizeof d, out + f.args[k].off, f.args[k].len, &dl), ML_OK);
                    CHECK(got_args < argc && bytes_eq(d, dl, payload[got_args].p, payload[got_args].n));
                    got_args++;
                }
            }
            else { ended = 1; CHECK_U(sq, parts); CHECK_U(f.argc, 1); }
        }
        CHECK(ended);
        CHECK_U(got_args, argc);
        CHECK(ml_stream_out_done(&o));
        (void)total;
    }
    CHECK(streams > 500);
    printf("  sender round trips: %ld streams reassembled\n", streams);
}

void test_stream(void)
{
    t_receiver();
    t_sender();
}
