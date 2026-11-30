/* Unit tests: escaping, records, addresses, frames, build. */
#include "t.h"

/* ---------- an independent model of the two layers ---------- */

/* Returns 1 and the decoded bytes, or 0 on a bad escape. Written as a state
 * machine, unlike the core's scan, so the two do not share a mistake. */
static int ref_unescape(const uint8_t *s, size_t n, char special, uint8_t *out, size_t *olen)
{
    size_t o = 0;
    int state = 0;
    int hi = 0;
    char c1 = 0;
    for (size_t i = 0; i < n; i++)
    {
        uint8_t c = s[i];
        if (state == 0)
        {
            if (c == '%') { state = 1; } else { out[o++] = c; }
        }
        else if (state == 1) { c1 = (char)c; state = 2; }
        else
        {
            char a = c1, b = (char)c;
            if (a >= 'a' && a <= 'f') { a = (char)(a - 32); }
            if (b >= 'a' && b <= 'f') { b = (char)(b - 32); }
            (void)hi;
            if (a == '2' && b == '5') { out[o++] = '%'; }
            else if (special == ':' && a == '3' && b == 'A') { out[o++] = ':'; }
            else if (special == '|' && a == '7' && b == 'C') { out[o++] = '|'; }
            else { return 0; }
            state = 0;
        }
    }
    if (state != 0) { return 0; }
    *olen = o;
    return 1;
}

static void t_unescape_exhaustive(void)
{
    GROUP("unescape model");
    /* every string up to length 5 over an alphabet that exercises every branch */
    static const char alpha[] = { '%', '2', '5', '3', 'A', 'a', ':', '|', '7', 'C', 'c', 'Z', '0', 'g' };
    const size_t na = sizeof alpha;
    uint8_t s[8], want[8], got[8], inpl[8];
    for (size_t len = 0; len <= 5; len++)
    {
        size_t total = 1;
        for (size_t i = 0; i < len; i++) { total *= na; }
        for (size_t k = 0; k < total; k++)
        {
            size_t x = k;
            for (size_t i = 0; i < len; i++) { s[i] = (uint8_t)alpha[x % na]; x /= na; }
            for (int layer = 0; layer < 2; layer++)
            {
                char special = layer ? '|' : ':';
                size_t wl = 0, gl = 0;
                int ok = ref_unescape(s, len, special, want, &wl);
                ml_status st = layer ? ml_record_unescape(got, sizeof got, s, len, &gl)
                                     : ml_unescape(got, sizeof got, s, len, &gl);
                if (ok) { CHECK_ST(st, ML_OK); CHECK(bytes_eq(got, gl, want, wl)); }
                else { CHECK_ST(st, ML_E_ESCAPE); }
                /* validity-only agrees */
                size_t ul = 0;
                ml_status su = layer ? ml_record_unescaped_len(s, len, &ul) : ml_unescaped_len(s, len, &ul);
                CHECK_ST(su, ok ? ML_OK : ML_E_ESCAPE);
                if (ok) { CHECK_U(ul, wl); }
                /* in place gives the same bytes, and a failure leaves the input alone */
                memcpy(inpl, s, len);
                size_t il = 0;
                st = layer ? ml_record_unescape(inpl, sizeof inpl, inpl, len, &il)
                           : ml_unescape(inpl, sizeof inpl, inpl, len, &il);
                if (ok) { CHECK_ST(st, ML_OK); CHECK(bytes_eq(inpl, il, want, wl)); }
                else { CHECK_ST(st, ML_E_ESCAPE); CHECK(memcmp(inpl, s, len) == 0); }
            }
        }
    }
}

static void t_escape_roundtrip_all_small(void)
{
    GROUP("escape roundtrip");
    uint8_t in[3], enc[16], dec[16];
    for (unsigned a = 0; a < 256; a++)
    {
        for (unsigned b = 0; b < 256; b++)
        {
            in[0] = (uint8_t)a; in[1] = (uint8_t)b;
            for (size_t len = 1; len <= 2; len++)
            {
                if (len == 1 && b) { continue; }
                size_t el = 0, dl = 0;
                CHECK_ST(ml_escape(enc, sizeof enc, in, len, &el), ML_OK);
                CHECK_U(el, ml_escape_len(in, len));
                /* nothing but % and : is ever altered */
                for (size_t i = 0; i < el; i++) { CHECK(enc[i] != ':'); }
                CHECK_ST(ml_unescape(dec, sizeof dec, enc, el, &dl), ML_OK);
                CHECK(bytes_eq(dec, dl, in, len));
                CHECK_ST(ml_record_escape(enc, sizeof enc, in, len, &el), ML_OK);
                for (size_t i = 0; i < el; i++) { CHECK(enc[i] != '|'); }
                CHECK_ST(ml_record_unescape(dec, sizeof dec, enc, el, &dl), ML_OK);
                CHECK(bytes_eq(dec, dl, in, len));
            }
        }
    }
}

static void t_escape_edges(void)
{
    GROUP("escape edges");
    uint8_t out[64];
    size_t n = 99;

    /* the spec's own cases */
    CHECK_ST(ml_escape(out, sizeof out, U("14:30"), 5, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("14%3A30"), 7));
    CHECK_ST(ml_escape(out, sizeof out, U("100%"), 4, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("100%25"), 6));
    CHECK_ST(ml_escape(out, sizeof out, U("%3A"), 3, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("%253A"), 5));
    /* uppercase on write, either case on read */
    CHECK_ST(ml_unescape(out, sizeof out, U("14%3a30"), 7, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("14:30"), 5));
    CHECK_ST(ml_unescape(out, sizeof out, U("%3A%3a%25"), 9, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("::%"), 3));
    /* record layer does not know %3A; field layer does not know %7C */
    CHECK_ST(ml_record_unescape(out, sizeof out, U("a%3Ab"), 5, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("a%7Cb"), 5, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("a%7cb"), 5, &n), ML_E_ESCAPE);
    CHECK_ST(ml_record_unescape(out, sizeof out, U("a%7cb"), 5, &n), ML_OK);
    /* known-bad */
    CHECK_ST(ml_unescape(out, sizeof out, U("%zz"), 3, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("50%"), 3, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%2"), 2, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%41"), 3, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%%25"), 4, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%25%"), 4, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%+5"), 3, &n), ML_E_ESCAPE);   /* no sign tolerance */
    CHECK_ST(ml_unescape(out, sizeof out, U("% 5"), 3, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("%2\n5"), 4, &n), ML_E_ESCAPE);
    /* non-ASCII hex lookalikes are not hex */
    CHECK_ST(ml_unescape(out, sizeof out, (const uint8_t *)"%\xEF\xBC\x92" "5", 5, &n), ML_E_ESCAPE);
    /* a truncated escape is detected by length, not by a NUL after it */
    CHECK_ST(ml_unescape(out, sizeof out, U("ab%25"), 4, &n), ML_E_ESCAPE);
    CHECK_ST(ml_unescape(out, sizeof out, U("ab%25"), 5, &n), ML_OK);

    /* embedded NUL, CR, LF, non-UTF-8 are data */
    const uint8_t raw[] = { 'a', 0, '\r', '\n', 0xFF, 0xC0, 0x80, ':' };
    uint8_t enc[32], dec[32];
    size_t el, dl;
    CHECK_ST(ml_escape(enc, sizeof enc, raw, sizeof raw, &el), ML_OK);
    CHECK_U(el, sizeof raw + 2);
    CHECK_ST(ml_unescape(dec, sizeof dec, enc, el, &dl), ML_OK);
    CHECK(bytes_eq(dec, dl, raw, sizeof raw));
    CHECK(enc[1] == 0);

    /* capacity boundaries: cap == need-1, need, need+1, with a canary */
    const uint8_t in[] = { 'a', ':', '%', 'b' };
    size_t need = ml_escape_len(in, 4);
    CHECK_U(need, 8);
    for (size_t cap = 0; cap <= need + 2; cap++)
    {
        guard g;
        guard_init(&g, cap);
        n = 77;
        ml_status st = ml_escape(g.p, cap, in, 4, &n);
        if (cap < need) { CHECK_ST(st, ML_E_SPACE); }
        else
        {
            CHECK_ST(st, ML_OK);
            CHECK_U(n, need);
            CHECK(bytes_eq(g.p, n, U("a%3A%25b"), 8));
            if (cap > need) { CHECK(g.p[need] == 0); }   /* NUL when there is room */
            else { CHECK(g.p[need] == 0xA5); }          /* and none when there is not */
        }
        CHECK(guard_ok(&g));
    }
    for (size_t cap = 0; cap <= 6; cap++)
    {
        guard g;
        guard_init(&g, cap);
        ml_status st = ml_unescape(g.p, cap, U("a%3A%25b"), 8, &n);
        if (cap < 4) { CHECK_ST(st, ML_E_SPACE); } else { CHECK_ST(st, ML_OK); CHECK_U(n, 4); }
        CHECK(guard_ok(&g));
    }

    /* empty input, NULL pointers */
    CHECK_ST(ml_escape(out, sizeof out, NULL, 0, &n), ML_OK);
    CHECK_U(n, 0);
    CHECK(out[0] == 0);
    CHECK_ST(ml_escape(NULL, 0, NULL, 0, &n), ML_OK);
    CHECK_ST(ml_escape(NULL, 0, U("a"), 1, &n), ML_E_SPACE);
    CHECK_ST(ml_escape(out, sizeof out, NULL, 1, &n), ML_E_NULL);
    CHECK_ST(ml_unescape(out, sizeof out, NULL, 1, &n), ML_E_NULL);
    CHECK_ST(ml_unescape(NULL, 5, U("a"), 1, &n), ML_E_NULL);
    CHECK_ST(ml_unescape(out, sizeof out, U("a"), 1, NULL), ML_OK);
    CHECK_U(ml_escape_len(NULL, 0), 0);
    CHECK_U(ml_escape_len(U("::"), 2), 6);
    CHECK_U(ml_record_escape_len(U("|%x"), 3), 7);

    /* overlap: only dst == src is allowed, and only for unescape */
    uint8_t b[16];
    memcpy(b, "a%3Ab%25", 8);
    CHECK_ST(ml_unescape(b, sizeof b, b, 8, &n), ML_OK);
    CHECK(bytes_eq(b, n, U("a:b%"), 4));
    memcpy(b, "a%3Ab%25", 8);
    CHECK_ST(ml_unescape(b + 1, 8, b, 8, &n), ML_E_OVERLAP);
    CHECK_ST(ml_unescape(b, 8, b + 1, 7, &n), ML_E_OVERLAP);
    CHECK_ST(ml_escape(b, 16, b, 4, &n), ML_E_OVERLAP);
    CHECK_ST(ml_escape(b + 2, 8, b, 4, &n), ML_E_OVERLAP);
    CHECK_ST(ml_escape(b + 4, 8, b, 4, &n), ML_OK); /* adjacent is not overlapping */
    /* in place with a cap smaller than the input but enough for the output */
    memcpy(b, "%3A%3A%3A", 9);
    CHECK_ST(ml_unescape(b, 3, b, 9, &n), ML_OK);
    CHECK(bytes_eq(b, n, U(":::"), 3));
    memcpy(b, "%3A%3A%3A", 9);
    CHECK_ST(ml_unescape(b, 2, b, 9, &n), ML_E_SPACE);
    CHECK(memcmp(b, "%3A%3A%3A", 9) == 0);  /* nothing was written before the refusal */
}

static void t_record(void)
{
    GROUP("record");
    ml_span sp[8];
    size_t n = 0;
    CHECK_ST(ml_record_split(U("a|b|c"), 5, sp, 8, &n), ML_OK);
    CHECK_U(n, 3);
    CHECK(sp[0].off == 0 && sp[0].len == 1 && sp[1].off == 2 && sp[2].off == 4);
    CHECK_ST(ml_record_split(U(""), 0, sp, 8, &n), ML_OK);   /* one empty part */
    CHECK_U(n, 1); CHECK_U(sp[0].len, 0);
    CHECK_ST(ml_record_split(U("|"), 1, sp, 8, &n), ML_OK);
    CHECK_U(n, 2);
    CHECK_ST(ml_record_split(U("a||b|"), 5, sp, 8, &n), ML_OK);
    CHECK_U(n, 4);
    CHECK_ST(ml_record_split(U("a%3Ab"), 5, sp, 8, &n), ML_E_ESCAPE);
    CHECK_ST(ml_record_split(U("a%"), 2, sp, 8, &n), ML_E_ESCAPE);
    CHECK_ST(ml_record_split(U("a|b%"), 4, sp, 8, &n), ML_E_ESCAPE);
    CHECK_ST(ml_record_split(U("a|b|c"), 5, sp, 2, &n), ML_E_SPACE);
    CHECK_ST(ml_record_split(U("a|b"), 3, sp, 2, &n), ML_OK);
    CHECK_ST(ml_record_split(U("a|b"), 3, NULL, 0, &n), ML_E_SPACE);
    CHECK_ST(ml_record_split(NULL, 1, sp, 8, &n), ML_E_NULL);
    CHECK_ST(ml_record_split(U("a%7Cb|c"), 7, sp, 8, &n), ML_OK);
    CHECK_U(n, 2);

    /* join: the conformance table's cases, plus escapes in every part */
    ml_str parts[3] = { ML_LIT("a|b"), ML_LIT("c"), ML_LIT("50%") };
    uint8_t out[64];
    CHECK_ST(ml_record_join(out, sizeof out, parts, 3, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("a%7Cb|c|50%25"), 13));
    CHECK_ST(ml_record_join(out, sizeof out, parts, 0, &n), ML_OK);
    CHECK_U(n, 0);
    for (size_t cap = 0; cap < 13; cap++)
    {
        guard g; guard_init(&g, cap);
        CHECK_ST(ml_record_join(g.p, cap, parts, 3, &n), ML_E_SPACE);
        CHECK(guard_ok(&g));
    }
    { guard g; guard_init(&g, 13); CHECK_ST(ml_record_join(g.p, 13, parts, 3, &n), ML_OK); CHECK(guard_ok(&g)); }
    ml_str bad[1] = { { NULL, 1 } };
    CHECK_ST(ml_record_join(out, sizeof out, bad, 1, &n), ML_E_NULL);

    /* split of a joined record, then unescape each part, is the original parts */
    ml_str p2[4] = { ML_LIT(""), ML_LIT("|"), ML_LIT("%7C"), ML_LIT("x:y") };
    CHECK_ST(ml_record_join(out, sizeof out, p2, 4, &n), ML_OK);
    ml_span s2[8]; size_t np;
    CHECK_ST(ml_record_split(out, n, s2, 8, &np), ML_OK);
    CHECK_U(np, 4);
    for (size_t i = 0; i < 4; i++)
    {
        uint8_t d[16]; size_t dl;
        CHECK_ST(ml_record_unescape(d, sizeof d, out + s2[i].off, s2[i].len, &dl), ML_OK);
        CHECK(bytes_eq(d, dl, p2[i].p, p2[i].n));
    }
}

static void t_address(void)
{
    GROUP("address");
    ml_address a;
    static const struct { const char *s; int ok; const char *bub, *node, *act; } tab[] = {
        { "VERTEX", 1, "", "VERTEX", "" },
        { "MONOVIEW.mzh", 1, "", "MONOVIEW", "mzh" },
        { "dom/VERTEX", 1, "dom", "VERTEX", "" },
        { "dom/MONOWEB.dasha", 1, "dom", "MONOWEB", "dasha" },
        { "ALL", 1, "", "ALL", "" },
        { "A", 1, "", "A", "" },
        { "A1_B", 1, "", "A1_B", "" },
        { "9/A.9", 1, "9", "A", "9" },
        { "a-b_c/A.d-e_f", 1, "a-b_c", "A", "d-e_f" },
        { "", 0, 0, 0, 0 },
        { "vertex", 0, 0, 0, 0 },
        { "1VERTEX", 0, 0, 0, 0 },
        { "_A", 0, 0, 0, 0 },
        { "MONOVIEW.", 0, 0, 0, 0 },
        { "/VERTEX", 0, 0, 0, 0 },
        { "dom/", 0, 0, 0, 0 },
        { ".mzh", 0, 0, 0, 0 },
        { "A.", 0, 0, 0, 0 },
        { "a/b/VERTEX", 0, 0, 0, 0 },
        { "MONOVIEW.MZH", 0, 0, 0, 0 },
        { "MONOVIEW.mzh.x", 0, 0, 0, 0 },
        { "MONOVIEW..mzh", 0, 0, 0, 0 },
        { "DOM/VERTEX", 0, 0, 0, 0 },
        { "-d/VERTEX", 0, 0, 0, 0 },
        { "d/VERTEX.-a", 0, 0, 0, 0 },
        { "d/VERTEX.a b", 0, 0, 0, 0 },
        { "VER TEX", 0, 0, 0, 0 },
        { "VERTEX:", 0, 0, 0, 0 },
        { "VERTEX%41", 0, 0, 0, 0 },
        { "VERTEX\n", 0, 0, 0, 0 },
        { "ВЕРТЕХ", 0, 0, 0, 0 },
        { "A.b/c", 0, 0, 0, 0 },
        { "A/b", 0, 0, 0, 0 },
        { "dom/VERTEX/", 0, 0, 0, 0 },
    };
    for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++)
    {
        size_t len = strlen(tab[i].s);
        ml_status st = ml_address_parse(U(tab[i].s), len, &a);
        if (tab[i].ok)
        {
            CHECK_ST(st, ML_OK);
            CHECK(span_eq(U(tab[i].s), a.bubble, tab[i].bub));
            CHECK(span_eq(U(tab[i].s), a.node, tab[i].node));
            CHECK(span_eq(U(tab[i].s), a.actor, tab[i].act));
        }
        else { CHECK_ST(st, ML_E_ADDRESS); CHECK(a.node.len == 0); }
    }
    CHECK_ST(ml_address_parse(U("A"), 1, NULL), ML_OK);
    CHECK_ST(ml_address_parse(NULL, 0, &a), ML_E_ADDRESS);
    CHECK_ST(ml_address_parse(NULL, 1, &a), ML_E_NULL);
    /* an embedded NUL ends nothing: the address is bytes */
    const uint8_t nul[] = { 'A', 0, 'B' };
    CHECK_ST(ml_address_parse(nul, 3, &a), ML_E_ADDRESS);
    const uint8_t nul2[] = { 'A', 'B', 0 };
    CHECK_ST(ml_address_parse(nul2, 3, &a), ML_E_ADDRESS);

    /* length edges: node 31/32, whole 63/64 */
    char buf[96];
    memset(buf, 'A', 32);
    CHECK_ST(ml_address_parse(U(buf), 31, &a), ML_OK);
    CHECK_ST(ml_address_parse(U(buf), 32, &a), ML_E_ADDRESS);
    /* bubble 20 + '/' + node 31 + '.' + actor 10 = 63 */
    memset(buf, 'b', 20); buf[20] = '/'; memset(buf + 21, 'A', 31); buf[52] = '.'; memset(buf + 53, 'c', 10);
    CHECK_ST(ml_address_parse(U(buf), 63, &a), ML_OK);
    CHECK_U(a.bubble.len, 20); CHECK_U(a.node.len, 31); CHECK_U(a.actor.len, 10);
    buf[63] = 'c';
    CHECK_ST(ml_address_parse(U(buf), 64, &a), ML_E_ADDRESS);
    CHECK_ST(ml_address_parse(U(buf), 1000000, &a), ML_E_ADDRESS);
    /* a long actor/bubble is fine while the whole is 63 */
    memset(buf, 'b', 61); buf[61] = '/'; buf[62] = 'A';
    CHECK_ST(ml_address_parse(U(buf), 63, &a), ML_OK);

    CHECK(ml_address_is_all(U("ALL"), 3));
    CHECK(!ml_address_is_all(U("ALL."), 4));
    CHECK(!ml_address_is_all(U("all"), 3));
    CHECK(!ml_address_is_all(U("AL"), 2));
    CHECK(!ml_address_is_all(U("x/ALL"), 5));
    CHECK(!ml_address_is_all(NULL, 0));
}

static void t_tokens(void)
{
    GROUP("tokens");
    char b[80];
    CHECK(ml_valid_id(U("a"), 1)); CHECK(ml_valid_id(U("7f"), 2)); CHECK(ml_valid_id(U("12345678"), 8));
    CHECK(!ml_valid_id(U("123456789"), 9)); CHECK(!ml_valid_id(U(""), 0)); CHECK(!ml_valid_id(U("7F"), 2));
    CHECK(!ml_valid_id(U("a-b"), 3)); CHECK(!ml_valid_id(U("a%3a"), 4)); CHECK(!ml_valid_id(NULL, 0));
    CHECK(!ml_valid_id(U("a b"), 3)); CHECK(!ml_valid_id(U("é"), 2));
    CHECK(ml_valid_verb(U("A"), 1)); CHECK(ml_valid_verb(U("ABCDEFGHIJKLMNO"), 15));
    CHECK(!ml_valid_verb(U("ABCDEFGHIJKLMNOP"), 16)); CHECK(!ml_valid_verb(U("on"), 2)); CHECK(!ml_valid_verb(U("O1"), 2));
    CHECK(!ml_valid_verb(U(""), 0)); CHECK(!ml_valid_verb(U("A_B"), 3));
    CHECK(ml_valid_noun(U("LAMP.STATE"), 10)); CHECK(ml_valid_noun(U("a_b-c.D9"), 8));
    memset(b, 'n', 64);
    CHECK(ml_valid_noun(U(b), 63)); CHECK(!ml_valid_noun(U(b), 64)); CHECK(!ml_valid_noun(U(b), 0));
    CHECK(!ml_valid_noun(U("a b"), 3)); CHECK(!ml_valid_noun(U("a:b"), 3)); CHECK(!ml_valid_noun(U("a/b"), 3));
    CHECK(!ml_valid_noun(U("a%41"), 4)); CHECK(!ml_valid_noun(U("é"), 2)); CHECK(!ml_valid_noun(U("a|b"), 3));
}

/* ---------- frames ---------- */

static ml_status P(const char *w, ml_frame *f) { return ml_parse(U(w), strlen(w), 0, 0, f); }

static void t_parse_basic(void)
{
    GROUP("parse basic");
    ml_frame f;
    const char *w = "2:7f:LUCH:VERTEX:ON:LAMP";
    CHECK_ST(P(w, &f), ML_OK);
    CHECK(span_eq(U(w), f.id, "7f") && span_eq(U(w), f.from, "LUCH") && span_eq(U(w), f.to, "VERTEX") &&
          span_eq(U(w), f.verb, "ON") && span_eq(U(w), f.noun, "LAMP") && f.argc == 0 && f.len == strlen(w));
    w = "2:a3:ACHTUNG:MONOVIEW:OK:JOB:DAILY:morning:3h12m:2026-09-10T07%3A00";
    CHECK_ST(P(w, &f), ML_OK);
    CHECK_U(f.argc, 4);
    CHECK(span_eq(U(w), f.args[3], "2026-09-10T07%3A00"));
    w = "2:e1:GOVERNOR:UKAZ:OK:AGENDA:2026-09-13:Sun:";
    CHECK_ST(P(w, &f), ML_OK);
    CHECK_U(f.argc, 3); CHECK_U(f.args[2].len, 0);
    w = "2:e1:GOVERNOR:UKAZ:OK:AGENDA::";
    CHECK_ST(P(w, &f), ML_OK);
    CHECK_U(f.argc, 2);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON", &f), ML_E_SHORT);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:", &f), ML_E_NOUN_SYNTAX);
    CHECK_ST(P("2", &f), ML_E_SHORT);
    CHECK_ST(P("2:", &f), ML_E_SHORT);
    CHECK_ST(P("2::::::", &f), ML_E_ID);
    CHECK_ST(P("", &f), ML_E_EMPTY);
    CHECK_ST(P(":", &f), ML_E_VERSION);
    CHECK_ST(ml_parse(NULL, 0, 0, 0, &f), ML_E_EMPTY);
    CHECK_ST(ml_parse(NULL, 5, 0, 0, &f), ML_E_NULL);
    CHECK_ST(ml_parse(U("2"), 1, 0, 0, NULL), ML_E_NULL);
    CHECK_ST(ml_parse(U("2:7f:LUCH:VERTEX:ON:LAMP"), 24, 0, 2, &f), ML_E_BADARG);
    /* on failure the frame is zeroed, even if it held a good one */
    P("2:7f:LUCH:VERTEX:ON:LAMP", &f);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON", &f), ML_E_SHORT);
    CHECK(f.argc == 0 && f.len == 0 && f.id.len == 0 && f.noun.len == 0);

    /* v1 is removed: no frame that does not start "2:" */
    CHECK_ST(P("VERTEX:ON:LAMP:LUCH", &f), ML_E_VERSION);
    CHECK_ST(P("ALL:FIRE:DAILY:morning:ACHTUNG", &f), ML_E_VERSION);
    CHECK_ST(P("3:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("22:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("02:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P(" 2:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("2 :7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("2%3A7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("-2:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("2.:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);
    CHECK_ST(P("\xEF\xBC\x92:7f:LUCH:VERTEX:ON:LAMP", &f), ML_E_VERSION);

    /* header fields */
    CHECK_ST(P("2:7F:LUCH:VERTEX:ON:LAMP", &f), ML_E_ID);
    CHECK_ST(P("2:123456789:LUCH:VERTEX:ON:LAMP", &f), ML_E_ID);
    CHECK_ST(P("2:12345678:LUCH:VERTEX:ON:LAMP", &f), ML_OK);
    CHECK_ST(P("2::LUCH:VERTEX:ON:LAMP", &f), ML_E_ID);
    CHECK_ST(P("2:7f:luch:VERTEX:ON:LAMP", &f), ML_E_ADDRESS);
    CHECK_ST(P("2:7f:LUCH:vertex:ON:LAMP", &f), ML_E_ADDRESS);
    CHECK_ST(P("2:7f:LUCH:VERTEX:on:LAMP", &f), ML_E_VERB_SYNTAX);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LA%3AMP", &f), ML_E_NOUN_SYNTAX);
    CHECK_ST(P("2:7%66:LUCH:VERTEX:ON:LAMP", &f), ML_E_ID);          /* header fields are never escaped */
    CHECK_ST(P("2:7f:LU%43H:VERTEX:ON:LAMP", &f), ML_E_ADDRESS);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:x%zz", &f), ML_E_ESCAPE);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:%", &f), ML_E_ESCAPE);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:%2", &f), ML_E_ESCAPE);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:%3a%3A%25", &f), ML_OK);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:%7C", &f), ML_E_ESCAPE);    /* %7C is a record escape only */
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:a|b", &f), ML_OK);
    CHECK_ST(P("2:7f:LUCH:VERTEX:ON:LAMP:a:", &f), ML_OK);
    CHECK_ST(P("2:m1:A:B:DO:X:mzh:at 14%3A30, 100%25 sure", &f), ML_OK);
    CHECK_ST(P("2:m1:A:B:DO:X:mzh:at 14%3A30%2C 100%25 sure", &f), ML_E_ESCAPE);
}

static void t_parse_limits(void)
{
    GROUP("parse limits");
    static uint8_t buf[9000];
    ml_frame f;
    const char *head = "2:a1:A:B:OK:X:";
    size_t hl = strlen(head);
    memcpy(buf, head, hl);

    /* arguments longer than 256 are fine now: 1, 255, 256, 257, 300, 1000 */
    size_t lens[] = { 0, 1, 255, 256, 257, 300, 1000, 4000, ML_MAX_FRAME - 14u - 1u, ML_MAX_FRAME - 14u };
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++)
    {
        memset(buf + hl, 'x', lens[i]);
        ml_status st = ml_parse(buf, hl + lens[i], 0, 0, &f);
        if (hl + lens[i] <= ML_MAX_FRAME) { CHECK_ST(st, ML_OK); CHECK_U(f.args[0].len, lens[i]); CHECK_U(f.len, hl + lens[i]); }
        else { CHECK_ST(st, ML_E_TOO_LONG); }
    }
    /* the frame boundary: 4096 passes, 4097 does not */
    memset(buf + hl, 'x', 5000);
    CHECK_ST(ml_parse(buf, 4096, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, 4097, 0, 0, &f), ML_E_TOO_LONG);
    CHECK_ST(ml_parse(buf, 4095, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, 4096, 4096, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, 4096, 5000, 0, &f), ML_OK);          /* larger limits clamp to 4096 */
    CHECK_ST(ml_parse(buf, 4097, 5000, 0, &f), ML_E_TOO_LONG);
    CHECK_ST(ml_parse(buf, 4097, SIZE_MAX, 0, &f), ML_E_TOO_LONG);
    CHECK_ST(ml_parse(buf, 4096, SIZE_MAX, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, SIZE_MAX, 0, 0, &f), ML_E_TOO_LONG);
    /* leaf: 512 passes, 513 does not */
    CHECK_ST(ml_parse(buf, 512, ML_MAX_FRAME_LEAF, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, 513, ML_MAX_FRAME_LEAF, 0, &f), ML_E_TOO_LONG);
    CHECK_ST(ml_parse(buf, 511, 511, 0, &f), ML_OK);
    CHECK_ST(ml_parse(buf, 512, 511, 0, &f), ML_E_TOO_LONG);
    /* a declared limit of 1 refuses everything */
    CHECK_ST(ml_parse(buf, 24, 1, 0, &f), ML_E_TOO_LONG);
    /* the limit counts escaped bytes: 1366 colons escape to 4098 */
    memcpy(buf, head, hl);
    size_t k = 0;
    for (size_t i = 0; i < 1360; i++) { memcpy(buf + hl + k, "%3A", 3); k += 3; }
    CHECK_ST(ml_parse(buf, hl + k, 0, 0, &f), ML_OK);     /* 14 + 4080 = 4094 */
    for (size_t i = 0; i < 2; i++) { memcpy(buf + hl + k, "%3A", 3); k += 3; }
    CHECK_ST(ml_parse(buf, hl + k, 0, 0, &f), ML_E_TOO_LONG); /* 4100 */

    /* header field edges */
    char w[512];
    char id9[] = "123456789";
    snprintf(w, sizeof w, "2:%.8s:A:B:C:D", id9); CHECK_ST(P(w, &f), ML_OK);
    snprintf(w, sizeof w, "2:%.9s:A:B:C:D", id9); CHECK_ST(P(w, &f), ML_E_ID);
    char v16[] = "ABCDEFGHIJKLMNOPQ";
    snprintf(w, sizeof w, "2:a:A:B:%.15s:D", v16); CHECK_ST(P(w, &f), ML_OK);
    snprintf(w, sizeof w, "2:a:A:B:%.16s:D", v16); CHECK_ST(P(w, &f), ML_E_VERB_SYNTAX);
    char n64[65]; memset(n64, 'n', 64); n64[64] = 0;
    snprintf(w, sizeof w, "2:a:A:B:C:%.63s", n64); CHECK_ST(P(w, &f), ML_OK);
    snprintf(w, sizeof w, "2:a:A:B:C:%.64s", n64); CHECK_ST(P(w, &f), ML_E_NOUN_SYNTAX);
    char nd[40]; memset(nd, 'A', 32); nd[32] = 0;
    snprintf(w, sizeof w, "2:a:%.31s:B:C:D", nd); CHECK_ST(P(w, &f), ML_OK);
    snprintf(w, sizeof w, "2:a:%.32s:B:C:D", nd); CHECK_ST(P(w, &f), ML_E_ADDRESS);
    snprintf(w, sizeof w, "2:a:A:%.32s:C:D", nd); CHECK_ST(P(w, &f), ML_E_ADDRESS);
    /* 63-byte addresses in from and to, a 63-byte noun, 15-byte verb, 8-byte id, plus args */
    char a63[64]; memset(a63, 'b', 20); a63[20] = '/'; memset(a63 + 21, 'A', 31); a63[52] = '.'; memset(a63 + 53, 'c', 10); a63[63] = 0;
    snprintf(w, sizeof w, "2:12345678:%s:%s:ABCDEFGHIJKLMNO:%.63s:x", a63, a63, n64);
    CHECK_ST(P(w, &f), ML_OK);
    CHECK_U(f.from.len, 63); CHECK_U(f.to.len, 63);

    /* arguments: 16 pass, 17 do not */
    char a[256] = "2:a:A:B:C:D";
    size_t o = strlen(a);
    for (int i = 1; i <= 17; i++)
    {
        o += (size_t)sprintf(a + o, ":%d", i);
        ml_status st = ml_parse(U(a), o, 0, 0, &f);
        if (i <= 16) { CHECK_ST(st, ML_OK); CHECK_U(f.argc, (unsigned)i); }
        else { CHECK_ST(st, ML_E_ARGS); }
    }
    /* many empty arguments */
    memcpy(buf, "2:a:A:B:C:D", 11); o = 11;
    for (int i = 0; i < 17; i++) { buf[o++] = ':'; }
    CHECK_ST(ml_parse(buf, o, 0, 0, &f), ML_E_ARGS);
    CHECK_ST(ml_parse(buf, o - 1, 0, 0, &f), ML_OK);
    CHECK_U(f.argc, 16);
    /* thousands of colons: bounded, refused */
    memset(buf, ':', 4000); memcpy(buf, "2:a:A:B:C:D", 11);
    CHECK_ST(ml_parse(buf, 4000, 0, 0, &f), ML_E_ARGS);
}

/* An independent reference for strict UTF-8: decode to a code point, then insist
 * on the shortest form, no surrogate, nothing above U+10FFFF. */
static int ref_utf8(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        uint32_t c = s[i], cp, need;
        if (c < 0x80u) { i++; continue; }
        else if ((c & 0xE0u) == 0xC0u) { need = 1; cp = c & 0x1Fu; }
        else if ((c & 0xF0u) == 0xE0u) { need = 2; cp = c & 0x0Fu; }
        else if ((c & 0xF8u) == 0xF0u) { need = 3; cp = c & 0x07u; }
        else { return 0; }
        if (i + need >= n) { return 0; }
        for (uint32_t k = 1; k <= need; k++)
        {
            if ((s[i + k] & 0xC0u) != 0x80u) { return 0; }
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }
        if (need == 1 && cp < 0x80u) { return 0; }
        if (need == 2 && cp < 0x800u) { return 0; }
        if (need == 3 && cp < 0x10000u) { return 0; }
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) { return 0; }
        i += need + 1u;
    }
    return 1;
}

static void t_utf8(void)
{
    GROUP("utf8");
    CHECK(ml_utf8_valid(NULL, 0));
    CHECK(!ml_utf8_valid(NULL, 3));
    CHECK(ml_utf8_valid(U(""), 0));
    CHECK(ml_utf8_valid(U("x\0y"), 3));
    /* every sequence of one, two and three bytes, against the reference */
    for (unsigned a = 0; a < 256; a++)
    {
        uint8_t s1[1] = { (uint8_t)a };
        CHECK(ml_utf8_valid(s1, 1) == ref_utf8(s1, 1));
        for (unsigned b = 0; b < 256; b++)
        {
            uint8_t s2[2] = { (uint8_t)a, (uint8_t)b };
            CHECK(ml_utf8_valid(s2, 2) == ref_utf8(s2, 2));
            for (unsigned c = 0; c < 256; c++)
            {
                uint8_t s3[3] = { (uint8_t)a, (uint8_t)b, (uint8_t)c };
                if (ml_utf8_valid(s3, 3) != ref_utf8(s3, 3)) { CHECK(0); }
            }
        }
    }
    /* four bytes: every lead, every second byte, every third and fourth on a stride */
    for (unsigned a = 0xE0; a < 256; a++)
    {
        for (unsigned b = 0; b < 256; b++)
        {
            for (unsigned c = 0; c < 256; c += 5)
            {
                for (unsigned d = 0; d < 256; d += 3)
                {
                    uint8_t s4[4] = { (uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d };
                    if (ml_utf8_valid(s4, 4) != ref_utf8(s4, 4)) { CHECK(0); }
                }
            }
        }
    }
    /* the counts of valid code points: every scalar value, and only those, round-trips */
    long ok = 0;
    for (uint32_t cp = 0; cp < 0x110000u; cp++)
    {
        uint8_t e[4]; size_t n;
        if (cp < 0x80u) { e[0] = (uint8_t)cp; n = 1; }
        else if (cp < 0x800u) { e[0] = (uint8_t)(0xC0u | (cp >> 6)); e[1] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 2; }
        else if (cp < 0x10000u) { e[0] = (uint8_t)(0xE0u | (cp >> 12)); e[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); e[2] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 3; }
        else { e[0] = (uint8_t)(0xF0u | (cp >> 18)); e[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu)); e[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); e[3] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 4; }
        int want = !(cp >= 0xD800u && cp <= 0xDFFFu);
        if (ml_utf8_valid(e, n) != want) { CHECK(0); }
        ok += want;
    }
    CHECK_U(ok, 0x110000u - 0x800u);
    /* the sender refuses a payload that is not UTF-8 before it plans anything */
    ml_stream_out o;
    const uint8_t bad[] = { 'a', 0xFF };
    ml_str args[1] = { { bad, 2 } };
    CHECK_ST(ml_stream_out_init(&o, 0, ML_LIT("a1"), ML_LIT("A"), ML_LIT("B"), ML_LIT("X"), args, 1), ML_E_UTF8);
    CHECK_ST(ml_wire_code(ML_E_UTF8), ML_ARG);
    CHECK(strcmp(ml_status_name(ML_E_UTF8), "E_UTF8") == 0);
}

static void t_parse_bytes(void)
{
    GROUP("parse bytes");
    ml_frame f;
    /* NUL, CR, LF, 0xFF in an argument are data; a trailing newline is the noun's or arg's */
    const uint8_t a[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', ':', 'x', 0, '\r', '\n', 0xC3, 0xA9, 0x28 };
    CHECK_ST(ml_parse(a, sizeof a, 0, 0, &f), ML_OK);
    CHECK_U(f.args[0].len, 7);
    CHECK_ST(ml_parse(a, sizeof a, 0, ML_F_LINE, &f), ML_E_CTRL);
    /* but the frame is UTF-8 (SPEC section 9): a lone 0xFF is not */
    const uint8_t bad[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', ':', 'x', 0xFF };
    CHECK_ST(ml_parse(bad, sizeof bad, 0, 0, &f), ML_E_UTF8);
    CHECK_U(f.argc, 0);
    CHECK_ST(ml_parse(bad, sizeof bad, 0, ML_F_LINE, &f), ML_E_UTF8);
    const uint8_t nl[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', '\n' };
    CHECK_ST(ml_parse(nl, sizeof nl, 0, 0, &f), ML_E_NOUN_SYNTAX);     /* the transport strips the newline */
    CHECK_ST(ml_parse(nl, sizeof nl, 0, ML_F_LINE, &f), ML_E_NOUN_SYNTAX);
    const uint8_t cr[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', ':', '\r' };
    CHECK_ST(ml_parse(cr, sizeof cr, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(cr, sizeof cr, 0, ML_F_LINE, &f), ML_E_CTRL);
    const uint8_t nu[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', ':', 0 };
    CHECK_ST(ml_parse(nu, sizeof nu, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(nu, sizeof nu, 0, ML_F_LINE, &f), ML_E_CTRL);
    /* a NUL in the header is a grammar error, and does not end the frame early */
    const uint8_t hn[] = { '2', ':', 'a', 0, ':', 'A', ':', 'B', ':', 'C', ':', 'D' };
    CHECK_ST(ml_parse(hn, sizeof hn, 0, 0, &f), ML_E_ID);
    const uint8_t hn2[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', 0 };
    CHECK_ST(ml_parse(hn2, sizeof hn2, 0, 0, &f), ML_E_NOUN_SYNTAX);
    /* DEL, ESC and C1 bytes in an argument pass: it is the display layer's job */
    const uint8_t ct[] = { '2', ':', 'a', ':', 'A', ':', 'B', ':', 'C', ':', 'D', ':', 0x1B, '[', '3', '1', 'm', 0x7F };
    CHECK_ST(ml_parse(ct, sizeof ct, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(ct, sizeof ct, 0, ML_F_LINE, &f), ML_OK);
    /* bytes with the high bit in the header never pass */
    CHECK_ST(P("2:a:\xC3\x80:B:C:D", &f), ML_E_ADDRESS);
    CHECK_ST(P("2:\xC3\x80:A:B:C:D", &f), ML_E_ID);

    /* every prefix of a good frame: never a crash, and OK only when it is itself a frame */
    const char *w = "2:a3:ACHTUNG:MONOVIEW.mzh:OK:JOB:DAILY:morning:3h12m:2026-09-10T07%3A00";
    size_t wl = strlen(w);
    for (size_t n = 0; n <= wl; n++)
    {
        ml_status st = ml_parse(U(w), n, 0, 0, &f);
        if (st == ML_OK) { CHECK(n >= 24); CHECK_U(f.len, n); }
    }
    CHECK_ST(ml_parse(U(w), wl, 0, 0, &f), ML_OK);
    CHECK_ST(ml_parse(U(w), wl - 3, 0, 0, &f), ML_E_ESCAPE);   /* "...%3" */
    CHECK_ST(ml_parse(U(w), wl - 4, 0, 0, &f), ML_E_ESCAPE);   /* "...%"  */
    CHECK_ST(ml_parse(U(w), wl - 2, 0, 0, &f), ML_OK);         /* "...%3A0" is whole */

    /* every single-byte corruption of a good frame: no crash; OK frames re-validate */
    char c[128];
    for (size_t i = 0; i < wl; i++)
    {
        for (int b = 0; b < 256; b += 5)
        {
            memcpy(c, w, wl);
            c[i] = (char)b;
            ml_status st = ml_parse(U(c), wl, 0, 0, &f);
            if (st == ML_OK) { CHECK_U(f.len, wl); CHECK(f.argc <= 16); }
        }
    }
}

static void t_verbs(void)
{
    GROUP("verbs");
    ml_frame f;
    const char *names[] = { "PING", "PONG", "OK", "ERR", "GET", "SET", "DO", "PUB", "REG", "FIRE", "AUTH", "NEW", "STOP", "MORE", "END" };
    for (size_t i = 0; i < 15; i++)
    {
        char w[64];
        snprintf(w, sizeof w, "2:a:A:B:%s:X", names[i]);
        CHECK_ST(P(w, &f), ML_OK);
        CHECK_U(ml_verb_of(U(w), &f), i + 1);
    }
    const char *w = "2:a:A:B:OKK:X";
    P(w, &f); CHECK_U(ml_verb_of(U(w), &f), ML_VB_OTHER);
    w = "2:a:A:B:O:X";
    P(w, &f); CHECK_U(ml_verb_of(U(w), &f), ML_VB_OTHER);
    CHECK_U(ml_verb_of(NULL, &f), ML_VB_OTHER);
    CHECK(!ml_span_is(U("abc"), 3, (ml_span){ 2, 5 }, U("c"), 1));
    CHECK(ml_span_is(U("abc"), 3, (ml_span){ 2, 1 }, U("c"), 1));
    CHECK(!ml_span_is(U("abc"), 3, (ml_span){ 0xFFFFFFFFu, 1 }, U("c"), 1));
    CHECK(ml_span_is(U("abc"), 3, (ml_span){ 3, 0 }, U(""), 0));
}

/* ---------- build ---------- */

static ml_msg M(const char *id, const char *from, const char *to, const char *verb, const char *noun,
                const ml_str *args, uint32_t argc)
{
    ml_msg m;
    m.id = (ml_str){ U(id), strlen(id) }; m.from = (ml_str){ U(from), strlen(from) };
    m.to = (ml_str){ U(to), strlen(to) }; m.verb = (ml_str){ U(verb), strlen(verb) };
    m.noun = (ml_str){ U(noun), strlen(noun) }; m.args = args; m.argc = argc;
    return m;
}

static void t_build(void)
{
    GROUP("build");
    uint8_t out[8192];
    size_t n;
    ml_str one[1] = { ML_LIT("at 14:30, 100% sure") };
    ml_msg m = M("a3", "ACHTUNG", "MONOVIEW", "OK", "JOB", one, 1);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:a3:ACHTUNG:MONOVIEW:OK:JOB:at 14%3A30, 100%25 sure"), SL("2:a3:ACHTUNG:MONOVIEW:OK:JOB:at 14%3A30, 100%25 sure")));
    CHECK_U(out[n], 0);
    m = M("7f", "LUCH", "VERTEX", "ON", "LAMP", NULL, 0);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:7f:LUCH:VERTEX:ON:LAMP"), 24));
    ml_str rec[1] = { ML_LIT("CLASS|09:00|10:30|Lecture|Room 1") };
    m = M("g1", "GOVERNOR", "UKAZ", "OK", "AGENDA", rec, 1);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK(bytes_eq(out, n, U("2:g1:GOVERNOR:UKAZ:OK:AGENDA:CLASS|09%3A00|10%3A30|Lecture|Room 1"), SL("2:g1:GOVERNOR:UKAZ:OK:AGENDA:CLASS|09%3A00|10%3A30|Lecture|Room 1")));

    /* header validation */
    m = M("7F", "LUCH", "VERTEX", "ON", "LAMP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ID);
    m = M("", "LUCH", "VERTEX", "ON", "LAMP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ID);
    m = M("a", "luch", "VERTEX", "ON", "LAMP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ADDRESS);
    m = M("a", "LUCH", "ver", "ON", "LAMP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ADDRESS);
    m = M("a", "LUCH", "VERTEX", "on", "LAMP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_VERB_SYNTAX);
    m = M("a", "LUCH", "VERTEX", "ON", "LA:MP", NULL, 0); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_NOUN_SYNTAX);
    m = M("a", "LUCH", "VERTEX", "ON", "LAMP", NULL, 1); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_NULL);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, NULL, &n), ML_E_NULL);
    CHECK_ST(ml_build(out, sizeof out, 0, 4, &m, &n), ML_E_BADARG);
    ml_str nl[1] = { { NULL, 3 } };
    m = M("a", "LUCH", "VERTEX", "ON", "LAMP", nl, 1); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_NULL);

    /* argument count: 16 builds, 17 does not */
    ml_str many[17];
    for (int i = 0; i < 17; i++) { many[i] = (ml_str){ U("x"), 1 }; }
    m = M("a", "A", "B", "C", "D", many, 16); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    m = M("a", "A", "B", "C", "D", many, 17); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ARGS);
    m = M("a", "A", "B", "C", "D", many, 0xFFFFFFFFu); CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_ARGS);

    /* frame limit: exactly 4096 and 4097; a long argument */
    static uint8_t big[5000];
    memset(big, 'x', sizeof big);
    ml_str bigarg[1] = { { big, 0 } };
    m = M("a1", "A", "B", "OK", "X", bigarg, 1);          /* "2:a1:A:B:OK:X:" = 14 */
    for (size_t len = 4080; len <= 4085; len++)
    {
        bigarg[0].n = len;
        ml_status st = ml_build(out, sizeof out, 0, 0, &m, &n);
        if (14 + len <= 4096) { CHECK_ST(st, ML_OK); CHECK_U(n, 14 + len); }
        else { CHECK_ST(st, ML_E_TOO_LONG); }
    }
    bigarg[0].n = 4082;
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK_U(n, 4096);
    CHECK_ST(ml_build(out, sizeof out, 4096, 0, &m, &n), ML_OK);
    CHECK_ST(ml_build(out, sizeof out, 4095, 0, &m, &n), ML_E_TOO_LONG);
    CHECK_ST(ml_build(out, sizeof out, 100000, 0, &m, &n), ML_OK);
    bigarg[0].n = 498; CHECK_ST(ml_build(out, sizeof out, ML_MAX_FRAME_LEAF, 0, &m, &n), ML_OK);   /* 512 */
    bigarg[0].n = 499; CHECK_ST(ml_build(out, sizeof out, ML_MAX_FRAME_LEAF, 0, &m, &n), ML_E_TOO_LONG);
    bigarg[0].n = 5000; CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_TOO_LONG);
    /* escaping counts: 1360 colons -> 4080 */
    static uint8_t colons[2000];
    memset(colons, ':', sizeof colons);
    ml_str ca[1] = { { colons, 1360 } };
    m = M("a1", "A", "B", "OK", "X", ca, 1);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK); CHECK_U(n, 14 + 4080);
    ca[0].n = 1361; CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_TOO_LONG);
    /* cap boundaries, with a canary */
    ml_str s1[1] = { ML_LIT("a:b") };
    m = M("a1", "A", "B", "OK", "X", s1, 1);             /* 2:a1:A:B:OK:X:a%3Ab = 19 */
    for (size_t cap = 0; cap <= 22; cap++)
    {
        guard g; guard_init(&g, cap);
        n = 0;
        ml_status st = ml_build(g.p, cap, 0, 0, &m, &n);
        if (cap < 19) { CHECK_ST(st, ML_E_SPACE); } else { CHECK_ST(st, ML_OK); CHECK_U(n, 19); CHECK(g.p[19] == (cap > 19 ? 0 : 0xA5)); }
        CHECK(guard_ok(&g));
    }
    CHECK_ST(ml_build_size(0, 0, &m, &n), ML_OK); CHECK_U(n, 19);
    CHECK_ST(ml_build(NULL, 0, 0, 0, &m, &n), ML_E_SPACE);

    /* ML_F_LINE refuses CR, LF and NUL in arguments */
    const uint8_t crlf[] = { 'a', '\r' };
    ml_str ca2[1] = { { crlf, 2 } };
    m = M("a1", "A", "B", "OK", "X", ca2, 1);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK_ST(ml_build(out, sizeof out, 0, ML_F_LINE, &m, &n), ML_E_CTRL);
    const uint8_t zero[] = { 0 };
    ml_str za[1] = { { zero, 1 } };
    m = M("a1", "A", "B", "OK", "X", za, 1);
    CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
    CHECK_ST(ml_build(out, sizeof out, 0, ML_F_LINE, &m, &n), ML_E_CTRL);

    /* source overlapping destination is refused, not corrupted */
    uint8_t shared[64];
    memcpy(shared, "hello", 5);
    ml_str sa[1] = { { shared, 5 } };
    m = M("a1", "A", "B", "OK", "X", sa, 1);
    CHECK_ST(ml_build(shared, sizeof shared, 0, 0, &m, &n), ML_E_OVERLAP);
    CHECK(memcmp(shared, "hello", 5) == 0);

    /* a built frame parses back to the same values, for every ASCII byte value as the lone argument; a byte over 0x7F alone is not UTF-8 */
    for (unsigned b = 0; b < 256; b++)
    {
        uint8_t v[2] = { (uint8_t)b, (uint8_t)(b ^ 0x3A) };
        ml_str va[2] = { { v, 1 }, { v, 2 } };
        m = M("a1", "A.x", "dom/B", "OK", "X.y", va, 2);
        if (b >= 0x80u) { CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_E_UTF8); continue; } /* not UTF-8 */
        CHECK_ST(ml_build(out, sizeof out, 0, 0, &m, &n), ML_OK);
        ml_frame f;
        CHECK_ST(ml_parse(out, n, 0, 0, &f), ML_OK);
        CHECK_U(f.argc, 2);
        uint8_t d[8]; size_t dl;
        CHECK_ST(ml_unescape(d, sizeof d, out + f.args[0].off, f.args[0].len, &dl), ML_OK);
        CHECK(bytes_eq(d, dl, v, 1));
        CHECK_ST(ml_unescape(d, sizeof d, out + f.args[1].off, f.args[1].len, &dl), ML_OK);
        CHECK(bytes_eq(d, dl, v, 2));
    }
}

static void t_status(void)
{
    GROUP("status");
    for (int s = 0; s < (int)ML_E_COUNT_; s++)
    {
        const char *nm = ml_status_name((ml_status)s);
        if (s > 11 && s < 32) { CHECK(strcmp(nm, "?") == 0); continue; }
        CHECK(strcmp(nm, "?") != 0);
        ml_status w = ml_wire_code((ml_status)s);
        CHECK((int)w >= 0 && (int)w <= 11);
        if (s == 0) { CHECK(w == ML_OK); } else { CHECK(w != ML_OK); }
        if (s >= 1 && s <= 11) { CHECK((int)w == s); CHECK(ml_code_noun((ml_status)s) != NULL); }
        else { CHECK(ml_code_noun((ml_status)s) == NULL); }
    }
    CHECK(strcmp(ml_status_name((ml_status)9999), "?") == 0);
    CHECK_ST(ml_wire_code((ml_status)9999), ML_INTERNAL);
    CHECK_ST(ml_wire_code(ML_E_ESCAPE), ML_ARG);
    CHECK_ST(ml_wire_code(ML_E_ARGS), ML_ARGC);
    CHECK_ST(ml_wire_code(ML_E_FULL), ML_BUSY);
    CHECK(ml_code_known(U("ARGC"), 4)); CHECK(ml_code_known(U("INTERNAL"), 8)); CHECK(ml_code_known(U("OK"), 2) == 1 ? 0 : 1);
    CHECK(!ml_code_known(U("ARG"), 4)); CHECK(!ml_code_known(U("arg"), 3)); CHECK(!ml_code_known(U(""), 0));
    CHECK(!ml_code_known(U("FAIL"), 4)); CHECK(!ml_code_known(NULL, 3));
    for (int s = 1; s <= 11; s++) { const char *c = ml_code_noun((ml_status)s); CHECK(ml_code_known(U(c), strlen(c))); }
}

void test_codec(void)
{
    t_status();
    t_unescape_exhaustive();
    t_escape_roundtrip_all_small();
    t_escape_edges();
    t_record();
    t_address();
    t_tokens();
    t_parse_basic();
    t_parse_limits();
    t_parse_bytes();
    t_utf8();
    t_verbs();
    t_build();
}
