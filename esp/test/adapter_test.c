/*
 * The board's proto layer (main/src/proto.c, main/inc/proto.h) against the
 * frame cases of the conformance table. What the core accepts the board takes
 * if it is within what the board holds, and what the core refuses the board
 * refuses; the values come out of proto_arg and proto_text as the table says.
 *
 * The board keeps C strings and takes a message as one frame, so it parses
 * with ML_F_LINE: a case with a CR, LF or NUL anywhere is refused whole, and
 * is refused here too. Cases that depend on a limit or a line mode the board
 * does not have (its own limit is PROTO_MAX_FRAME; it is not a line
 * transport) are not asked of it.
 */
#include "t.h"
#include "json.h"
#include "proto.h"
#include "mlrx.h"

static const char *S(const jv *o, const char *k) { const jv *v = jget(o, k); return (v && v->t == J_STR) ? v->s : ""; }
static size_t SN(const jv *o, const char *k) { const jv *v = jget(o, k); return (v && v->t == J_STR) ? v->n : 0; }
static int boolv(const jv *o, const char *k, int d) { const jv *v = jget(o, k); return v && v->t == J_BOOL ? v->b : d; }
static double numv(const jv *o, const char *k, double d) { const jv *v = jget(o, k); return v && v->t == J_NUM ? v->num : d; }

static int hexv(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static int has_nul(const char *s, size_t n) { return n && memchr(s, 0, n) != NULL; }
static int has_ctrl(const char *s, size_t n) { return n && (memchr(s, 0, n) || memchr(s, '\r', n) || memchr(s, '\n', n)); }

static void frame_case(const jv *c, const uint8_t *wire, size_t wl)
{
    GROUP("board parse");
    const char *name = S(c, "name");
    int ok = boolv(c, "ok", 1);
    static proto_frame_t f;

    if (!ok)
    {
        /* a refusal that is about a limit or a mode the board does not have is not its to give */
        if (numv(c, "max_frame", 0) != 0 || boolv(c, "line", 0)) { return; }
        t_checks++;
        if (proto_parse((const char *)wire, wl, &f) == ESP_OK)
        { t_failed++; fprintf(stderr, "FAIL board parse [%s]: accepted, want a refusal\n", name); }
        return;
    }

    esp_err_t rc = proto_parse((const char *)wire, wl, &f);
    t_checks++;
    if (has_ctrl((const char *)wire, wl))
    {
        if (rc == ESP_OK) { t_failed++; fprintf(stderr, "FAIL board parse [%s]: a CR, LF or NUL was accepted\n", name); }
        return;
    }
    if (wl > PROTO_MAX_FRAME)
    {
        if (rc == ESP_OK) { t_failed++; fprintf(stderr, "FAIL board parse [%s]: %zu bytes accepted, limit %d\n", name, wl, PROTO_MAX_FRAME); }
        return;
    }
    if (rc != ESP_OK) { t_failed++; fprintf(stderr, "FAIL board parse [%s]: refused\n", name); return; }
    CHECK(f.version == 2);

    struct { const char *k; const char *got; } hdr[] = { { "id", f.id }, { "from", f.from }, { "to", f.to }, { "verb", f.verb }, { "noun", f.noun } };
    for (size_t i = 0; i < 5; i++)
    {
        if (!jget(c, hdr[i].k)) { continue; }
        t_checks++;
        if (strcmp(hdr[i].got, S(c, hdr[i].k)) != 0)
        { t_failed++; fprintf(stderr, "FAIL board parse [%s]: %s is \"%s\"\n", name, hdr[i].k, hdr[i].got); }
    }

    const jv *args = jget(c, "args");
    if (args)
    {
        CHECK_U(f.argc, args->cnt);
        static char buf[PROTO_MAX_FRAME + 1], text[PROTO_MAX_FRAME + 1];
        size_t o = 0;
        for (size_t i = 0; i < args->cnt && i < f.argc; i++)
        {
            int n = proto_arg(&f, i, buf, sizeof buf);
            t_checks++;
            if (n < 0 || !bytes_eq((const uint8_t *)buf, (size_t)n, (const uint8_t *)args->items[i].s, args->items[i].n))
            { t_failed++; fprintf(stderr, "FAIL board parse [%s]: arg %zu differs\n", name, i); }
            if (i == 0 && f.arg1[0] && strlen(f.arg1) < PROTO_MAX_FIELD - 1) { CHECK(strcmp(f.arg1, args->items[0].s) == 0); }
            if (i) { text[o++] = ':'; }
            memcpy(text + o, args->items[i].s, args->items[i].n);
            o += args->items[i].n;
        }
        text[o] = '\0';
        int tl = proto_text(&f);
        t_checks++;
        if (tl < 0 || (size_t)tl != o || strcmp(f.tail, text) != 0)
        { t_failed++; fprintf(stderr, "FAIL board parse [%s]: proto_text differs\n", name); }
    }
    const jv *lens = jget(c, "arg_lens");
    if (lens)
    {
        CHECK_U(f.argc, lens->cnt);
        static char buf[PROTO_MAX_FRAME + 1];
        for (size_t i = 0; i < lens->cnt && i < f.argc; i++)
        { CHECK_U(proto_arg(&f, i, buf, sizeof buf), (size_t)lens->items[i].num); }
    }
}

static void parse_cases(const jv *t)
{
    const jv *a = jget(t, "parse");
    for (size_t i = 0; a && i < a->cnt; i++)
    { frame_case(&a->items[i], (const uint8_t *)S(&a->items[i], "wire"), SN(&a->items[i], "wire")); }
    a = jget(t, "parse_lenient");
    for (size_t i = 0; a && i < a->cnt; i++)
    { frame_case(&a->items[i], (const uint8_t *)S(&a->items[i], "wire"), SN(&a->items[i], "wire")); }

    a = jget(t, "parse_bytes");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const char *h = S(&a->items[i], "wire_hex");
        size_t hn = SN(&a->items[i], "wire_hex");
        uint8_t *w = malloc(hn / 2 + 1);
        for (size_t k = 0; k + 1 < hn; k += 2) { w[k / 2] = (uint8_t)(hexv(h[k]) * 16 + hexv(h[k + 1])); }
        frame_case(&a->items[i], w, hn / 2);
        free(w);
    }

    a = jget(t, "parse_gen");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        size_t hn = SN(c, "head"), tn = SN(c, "tail"), fn = SN(c, "fill"), n = (size_t)numv(c, "n", 0);
        uint8_t *w = malloc(hn + fn * n + tn + 1);
        memcpy(w, S(c, "head"), hn);
        for (size_t k = 0; k < n; k++) { memcpy(w + hn + k * fn, S(c, "fill"), fn); }
        memcpy(w + hn + fn * n, S(c, "tail"), tn);
        frame_case(c, w, hn + fn * n + tn);
        free(w);
    }
}

/* proto_build_v2 takes "VERB:NOUN[:ARG...]": only a case whose arguments hold no ':' and
 * no NUL can be said in it, and no limit of the case may be one the builder has not. */
static void encode_cases(const jv *t)
{
    GROUP("board encode");
    const jv *a = jget(t, "encode");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        if (numv(c, "version", 2) != 2 || numv(c, "max_frame", 0) != 0) { continue; }
        const jv *args = jget(c, "args");
        int usable = 1;
        char payload[8200];
        size_t o = (size_t)snprintf(payload, sizeof payload, "%s:%s", S(c, "verb"), S(c, "noun"));
        for (size_t k = 0; args && k < args->cnt; k++)
        {
            if (memchr(args->items[k].s, ':', args->items[k].n) || has_nul(args->items[k].s, args->items[k].n)) { usable = 0; break; }
            payload[o++] = ':';
            memcpy(payload + o, args->items[k].s, args->items[k].n);
            o += args->items[k].n;
        }
        payload[o] = '\0';
        if (strchr(S(c, "verb"), ':') || strchr(S(c, "noun"), ':')) { usable = 0; }   /* a colon in a header field cannot be said in a payload */
        if (!usable || has_nul(S(c, "verb"), SN(c, "verb"))) { continue; }
        static char out[8200];
        int n = proto_build_v2(out, sizeof out, S(c, "id"), S(c, "from"), S(c, "to"), payload);
        if (!boolv(c, "ok", 1)) { CHECK(n < 0); continue; }
        t_checks++;
        if (n < 0 || !bytes_eq((const uint8_t *)out, (size_t)n, (const uint8_t *)S(c, "wire"), SN(c, "wire")))
        { t_failed++; fprintf(stderr, "FAIL board encode [%s]: \"%.*s\"\n", S(c, "name"), n < 0 ? 5 : n, n < 0 ? "<err>" : out); }
    }
}

/* What is the board's alone: its limit, its buffers, its newline. */
static void own_cases(void)
{
    GROUP("board own");
    static proto_frame_t f;
    static char wire[PROTO_MAX_FRAME + 8], buf[PROTO_MAX_FRAME + 8];

    /* the declared limit is the real one: a frame of exactly PROTO_MAX_FRAME is held, one more is not */
    const char *head = "2:a1:A:B:OK:X:";
    size_t hl = strlen(head);
    memcpy(wire, head, hl);
    for (size_t extra = 0; extra < 2; extra++)
    {
        size_t n = PROTO_MAX_FRAME - hl + extra;
        memset(wire + hl, 'x', n);
        esp_err_t rc = proto_parse(wire, hl + n, &f);
        CHECK(extra == 0 ? rc == ESP_OK : rc != ESP_OK);
        if (extra == 0)
        {
            CHECK_U(proto_arg(&f, 0, buf, sizeof buf), n);
            CHECK_U(strlen(f.tail), n);
            CHECK_U(strlen(f.arg1), PROTO_MAX_FIELD - 1);   /* arg1 is a word; a long one is cut, proto_arg has it all */
        }
    }
    /* the longest tail the shortest header leaves: the board holds it whole */
    memcpy(wire, "2:a:A:B:C:D:", 12);
    size_t n2 = 12;
    while (n2 + 3 <= PROTO_MAX_FRAME) { memcpy(wire + n2, "%3A", 3); n2 += 3; }
    CHECK_U(n2, PROTO_MAX_FRAME);
    CHECK(proto_parse(wire, n2, &f) == ESP_OK);
    CHECK_U(strlen(f.tail), PROTO_MAX_TAIL);
    CHECK_U(proto_text(&f), (PROTO_MAX_FRAME - 12) / 3);

    /* an argument over the old 256-byte field limit goes through both ways */
    char payload[400] = "OK:X:";
    memset(payload + 5, 'y', 300);
    payload[305] = '\0';
    int bn = proto_build_v2(buf, sizeof buf, "a1", "A", "B", payload);
    CHECK_U(bn, strlen("2:a1:A:B:OK:X:") + 300);
    CHECK(proto_parse(buf, (size_t)bn, &f) == ESP_OK);
    CHECK_U(proto_arg(&f, 0, wire, sizeof wire), 300);

    /* no newline is added; a '%' in a payload goes out as %25; a payload that is no frame is refused */
    bn = proto_build_v2(buf, sizeof buf, "a1", "A", "B", "OK:X:100%");
    CHECK(bn == (int)strlen("2:a1:A:B:OK:X:100%25") && strcmp(buf, "2:a1:A:B:OK:X:100%25") == 0);
    CHECK(proto_build_v2(buf, sizeof buf, "a1", "A", "B", "OK") < 0);
    CHECK(proto_build_v2(buf, sizeof buf, "a1", "A", "B", "ok:X") < 0);
    CHECK(proto_build_v2(buf, sizeof buf, "A!", "A", "B", "OK:X") < 0);
    CHECK(proto_build_v2(buf, sizeof buf, "a1", "A", "B", "OK:X:\xff") < 0);   /* not UTF-8 */
    CHECK(proto_build_v2(buf, 8, "a1", "A", "B", "OK:X") < 0);                 /* does not fit */
    CHECK(proto_build_v2(buf, sizeof("2:a1:A:B:OK:X"), "a1", "A", "B", "OK:X") == (int)strlen("2:a1:A:B:OK:X"));

    /* v1 is refused, and a frame the hub would never send */
    CHECK(proto_parse("ON:LAMP:VERTEX:LUCH", 19, &f) != ESP_OK);
    CHECK(proto_parse("2:a:A:B:C:D:\xff", 13, &f) != ESP_OK);
    CHECK(proto_parse("2:a:A:B:C:D\n", 12, &f) != ESP_OK);   /* a newline is not trimmed: it is not a noun */

    /* the first argument is cut for arg1 where it would split an escape; the whole is in proto_arg */
    memcpy(wire, "2:a:A:B:C:D:", 12);
    size_t w = 12;
    for (size_t k = 0; k < PROTO_MAX_FIELD - 2; k++) { wire[w++] = 'z'; }
    memcpy(wire + w, "%3Aqq", 5);
    w += 5;
    CHECK(proto_parse(wire, w, &f) == ESP_OK);
    CHECK_U(strlen(f.arg1), PROTO_MAX_FIELD - 2);
    CHECK_U(proto_arg(&f, 0, buf, sizeof buf), PROTO_MAX_FIELD - 2 + 3);
    CHECK_U(proto_arg(&f, 0, buf, PROTO_MAX_FIELD), (size_t)-1);   /* needs a byte more for its NUL */
}

/* One message, one frame (mlrx.h), and a frame that is not a clean line is not one. */
static int delivered;
static char got[8][PROTO_MAX_FRAME + 1];
static size_t gotn[8];

static void feed(mlrx_t *r, const char *d, size_t n, bool frame_done, bool fin)
{
    mlrx_event ev = mlrx_feed(r, d, n, frame_done, fin);
    if (ev == MLRX_MESSAGE && delivered < 8) { memcpy(got[delivered], r->buf, r->len); gotn[delivered] = r->len; delivered++; }
    else if (ev == MLRX_TOO_LONG) { delivered += 100; }
}

static void message_cases(void)
{
    GROUP("board message");
    static char store[PROTO_MAX_FRAME];
    static proto_frame_t f;
    mlrx_t r;
    mlrx_init(&r, store, sizeof store);

    /* a text that carries a second frame in its argument: still ONE message, and refused whole */
    const char *forged = "2:a1:HUB:RAPORT:PUB:PLACE:Kishinev\n2:x:FORGED:RAPORT:DO:CERT:AAAA";
    delivered = 0;
    feed(&r, forged, strlen(forged), true, true);
    CHECK(delivered == 1);
    CHECK(delivered == 1 && gotn[0] == strlen(forged));
    CHECK(proto_parse(got[0], gotn[0], &f) != ESP_OK);
    /* CR and NUL the same, wherever they sit, and in a frame that is otherwise clean */
    const char *cr = "2:a1:HUB:RAPORT:PUB:PLACE:a\rb";
    CHECK(proto_parse(cr, strlen(cr), &f) != ESP_OK);
    CHECK(proto_parse("2:a1:HUB:RAPORT:PUB:PLACE:a\0b", 29, &f) != ESP_OK);
    CHECK(proto_parse("2:a1:HUB:RAPORT:PUB:PLACE:ab", 28, &f) == ESP_OK);
    CHECK(proto_parse("2:a1:HUB:RAPORT:PUB:PLACE:ab\n", 29, &f) != ESP_OK);

    /* a message in several reads of one WebSocket frame */
    delivered = 0;
    const char *m = "2:a1:HUB:RAPORT:OK:X:0123456789";
    size_t ml = strlen(m);
    feed(&r, m, 10, false, true);
    feed(&r, m + 10, 10, false, true);
    CHECK(delivered == 0);
    feed(&r, m + 20, ml - 20, true, true);
    CHECK(delivered == 1 && gotn[0] == ml && memcmp(got[0], m, ml) == 0);

    /* fragments: WebSocket frames without FIN are held until the one with it */
    delivered = 0;
    feed(&r, m, 12, true, false);
    CHECK(delivered == 0);
    feed(&r, m + 12, 7, true, false);
    CHECK(delivered == 0);
    feed(&r, m + 19, ml - 19, true, true);
    CHECK(delivered == 1 && gotn[0] == ml && memcmp(got[0], m, ml) == 0 && proto_parse(got[0], gotn[0], &f) == ESP_OK);

    /* two messages in a row are two, and the second does not inherit the first */
    delivered = 0;
    feed(&r, m, ml, true, true);
    feed(&r, "2:b:A:B:C:D", 11, true, true);
    CHECK(delivered == 2 && gotn[1] == 11 && memcmp(got[1], "2:b:A:B:C:D", 11) == 0);

    /* over the buffer: dropped whole, across reads, and the next message is clean */
    delivered = 0;
    static char big[PROTO_MAX_FRAME + 64];
    memset(big, 'x', sizeof big);
    feed(&r, big, 600, false, true);
    feed(&r, big, 600, true, false);
    feed(&r, big, 100, true, true);
    CHECK(delivered == 100);
    delivered = 0;
    feed(&r, m, ml, true, true);
    CHECK(delivered == 1 && gotn[0] == ml);
    /* exactly the buffer is a message, one byte more is not */
    delivered = 0;
    feed(&r, big, sizeof store, true, true);
    CHECK(delivered == 1 && gotn[0] == sizeof store);
    delivered = 0;
    feed(&r, big, sizeof store + 1, true, true);
    CHECK(delivered == 100);
}

/* The boards' pump (network.c net_rx_pump) against the transport's reads: n bytes, the opcode
 * of the frame whose header was read (0x100: none, the read timed out first), the frame's
 * payload length, FIN. n == 0 is a timeout unless mlrx_empty_frame says it is a data frame with
 * no payload -- whose FIN ends a fragmented message (second review, Low 2). */
typedef struct { int n; int op; int plen; bool fin; const char *data; } rd_t;

static void pump(mlrx_t *r, const rd_t *rd, int count)
{
    int msg_seen = 0;
    for (int i = 0; i < count; i++)
    {
        if (rd[i].n == 0)
        {
            if (mlrx_empty_frame(rd[i].op, rd[i].plen)) { feed(r, "", 0, true, rd[i].fin); msg_seen = 0; }
            continue;
        }
        if (rd[i].op >= 8) { continue; }    /* a control frame is not a message's */
        msg_seen += rd[i].n;
        bool frame_done = (rd[i].plen <= 0 || msg_seen >= rd[i].plen);
        feed(r, rd[i].data, (size_t)rd[i].n, frame_done, rd[i].fin);
        if (frame_done) { msg_seen = 0; }
    }
}

static void pump_cases(void)
{
    GROUP("board pump");
    static char store[PROTO_MAX_FRAME];
    mlrx_t r;
    mlrx_init(&r, store, sizeof store);
    const char *a = "2:a:HUB:X:GET:Y:part1-", *b = "2:b:HUB:X:GET:Z";

    /* a fragmented message ending in an empty FIN frame, then another message: two, apart */
    const rd_t empty_fin[] = {
        { (int)strlen(a), 1, (int)strlen(a), false, a },
        { 0, 0, 0, true, "" },
        { (int)strlen(b), 1, (int)strlen(b), true, b },
    };
    delivered = 0;
    pump(&r, empty_fin, 3);
    CHECK(delivered == 2);
    CHECK(delivered == 2 && gotn[0] == strlen(a) && memcmp(got[0], a, gotn[0]) == 0);
    CHECK(delivered == 2 && gotn[1] == strlen(b) && memcmp(got[1], b, gotn[1]) == 0);

    /* timeouts are not frames: none before a header (no opcode), none mid-frame (length not 0) */
    const rd_t timeouts[] = {
        { 10, 1, 20, false, a },
        { 0, 1, 20, false, "" },            /* mid-frame timeout: opcode kept, length 20 */
        { 10, 1, 20, true, a + 10 },
        { 0, 0x100, 20, true, "" },         /* idle: no header */
        { 0, 0x100, 0, true, "" },          /* idle after an empty frame: still no header */
    };
    delivered = 0;
    pump(&r, timeouts, 5);
    CHECK(delivered == 1 && gotn[0] == 20 && memcmp(got[0], a, 20) == 0);

    /* an empty control frame (a ping the transport answered itself) is no frame of the message */
    const rd_t ping[] = {
        { (int)strlen(a), 1, (int)strlen(a), false, a },
        { 0, 9, 0, true, "" },
        { (int)strlen(b), 0, (int)strlen(b), true, b },
    };
    delivered = 0;
    pump(&r, ping, 3);
    CHECK(delivered == 1 && gotn[0] == strlen(a) + strlen(b));

    /* a whole message that is an empty text frame is a message of no bytes, and the next is clean */
    const rd_t empty_msg[] = { { 0, 1, 0, true, "" }, { (int)strlen(b), 1, (int)strlen(b), true, b } };
    delivered = 0;
    pump(&r, empty_msg, 2);
    CHECK(delivered == 2 && gotn[0] == 0 && gotn[1] == strlen(b));
}

void test_adapter(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { fprintf(stderr, "cannot open %s\n", path); t_failed++; return; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *text = malloc((size_t)sz + 1);
    if (fread(text, 1, (size_t)sz, fp) != (size_t)sz) { t_failed++; }
    fclose(fp);
    jv root;
    if (!json_parse(text, (size_t)sz, &root)) { fprintf(stderr, "cannot parse %s\n", path); t_failed++; return; }
    parse_cases(&root);
    encode_cases(&root);
    own_cases();
    message_cases();
    pump_cases();
}
