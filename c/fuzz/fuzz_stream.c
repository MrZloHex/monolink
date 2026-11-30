/* stream reassembly fed arbitrary frame sequences, against a model; sender round trips */
#include "fuzz_common.h"

typedef struct { int state; unsigned seen; char noun[80]; size_t nl; } model;

static unsigned num(const uint8_t *p, size_t n, int *bad)
{
    unsigned v = 0; *bad = 0;
    if (n == 0 || (n > 1 && p[0] == '0')) { *bad = 1; return 0; }
    for (size_t i = 0; i < n; i++) { if (p[i] < '0' || p[i] > '9') { *bad = 1; return 0; } if (v < 1000) { v = v * 10 + (unsigned)(p[i] - '0'); } }
    return v;
}

static void feed_one(ml_stream *s, model *m, const uint8_t *w, size_t wn)
{
    ml_frame f;
    if (ml_parse(w, wn, 0, 0, &f) != ML_OK) { return; }
    ml_stream_event ev; uint32_t seq;
    MUST(ml_stream_feed(s, w, &f, &ev, &seq) == ML_OK);
    ml_verb v = ml_verb_of(w, &f);
    int expect_viol = 0; /* model */
    if (m->state == 3) { expect_viol = 1; }
    else if (m->state == 2) { expect_viol = 1; m->state = 3; }
    else if (v == ML_VB_OK) { if (m->state == 1) { expect_viol = 1; m->state = 3; } else { m->state = 2; } }
    else if (v == ML_VB_ERR) { m->state = 2; }
    else if (v == ML_VB_MORE)
    {
        int bad = 0; unsigned n = f.argc ? num(w + f.args[0].off, f.args[0].len, &bad) : (bad = 1, 0u);
        if (bad || n == 0 || n > 64) { expect_viol = 1; m->state = 3; }
        else if (m->state == 1 && !(f.noun.len == m->nl && memcmp(w + f.noun.off, m->noun, m->nl) == 0)) { expect_viol = 1; m->state = 3; }
        else if (n != m->seen + 1) { expect_viol = 1; m->state = 3; }
        else { if (m->state == 0) { m->nl = f.noun.len; memcpy(m->noun, w + f.noun.off, m->nl); } m->state = 1; m->seen = n; }
    }
    else if (v == ML_VB_END)
    {
        int bad = 0; unsigned c = (f.argc == 1) ? num(w + f.args[0].off, f.args[0].len, &bad) : (bad = 1, 0u);
        if (m->state == 0 || bad || c < 1 || c > 64 || !(f.noun.len == m->nl && memcmp(w + f.noun.off, m->noun, m->nl) == 0) || c != m->seen) { expect_viol = 1; m->state = 3; }
        else { m->state = 2; }
    }
    else { expect_viol = 1; m->state = 3; }
    MUST((ev == ML_SE_VIOLATION) == (expect_viol != 0));
    MUST(s->seen <= 64);
    MUST((int)s->state == m->state);
    if (ev == ML_SE_PART) { MUST(seq == s->seen); }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) { return 0; }
    ml_stream s; model m; ml_stream_init(&s); memset(&m, 0, sizeof m);
    if (data[0] & 1)
    {
        /* raw mode: frames separated by '\n' */
        size_t st = 1;
        for (size_t i = 1; i <= size; i++) { if (i == size || data[i] == '\n') { feed_one(&s, &m, data + st, i - st); st = i + 1; } }
    }
    else
    {
        /* structured mode: each 3 bytes pick a verb, a noun and a numeral; frames are built, so many are valid */
        static const char *nouns[3] = { "X", "Y", "AGENDA.LIST" };
        static const char *nums[] = { "1", "2", "3", "4", "0", "01", "64", "65", "-1", "", "x", "18446744073709551617", "63", "5", "6" };
        cur c = { data + 1, size - 1 };
        while (c.n >= 3)
        {
            uint8_t a = cu8(&c), b = cu8(&c), d = cu8(&c);
            const char *verbs[] = { "MORE", "MORE", "MORE", "END", "OK", "ERR", "PUB" };
            const char *verb = verbs[a % 7];
            /* bias towards a well-formed run: the numeral usually is next expected */
            char numbuf[16];
            const char *nm = nums[d % 15];
            if (d & 0x80) { snprintf(numbuf, sizeof numbuf, "%u", s.seen + 1u); nm = numbuf; }
            if (!strcmp(verb, "END") && (d & 0x40)) { snprintf(numbuf, sizeof numbuf, "%u", s.seen); nm = numbuf; }
            ml_str args[2] = { { (const uint8_t *)nm, strlen(nm) }, { (const uint8_t *)"p", 1 } };
            uint32_t argc = (b & 8) ? 2 : (!strcmp(verb, "MORE") || !strcmp(verb, "END") ? 1u : 0u);
            if (!strcmp(verb, "ERR")) { args[0] = (ml_str){ (const uint8_t *)"BUSY", 4 }; argc = 1; }
            ml_msg msg = { ML_LIT("a1"), ML_LIT("SRV"), ML_LIT("ME"), { (const uint8_t *)verb, strlen(verb) }, { (const uint8_t *)nouns[b % 3 == 2 ? (b & 16 ? 2 : 0) : b % 3], strlen(nouns[b % 3 == 2 ? (b & 16 ? 2 : 0) : b % 3]) }, args, argc };
            uint8_t w[256]; size_t wn;
            if (ml_build(w, sizeof w, 0, 0, &msg, &wn) == ML_OK) { feed_one(&s, &m, w, wn); }
        }
    }
    /* sender: payload from the input, planned and replayed through the receiver */
    if (size >= 4)
    {
        size_t maxf = (size_t[]){ 64, 100, 512, 1000, 4096 }[data[1] % 5];
        ml_str pay[40]; size_t pc = 0, at = 2;
        while (at < size && pc < 40) { size_t l = data[at] % 64; at++; if (l > size - at) { l = size - at; } pay[pc].p = data + at; pay[pc].n = l; pc++; at += l; }
        ml_stream_out o;
        ml_status is = ml_stream_out_init(&o, maxf, ML_LIT("a1"), ML_LIT("SRV"), ML_LIT("ME"), ML_LIT("X"), pay, pc);
        if (is == ML_OK)
        {
            ml_stream rs; ml_stream_init(&rs);
            size_t got = 0; uint8_t out[4200]; size_t n;
            while (ml_stream_out_next(&o, out, sizeof out, &n) == ML_OK)
            {
                MUST(n <= maxf);
                ml_frame f; ml_stream_event ev; uint32_t sq;
                MUST(ml_parse(out, n, maxf, 0, &f) == ML_OK);
                MUST(ml_stream_feed(&rs, out, &f, &ev, &sq) == ML_OK && ev != ML_SE_VIOLATION);
                for (uint32_t k = (ev == ML_SE_PART); ev == ML_SE_PART && k < f.argc; k++)
                {
                    uint8_t d[4200]; size_t dn;
                    MUST(ml_unescape(d, sizeof d, out + f.args[k].off, f.args[k].len, &dn) == ML_OK);
                    MUST(got < pc && dn == pay[got].n && (dn == 0 || memcmp(d, pay[got].p, dn) == 0));
                    got++;
                }
            }
            MUST(got == pc && rs.state == ML_ST_DONE);
        }
        else
        {
            MUST(is == ML_E_TOO_LONG || is == ML_ARGC || is == ML_E_UTF8);
            int allok = 1; for (size_t k = 0; k < pc; k++) { if (!r_utf8(pay[k].p, pay[k].n)) { allok = 0; } }
            if (pc > 0) { MUST((is == ML_E_UTF8) == !allok); } /* checked before anything is planned */
        }
    }
    return 0;
}
