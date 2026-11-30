/* The conformance table (testdata/conformance.json), run against the C core. */
#include "t.h"
#include "json.h"

static const char *S(const jv *o, const char *k) { const jv *v = jget(o, k); return (v && v->t == J_STR) ? v->s : ""; }
static size_t SN(const jv *o, const char *k) { const jv *v = jget(o, k); return (v && v->t == J_STR) ? v->n : 0; }
static int has(const jv *o, const char *k) { return jget(o, k) != NULL; }
static int boolv(const jv *o, const char *k, int dflt) { const jv *v = jget(o, k); return v && v->t == J_BOOL ? v->b : dflt; }
static double numv(const jv *o, const char *k, double d) { const jv *v = jget(o, k); return v && v->t == J_NUM ? v->num : d; }

static ml_status status_by_name(const char *n)
{
    for (int s = 0; s < (int)ML_E_COUNT_; s++) { if (strcmp(ml_status_name((ml_status)s), n) == 0 && strcmp(n, "?")) { return (ml_status)s; } }
    fprintf(stderr, "conformance: unknown status name %s\n", n);
    t_failed++;
    return ML_INTERNAL;
}

static void expect_err(const jv *c, ml_status got, const char *what)
{
    if (has(c, "error")) { t_checks++; if (got != status_by_name(S(c, "error"))) { t_failed++; fprintf(stderr, "FAIL %s [%s]: got %s, want %s\n", what, S(c, "name"), ml_status_name(got), S(c, "error")); } }
}

static void do_escape(const jv *t)
{
    GROUP("conf escape");
    const jv *a = jget(t, "escape");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        uint8_t out[8192]; size_t n;
        CHECK_ST(ml_escape(out, sizeof out, (const uint8_t *)S(c, "text"), SN(c, "text"), &n), ML_OK);
        CHECK(bytes_eq(out, n, (const uint8_t *)S(c, "wire"), SN(c, "wire")));
        CHECK_ST(ml_unescape(out, sizeof out, (const uint8_t *)S(c, "wire"), SN(c, "wire"), &n), ML_OK);
        CHECK(bytes_eq(out, n, (const uint8_t *)S(c, "text"), SN(c, "text")));
    }
    a = jget(t, "unescape_errors");
    for (size_t i = 0; a && i < a->cnt; i++)
    { uint8_t out[8192]; size_t n; CHECK_ST(ml_unescape(out, sizeof out, (const uint8_t *)S(&a->items[i], "wire"), SN(&a->items[i], "wire"), &n), ML_E_ESCAPE); }
    a = jget(t, "unescape_lenient");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i]; uint8_t out[8192]; size_t n;
        CHECK_ST(ml_unescape(out, sizeof out, (const uint8_t *)S(c, "wire"), SN(c, "wire"), &n), ML_OK);
        CHECK(bytes_eq(out, n, (const uint8_t *)S(c, "text"), SN(c, "text")));
    }
}

static void do_record(const jv *t)
{
    GROUP("conf record");
    const jv *a = jget(t, "record");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        const jv *parts = jget(c, "parts");
        ml_str ps[16];
        for (size_t k = 0; k < parts->cnt; k++) { ps[k].p = (const uint8_t *)parts->items[k].s; ps[k].n = parts->items[k].n; }
        uint8_t out[1024]; size_t n;
        CHECK_ST(ml_record_join(out, sizeof out, ps, parts->cnt, &n), ML_OK);
        CHECK(bytes_eq(out, n, (const uint8_t *)S(c, "joined"), SN(c, "joined")));
        uint8_t w[1024]; size_t wn;
        CHECK_ST(ml_escape(w, sizeof w, (const uint8_t *)S(c, "joined"), SN(c, "joined"), &wn), ML_OK);
        CHECK(bytes_eq(w, wn, (const uint8_t *)S(c, "wire"), SN(c, "wire")));
        ml_span sp[16]; size_t np;
        CHECK_ST(ml_record_split((const uint8_t *)S(c, "joined"), SN(c, "joined"), sp, 16, &np), ML_OK);
        CHECK_U(np, parts->cnt);
        for (size_t k = 0; k < np && k < parts->cnt; k++)
        {
            uint8_t d[512]; size_t dn;
            CHECK_ST(ml_record_unescape(d, sizeof d, (const uint8_t *)S(c, "joined") + sp[k].off, sp[k].len, &dn), ML_OK);
            CHECK(bytes_eq(d, dn, (const uint8_t *)parts->items[k].s, parts->items[k].n));
        }
    }
    a = jget(t, "record_errors");
    for (size_t i = 0; a && i < a->cnt; i++)
    { ml_span sp[16]; size_t np; CHECK_ST(ml_record_split((const uint8_t *)S(&a->items[i], "joined"), SN(&a->items[i], "joined"), sp, 16, &np), ML_E_ESCAPE); }
}

static void do_address(const jv *t)
{
    GROUP("conf address");
    const jv *a = jget(t, "address");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        ml_address ad;
        const uint8_t *s = (const uint8_t *)S(c, "addr");
        ml_status st = ml_address_parse(s, SN(c, "addr"), &ad);
        if (!boolv(c, "ok", 1)) { CHECK_ST(st, ML_E_ADDRESS); continue; }
        CHECK_ST(st, ML_OK);
        CHECK(span_eq(s, ad.bubble, S(c, "bubble")) && span_eq(s, ad.node, S(c, "node")) && span_eq(s, ad.actor, S(c, "actor")));
    }
}

/* Build the wire of a generated case: head + fill*n + tail. */
static uint8_t *gen_wire(const jv *c, size_t *len)
{
    size_t hn = SN(c, "head"), tn = SN(c, "tail"), fn = SN(c, "fill");
    size_t n = (size_t)numv(c, "n", 0);
    uint8_t *w = malloc(hn + fn * n + tn + 1);
    memcpy(w, S(c, "head"), hn);
    for (size_t i = 0; i < n; i++) { memcpy(w + hn + i * fn, S(c, "fill"), fn); }
    memcpy(w + hn + fn * n, S(c, "tail"), tn);
    *len = hn + fn * n + tn;
    return w;
}

static void check_parse_case(const jv *c, const uint8_t *wire, size_t wl)
{
    GROUP("conf parse");
    const char *name = S(c, "name");
    ml_frame f;
    size_t maxf = (size_t)numv(c, "max_frame", 0);
    uint32_t flags = boolv(c, "line", 0) ? ML_F_LINE : 0;
    ml_status st = ml_parse(wire, wl, maxf, flags, &f);
    if (!boolv(c, "ok", 1))
    {
        t_checks++;
        if (st == ML_OK) { t_failed++; fprintf(stderr, "FAIL parse [%s]: accepted, want an error\n", name); }
        expect_err(c, st, "parse");
        return;
    }
    t_checks++;
    if (st != ML_OK) { t_failed++; fprintf(stderr, "FAIL parse [%s]: %s\n", name, ml_status_name(st)); return; }
    if (has(c, "version")) { CHECK(numv(c, "version", 2) == 2); }
    uint8_t d[4200]; size_t dn;
    struct { const char *k; ml_span s; } hdr[] = { { "id", f.id }, { "from", f.from }, { "to", f.to }, { "verb", f.verb }, { "noun", f.noun } };
    for (size_t i = 0; i < 5; i++)
    {
        if (!has(c, hdr[i].k)) { continue; }
        t_checks++;
        if (!bytes_eq(wire + hdr[i].s.off, hdr[i].s.len, (const uint8_t *)S(c, hdr[i].k), SN(c, hdr[i].k)))
        { t_failed++; fprintf(stderr, "FAIL parse [%s]: %s differs\n", name, hdr[i].k); }
    }
    const jv *args = jget(c, "args");
    if (args)
    {
        CHECK_U(f.argc, args->cnt);
        for (size_t i = 0; i < args->cnt && i < f.argc; i++)
        {
            CHECK_ST(ml_unescape(d, sizeof d, wire + f.args[i].off, f.args[i].len, &dn), ML_OK);
            t_checks++;
            if (!bytes_eq(d, dn, (const uint8_t *)args->items[i].s, args->items[i].n)) { t_failed++; fprintf(stderr, "FAIL parse [%s]: arg %zu differs\n", name, i); }
        }
    }
    const jv *lens = jget(c, "arg_lens");
    if (lens)
    {
        CHECK_U(f.argc, lens->cnt);
        for (size_t i = 0; i < lens->cnt && i < f.argc; i++)
        {
            CHECK_ST(ml_unescape(d, sizeof d, wire + f.args[i].off, f.args[i].len, &dn), ML_OK);
            CHECK_U(dn, (size_t)lens->items[i].num);
        }
    }
    /* round trip: the same message builds back to the same wire (canonical escapes) */
    if (!boolv(c, "lenient", 0) && args)
    {
        ml_str av[16]; static uint8_t store[16][4200];
        for (uint32_t i = 0; i < f.argc; i++)
        {
            ml_unescape(store[i], sizeof store[i], wire + f.args[i].off, f.args[i].len, &dn);
            av[i].p = store[i]; av[i].n = dn;
        }
        ml_msg m = { { wire + f.id.off, f.id.len }, { wire + f.from.off, f.from.len }, { wire + f.to.off, f.to.len },
                     { wire + f.verb.off, f.verb.len }, { wire + f.noun.off, f.noun.len }, av, f.argc };
        static uint8_t out[4200]; size_t on;
        CHECK_ST(ml_build(out, sizeof out, maxf, flags, &m, &on), ML_OK);
        t_checks++;
        if (!bytes_eq(out, on, wire, wl)) { t_failed++; fprintf(stderr, "FAIL parse [%s]: round trip differs\n", name); }
    }
}

static int ml_hexval_t(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static void do_parse(const jv *t)
{
    const jv *a = jget(t, "parse");
    for (size_t i = 0; a && i < a->cnt; i++) { check_parse_case(&a->items[i], (const uint8_t *)S(&a->items[i], "wire"), SN(&a->items[i], "wire")); }
    a = jget(t, "parse_lenient");
    for (size_t i = 0; a && i < a->cnt; i++) { check_parse_case(&a->items[i], (const uint8_t *)S(&a->items[i], "wire"), SN(&a->items[i], "wire")); }
    a = jget(t, "parse_bytes"); /* whole frames in hex: bytes JSON text cannot hold */
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const char *h = S(&a->items[i], "wire_hex"); size_t hn = SN(&a->items[i], "wire_hex");
        uint8_t *w = malloc(hn / 2 + 1);
        for (size_t k = 0; k + 1 < hn; k += 2) { w[k / 2] = (uint8_t)(ml_hexval_t(h[k]) * 16 + ml_hexval_t(h[k + 1])); }
        check_parse_case(&a->items[i], w, hn / 2);
        free(w);
    }
    a = jget(t, "parse_gen");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        size_t wl; uint8_t *w = gen_wire(&a->items[i], &wl);
        check_parse_case(&a->items[i], w, wl);
        free(w);
    }
}

static void do_encode(const jv *t)
{
    GROUP("conf encode");
    const jv *a = jget(t, "encode");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        if (has(c, "version") && numv(c, "version", 2) != 2)
        {
            /* v1 is removed: there is no C builder for it, nothing to test but that the table says "not ok" */
            CHECK(!boolv(c, "ok", 1));
            continue;
        }
        const jv *args = jget(c, "args");
        ml_str av[16]; size_t ac = args ? args->cnt : 0;
        for (size_t k = 0; k < ac && k < 16; k++) { av[k].p = (const uint8_t *)args->items[k].s; av[k].n = args->items[k].n; }
        ml_msg m = { { (const uint8_t *)S(c, "id"), SN(c, "id") }, { (const uint8_t *)S(c, "from"), SN(c, "from") },
                     { (const uint8_t *)S(c, "to"), SN(c, "to") }, { (const uint8_t *)S(c, "verb"), SN(c, "verb") },
                     { (const uint8_t *)S(c, "noun"), SN(c, "noun") }, av, (uint32_t)ac };
        uint8_t out[8192]; size_t n = 0;
        ml_status st = ml_build(out, sizeof out, (size_t)numv(c, "max_frame", 0), 0, &m, &n);
        if (!boolv(c, "ok", 1)) { CHECK(st != ML_OK); expect_err(c, st, "encode"); continue; }
        CHECK_ST(st, ML_OK);
        CHECK(bytes_eq(out, n, (const uint8_t *)S(c, "wire"), SN(c, "wire")));
    }
    a = jget(t, "encode_gen");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        const jv *ag = jget(c, "args_gen");
        static uint8_t store[16][8200];
        ml_str av[16]; size_t ac = ag ? ag->cnt : 0;
        for (size_t k = 0; k < ac && k < 16; k++)
        {
            size_t fn = SN(&ag->items[k], "fill"), cnt = (size_t)numv(&ag->items[k], "n", 0);
            for (size_t j = 0; j < cnt && (j + 1) * fn <= sizeof store[k]; j++) { memcpy(store[k] + j * fn, S(&ag->items[k], "fill"), fn); }
            av[k].p = store[k]; av[k].n = cnt * fn;
        }
        ml_msg m = { { (const uint8_t *)S(c, "id"), SN(c, "id") }, { (const uint8_t *)S(c, "from"), SN(c, "from") },
                     { (const uint8_t *)S(c, "to"), SN(c, "to") }, { (const uint8_t *)S(c, "verb"), SN(c, "verb") },
                     { (const uint8_t *)S(c, "noun"), SN(c, "noun") }, av, (uint32_t)ac };
        static uint8_t out[8192]; size_t n = 0;
        ml_status st = ml_build(out, sizeof out, (size_t)numv(c, "max_frame", 0), 0, &m, &n);
        GROUP("conf encode_gen");
        if (!boolv(c, "ok", 1)) { CHECK(st != ML_OK); expect_err(c, st, "encode_gen"); continue; }
        CHECK_ST(st, ML_OK);
        CHECK_U(n, (size_t)numv(c, "wire_len", 0));
    }
}

static void do_stream(const jv *t)
{
    GROUP("conf stream");
    const jv *a = jget(t, "stream");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        const jv *frames = jget(c, "frames"), *out = jget(c, "outcomes");
        CHECK(frames && out && frames->cnt == out->cnt);
        ml_stream s; ml_stream_init(&s);
        for (size_t k = 0; frames && out && k < frames->cnt && k < out->cnt; k++)
        {
            ml_frame f;
            const uint8_t *w = (const uint8_t *)frames->items[k].s;
            CHECK_ST(ml_parse(w, frames->items[k].n, 0, 0, &f), ML_OK);
            ml_stream_event ev; uint32_t seq;
            CHECK_ST(ml_stream_feed(&s, w, &f, &ev, &seq), ML_OK);
            char got[64];
            switch (ev)
            {
            case ML_SE_SINGLE: snprintf(got, sizeof got, "SINGLE"); break;
            case ML_SE_PART: snprintf(got, sizeof got, "PART:%u", (unsigned)seq); break;
            case ML_SE_END: snprintf(got, sizeof got, "END:%u", (unsigned)seq); break;
            case ML_SE_ERROR: snprintf(got, sizeof got, "ERROR"); break;
            default:
            {
                static const char *vn[] = { "NONE", "BAD_SEQ", "SEQ_ZERO", "SEQ_CAP", "GAP", "DUPLICATE", "NOUN_CHANGED", "COUNT_MISMATCH", "BAD_END", "END_FIRST", "AFTER_END", "MIXED", "NOT_A_REPLY" };
                snprintf(got, sizeof got, "VIOLATION:%s", s.violation < 13 ? vn[s.violation] : "?");
            }
            }
            t_checks++;
            if (strcmp(got, out->items[k].s) != 0) { t_failed++; fprintf(stderr, "FAIL stream [%s] frame %zu: got %s, want %s\n", S(c, "name"), k, got, out->items[k].s); }
        }
    }
}

static const char *kind_name(uint32_t k)
{
    static const char *n[] = { "none", "bool", "int", "str", "enum", "time", "dur", "blob" };
    return k < 8 ? n[k] : "?";
}

static void do_values(const jv *t)
{
    GROUP("conf values");
    const jv *a = jget(t, "values");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        ml_type ty;
        ml_status ps = ml_type_parse((const uint8_t *)S(c, "kind"), SN(c, "kind"), (const uint8_t *)S(c, "params"), SN(c, "params"), &ty);
        if (boolv(c, "params_ok", 1) == 0) { CHECK_ST(ps, ML_E_PARAMS); continue; }
        CHECK_ST(ps, ML_OK);
        if (ps != ML_OK) { continue; }
        uint8_t out[8192]; size_t n = 0;
        ml_status st = ml_type_check(&ty, (const uint8_t *)S(c, "value"), SN(c, "value"), out, sizeof out, &n);
        t_checks++;
        if (boolv(c, "ok", 1))
        {
            if (st != ML_OK || !bytes_eq(out, n, (const uint8_t *)S(c, "canon"), SN(c, "canon")))
            { t_failed++; fprintf(stderr, "FAIL value [%s %s %s]: %s \"%.*s\", want \"%s\"\n", S(c, "kind"), S(c, "params"), S(c, "value"), ml_status_name(st), (int)n, out, S(c, "canon")); }
            /* canonical forms are fixed points */
            st = ml_type_check(&ty, out, n, out + 4096, 4096, &n);
            uint8_t again[8192]; size_t an = 0;
            CHECK_ST(ml_type_check(&ty, (const uint8_t *)S(c, "canon"), SN(c, "canon"), again, sizeof again, &an), ML_OK);
            CHECK(bytes_eq(again, an, (const uint8_t *)S(c, "canon"), SN(c, "canon")));
        }
        else if (st != ML_E_TYPE) { t_failed++; fprintf(stderr, "FAIL value [%s %s %s]: %s, want E_TYPE\n", S(c, "kind"), S(c, "params"), S(c, "value"), ml_status_name(st)); }
    }
}

static void do_reg(const jv *t)
{
    GROUP("conf reg");
    const jv *a = jget(t, "reg");
    for (size_t i = 0; a && i < a->cnt; i++)
    {
        const jv *c = &a->items[i];
        const uint8_t *w = (const uint8_t *)S(c, "wire");
        ml_frame f; ml_reg r; uint8_t sc[4200];
        CHECK_ST(ml_parse(w, SN(c, "wire"), 0, 0, &f), ML_OK);
        ml_status st = ml_reg_parse(w, &f, sc, sizeof sc, &r);
        if (!boolv(c, "ok", 1)) { t_checks++; if (st == ML_OK) { t_failed++; fprintf(stderr, "FAIL reg [%s]: accepted\n", S(c, "name")); } expect_err(c, st, "reg"); continue; }
        CHECK_ST(st, ML_OK);
        if (st != ML_OK) { continue; }
        if (has(c, "class")) { CHECK_U(r.class_id, (unsigned)numv(c, "class", -1)); }
        if (has(c, "max_frame")) { CHECK_U(r.max_frame, (unsigned)numv(c, "max_frame", -1)); }
        if (has(c, "product")) { CHECK(span_eq(sc, r.product, S(c, "product"))); }
        if (has(c, "version")) { CHECK(span_eq(sc, r.version, S(c, "version"))); }
        if (has(c, "reg_name")) { CHECK(span_eq(sc, r.name, S(c, "reg_name"))); }
        if (has(c, "desc")) { CHECK(span_eq(sc, r.desc, S(c, "desc"))); }
        if (has(c, "type")) { CHECK(strcmp(kind_name(r.type.kind), S(c, "type")) == 0); }
        if (has(c, "writable")) { CHECK_U(r.writable, boolv(c, "writable", 0)); }
        if (has(c, "confirm")) { CHECK_U(r.confirm, boolv(c, "confirm", 0)); }
        if (has(c, "int_min")) { CHECK(r.type.min == (int64_t)numv(c, "int_min", 0)); }
        if (has(c, "int_max")) { CHECK(r.type.max == (int64_t)numv(c, "int_max", 0)); }
    }
}

static void do_limits(const jv *t)
{
    GROUP("conf limits");
    const jv *l = jget(t, "limits");
    CHECK(l != NULL);
    if (!l) { return; }
    CHECK_U(numv(l, "max_frame", -1), ML_MAX_FRAME);
    CHECK_U(numv(l, "max_frame_leaf", -1), ML_MAX_FRAME_LEAF);
    CHECK_U(numv(l, "max_args", -1), ML_MAX_ARGS);
    CHECK_U(numv(l, "max_address", -1), ML_MAX_ADDRESS);
    CHECK_U(numv(l, "max_node", -1), ML_MAX_NODE);
    CHECK_U(numv(l, "max_id", -1), ML_MAX_ID);
    CHECK_U(numv(l, "max_verb", -1), ML_MAX_VERB);
    CHECK_U(numv(l, "max_noun", -1), ML_MAX_NOUN);
    CHECK_U(numv(l, "max_more", -1), ML_MAX_MORE);
    CHECK_U(numv(l, "min_frame_declared", -1), ML_MIN_FRAME_DECL);
    CHECK(!has(l, "max_field"));      /* the per-field limit is gone */
}

void test_conf(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { fprintf(stderr, "cannot open %s\n", path); t_failed++; return; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) { t_failed++; }
    fclose(fp);
    jv root;
    if (!json_parse(buf, (size_t)sz, &root)) { fprintf(stderr, "cannot parse %s\n", path); t_failed++; return; }
    do_limits(&root);
    do_escape(&root);
    do_record(&root);
    do_address(&root);
    do_parse(&root);
    do_encode(&root);
    do_stream(&root);
    do_values(&root);
    do_reg(&root);
    printf("  conformance: parse=%zu parse_gen=%zu encode=%zu stream=%zu values=%zu reg=%zu\n",
           jget(&root, "parse") ? jget(&root, "parse")->cnt : 0, jget(&root, "parse_gen") ? jget(&root, "parse_gen")->cnt : 0,
           jget(&root, "encode") ? jget(&root, "encode")->cnt : 0, jget(&root, "stream") ? jget(&root, "stream")->cnt : 0,
           jget(&root, "values") ? jget(&root, "values")->cnt : 0, jget(&root, "reg") ? jget(&root, "reg")->cnt : 0);
}
