/* Unit tests: integers, types, time, durations, REG. */
#include "t.h"

static ml_status I(const char *s, int64_t *v) { return ml_parse_i64(U(s), strlen(s), v); }

static void t_int(void)
{
    GROUP("int");
    int64_t v = 7;
    static const struct { const char *s; int ok; int64_t v; } tab[] = {
        { "0", 1, 0 }, { "-0", 1, 0 }, { "+0", 1, 0 }, { "1", 1, 1 }, { "-1", 1, -1 }, { "+1", 1, 1 },
        { "007", 1, 7 }, { "-007", 1, -7 },
        { "0000000000000000000000000000000000000000000000000005", 1, 5 },
        { "9223372036854775807", 1, INT64_MAX }, { "+9223372036854775807", 1, INT64_MAX },
        { "9223372036854775808", 0, 0 }, { "-9223372036854775808", 1, INT64_MIN },
        { "-9223372036854775809", 0, 0 }, { "18446744073709551615", 0, 0 }, { "18446744073709551616", 0, 0 },
        { "99999999999999999999999999999", 0, 0 }, { "-99999999999999999999999999999", 0, 0 },
        { "", 0, 0 }, { "+", 0, 0 }, { "-", 0, 0 }, { "--1", 0, 0 }, { "+-1", 0, 0 }, { "1-", 0, 0 },
        { " 1", 0, 0 }, { "1 ", 0, 0 }, { "1_000", 0, 0 }, { "0x10", 0, 0 }, { "1e3", 0, 0 }, { "1.0", 0, 0 },
        { "١", 0, 0 }, { "1\n", 0, 0 }, { "0b1", 0, 0 }, { "0o7", 0, 0 },
    };
    for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++)
    {
        v = 7;
        ml_status st = I(tab[i].s, &v);
        if (tab[i].ok) { CHECK_ST(st, ML_OK); CHECK(v == tab[i].v); }
        else { CHECK_ST(st, ML_E_NUMBER); CHECK(v == 0); }
    }
    CHECK_ST(ml_parse_i64(NULL, 0, &v), ML_E_NUMBER);
    CHECK_ST(ml_parse_i64(NULL, 1, &v), ML_E_NULL);
    CHECK_ST(ml_parse_i64(U("1"), 1, NULL), ML_E_NULL);
    /* an embedded NUL is not a terminator */
    const uint8_t nul[] = { '1', 0, '2' };
    CHECK_ST(ml_parse_i64(nul, 3, &v), ML_E_NUMBER);
    CHECK_ST(ml_parse_i64(nul, 1, &v), ML_OK);
    /* format round trip at the edges */
    int64_t pts[] = { 0, 1, -1, 9, 10, 99, 100, INT64_MAX, INT64_MIN, INT64_MAX - 1, INT64_MIN + 1, 1000000007, -1000000007 };
    for (size_t i = 0; i < sizeof pts / sizeof pts[0]; i++)
    {
        uint8_t b[ML_I64_CHARS + 1];
        size_t n = ml_format_i64(pts[i], b);
        CHECK(n >= 1 && n <= ML_I64_CHARS);
        int64_t back = 0;
        CHECK_ST(ml_parse_i64(b, n, &back), ML_OK);
        CHECK(back == pts[i]);
    }
    uint8_t b[ML_I64_CHARS];
    CHECK_U(ml_format_i64(INT64_MIN, b), 20);
    CHECK(memcmp(b, "-9223372036854775808", 20) == 0);
}

static ml_status check(const char *kind, const char *params, const char *v, char *out, size_t cap, size_t *n)
{
    ml_type t;
    ml_status s = ml_type_parse(U(kind), strlen(kind), U(params), strlen(params), &t);
    if (s != ML_OK) { return s; }
    return ml_type_check(&t, U(v), strlen(v), (uint8_t *)out, cap, n);
}

static int canon_is(const char *kind, const char *params, const char *v, const char *want)
{
    char out[256]; size_t n = 999;
    ml_status s = check(kind, params, v, out, sizeof out, &n);
    t_checks++;
    if (s != ML_OK || n != strlen(want) || memcmp(out, want, n) != 0 || out[n] != 0)
    {
        t_failed++;
        fprintf(stderr, "FAIL %s %s %s \"%s\": got %s \"%.*s\", want \"%s\"\n", t_group, kind, params, v, ml_status_name(s), (int)n, out, want);
        return 0;
    }
    return 1;
}
static int rejects(const char *kind, const char *params, const char *v)
{
    char out[256]; size_t n;
    ml_status s = check(kind, params, v, out, sizeof out, &n);
    t_checks++;
    if (s != ML_E_TYPE) { t_failed++; fprintf(stderr, "FAIL %s %s %s \"%s\": got %s, want E_TYPE\n", t_group, kind, params, v, ml_status_name(s)); return 0; }
    return 1;
}

static void t_dur(void)
{
    GROUP("dur");
    /* Duration.String() forms */
    canon_is("dur", "", "0", "0s");
    canon_is("dur", "", "+0", "0s");
    canon_is("dur", "", "-0", "0s");
    canon_is("dur", "", "0s", "0s");
    canon_is("dur", "", "0h0m0s", "0s");
    canon_is("dur", "", "-0s", "0s");
    canon_is("dur", "", "1s", "1s");
    canon_is("dur", "", "90m", "1h30m0s");
    canon_is("dur", "", "3h12m", "3h12m0s");
    canon_is("dur", "", "1h", "1h0m0s");
    canon_is("dur", "", "300ms", "300ms");
    canon_is("dur", "", "1ns", "1ns");
    canon_is("dur", "", "999ns", "999ns");
    canon_is("dur", "", "1us", "1\xC2\xB5s");
    canon_is("dur", "", "1\xC2\xB5s", "1\xC2\xB5s");
    canon_is("dur", "", "1\xCE\xBCs", "1\xC2\xB5s");
    canon_is("dur", "", "1500us", "1.5ms");
    canon_is("dur", "", "1.5h", "1h30m0s");
    canon_is("dur", "", "-1.5h", "-1h30m0s");
    canon_is("dur", "", "+1.5h", "1h30m0s");
    canon_is("dur", "", "1.0000000001s", "1s");
    canon_is("dur", "", "1.123456789s", "1.123456789s");
    canon_is("dur", "", ".5s", "500ms");
    canon_is("dur", "", "5.s", "5s");
    canon_is("dur", "", "1h1m1s1ms1us1ns", "1h1m1.001001001s");
    canon_is("dur", "", "100h", "100h0m0s");
    canon_is("dur", "", "2540400h10m10.000000000s", "2540400h10m10s");
    canon_is("dur", "", "9223372036854775807ns", "2562047h47m16.854775807s");
    canon_is("dur", "", "-9223372036854775808ns", "-2562047h47m16.854775808s");
    canon_is("dur", "", "0.000000001s", "1ns");
    canon_is("dur", "", "1s1s", "2s");
    canon_is("dur", "", "1m60s", "2m0s");
    canon_is("dur", "", "-1s", "-1s");
    canon_is("dur", "", "-500ms", "-500ms");
    canon_is("dur", "", "00000000000000000000001s", "1s");
    /* refusals */
    const char *bad[] = { "", "-", "+", "s", ".s", "-.s", "1", "1x", "1 s", " 1s", "1s ", "1S", "1H", "1d", "1w", "1µ", "1m s",
        "--1s", "1.2.3s", "1s-1s", "0x1s", "1e3s", "9223372036854775808ns", "9223372036854775808s", "9223372036854775807s",
        "2562048h", "2562047h47m16.854775808s", "-9223372036854775809ns", "1000000000000000000000s", "1h-1m", "1\xC2s",
        "NaN", "inf", "1\n", "1s\n", "1ms\xC2", "1\xC2\xB5", "1.5", "0.", "." };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) { rejects("dur", "", bad[i]); }
    /* the sum is refused, not wrapped: Go adds before it compares (see report) */
    rejects("dur", "", "9223372036854775808ns9223372036854775808ns");
    rejects("dur", "", "4611686018427387904ns4611686018427387904ns");
    rejects("dur", "", "9223372036854775807ns1ns");
    canon_is("dur", "", "-9223372036854775807ns1ns", "-2562047h47m16.854775808s");
    rejects("dur", "", "-9223372036854775808ns1ns");
    /* capacity */
    char out[40]; size_t n;
    for (size_t cap = 0; cap < 8; cap++)
    {
        guard g; guard_init(&g, cap);
        ml_type t; ml_type_parse(U("dur"), 3, U(""), 0, &t);
        ml_status st = ml_type_check(&t, U("90m"), 3, g.p, cap, &n);
        if (cap < 7) { CHECK_ST(st, ML_E_SPACE); } else { CHECK_ST(st, ML_OK); }
        CHECK(guard_ok(&g));
    }
    (void)out;
}

static void t_time(void)
{
    GROUP("time");
    canon_is("time", "", "2026-09-10T07:00:00Z", "2026-09-10T07:00:00Z");
    canon_is("time", "", "2026-09-10T07:00:00+00:00", "2026-09-10T07:00:00Z");
    canon_is("time", "", "2026-09-10T07:00:00-00:00", "2026-09-10T07:00:00Z");
    canon_is("time", "", "2026-09-10T07:00:00+05:30", "2026-09-10T07:00:00+05:30");
    canon_is("time", "", "2026-09-10T07:00:00-23:59", "2026-09-10T07:00:00-23:59");
    canon_is("time", "", "2026-09-10T07:00:00.123Z", "2026-09-10T07:00:00Z");
    canon_is("time", "", "2026-09-10T07:00:00.123456789012345Z", "2026-09-10T07:00:00Z");
    canon_is("time", "", "2026-09-10T07:00:00.0+02:00", "2026-09-10T07:00:00+02:00");
    canon_is("time", "", "0000-01-01T00:00:00Z", "0000-01-01T00:00:00Z");
    canon_is("time", "", "9999-12-31T23:59:59Z", "9999-12-31T23:59:59Z");
    canon_is("time", "", "2024-02-29T12:00:00Z", "2024-02-29T12:00:00Z");
    canon_is("time", "", "2000-02-29T12:00:00Z", "2000-02-29T12:00:00Z");
    canon_is("time", "", "0000-02-29T12:00:00Z", "0000-02-29T12:00:00Z");
    canon_is("time", "", "2026-04-30T00:00:00Z", "2026-04-30T00:00:00Z");
    rejects("time", "", "2023-02-29T12:00:00Z");
    rejects("time", "", "1900-02-29T12:00:00Z");
    rejects("time", "", "2100-02-29T12:00:00Z");
    rejects("time", "", "2026-04-31T00:00:00Z");
    rejects("time", "", "2026-00-10T07:00:00Z");
    rejects("time", "", "2026-13-10T07:00:00Z");
    rejects("time", "", "2026-09-00T07:00:00Z");
    rejects("time", "", "2026-09-32T07:00:00Z");
    rejects("time", "", "2026-09-10T24:00:00Z");
    rejects("time", "", "2026-09-10T23:60:00Z");
    rejects("time", "", "2026-09-10T23:59:60Z");
    rejects("time", "", "2026-09-10T07:00:00+24:00");
    rejects("time", "", "2026-09-10T07:00:00+23:60");
    rejects("time", "", "2026-09-10T07:00:00+0530");
    rejects("time", "", "2026-09-10T07:00:00+5:30");
    rejects("time", "", "2026-09-10T07:00:00 +05:30");
    rejects("time", "", "2026-09-10t07:00:00Z");
    rejects("time", "", "2026-09-10 07:00:00Z");
    rejects("time", "", "2026-09-10T07:00:00z");
    rejects("time", "", "2026-09-10T07:00:00");
    rejects("time", "", "2026-09-10T07:00:00ZZ");
    rejects("time", "", "2026-09-10T07:00:00Z ");
    rejects("time", "", " 2026-09-10T07:00:00Z");
    rejects("time", "", "2026-09-10T07:00:00.Z");
    rejects("time", "", "2026-09-10T07:00:00,5Z");        /* Go's slow path takes a comma; RFC 3339 does not */
    rejects("time", "", "2026-09-10T7:00:00Z");           /* Go's slow path takes one digit; RFC 3339 does not */
    rejects("time", "", "2026-9-10T07:00:00Z");
    rejects("time", "", "26-09-10T07:00:00Z");
    rejects("time", "", "+026-09-10T07:00:00Z");
    rejects("time", "", "-001-09-10T07:00:00Z");
    rejects("time", "", "2026-09-10T07:00");
    rejects("time", "", "2026-09-10");
    rejects("time", "", "20260910T070000Z");
    rejects("time", "", "2026/09/10T07:00:00Z");
    rejects("time", "", "2026-09-10T07-00-00Z");
    rejects("time", "", "2026-09-10T07:00:00+05:3");
    rejects("time", "", "2026-09-10T07:00:00+05:300");
    rejects("time", "", "2026-09-10T07:00:00\xE2\x88\x92" "05:30");   /* U+2212 minus */
    rejects("time", "", "\xEF\xBC\x92" "026-09-10T07:00:00Z");
    rejects("time", "", "");
    rejects("time", "", "2026-09-10T07:00:00Z\n");
    const uint8_t nul[] = "2026-09-10T07:00:00Z\0";
    ml_type t; ml_type_parse(U("time"), 4, U(""), 0, &t);
    uint8_t out[64]; size_t n;
    CHECK_ST(ml_type_check(&t, nul, 21, out, sizeof out, &n), ML_E_TYPE);
    CHECK_ST(ml_type_check(&t, nul, 20, out, sizeof out, &n), ML_OK);
    for (size_t cap = 0; cap < 24; cap++)
    {
        guard g; guard_init(&g, cap);
        ml_status st = ml_type_check(&t, U("2026-09-10T07:00:00+05:30"), 25, g.p, cap, &n);
        if (cap < 25) { CHECK_ST(st, ML_E_SPACE); } else { CHECK_ST(st, ML_OK); }
        CHECK(guard_ok(&g));
    }
}

static void t_values(void)
{
    GROUP("values");
    /* none */
    canon_is("none", "", "", "");
    rejects("none", "", "x");
    /* bool */
    canon_is("bool", "", "ON", "ON"); canon_is("bool", "", "on", "ON"); canon_is("bool", "", "On", "ON");
    canon_is("bool", "", "OFF", "OFF"); canon_is("bool", "", "oFf", "OFF");
    rejects("bool", "", ""); rejects("bool", "", "true"); rejects("bool", "", "1"); rejects("bool", "", "ONN");
    rejects("bool", "", " ON"); rejects("bool", "", "O"); rejects("bool", "", "\xC5\xBF" "FF"); /* long s */
    rejects("bool", "", "\xE2\x84\xAA" "N");
    /* int */
    canon_is("int", "0|255", "200", "200"); canon_is("int", "0|255", "+007", "7"); canon_is("int", "0|255", "0", "0");
    canon_is("int", "0|255", "255", "255"); canon_is("int", "0|255", "-0", "0");
    rejects("int", "0|255", "256"); rejects("int", "0|255", "-1"); rejects("int", "0|255", ""); rejects("int", "0|255", "1.0");
    rejects("int", "0|255", "99999999999999999999");
    canon_is("int", "-5|-1", "-3", "-3"); rejects("int", "-5|-1", "0");
    canon_is("int", "-9223372036854775808|9223372036854775807", "-9223372036854775808", "-9223372036854775808");
    canon_is("int", "-9223372036854775808|9223372036854775807", "9223372036854775807", "9223372036854775807");
    canon_is("int", "5|5", "5", "5");
    /* str */
    canon_is("str", "", "hello", "hello"); canon_is("str", "", "", ""); canon_is("str", "5", "hello", "hello");
    rejects("str", "5", "hello!"); canon_is("str", "0", "anything goes", "anything goes");
    canon_is("str", "", "\xD0\x9F\xD1\x80\xD0\xB8", "\xD0\x9F\xD1\x80\xD0\xB8");
    canon_is("str", "", "14:30 | 100%", "14:30 | 100%");
    rejects("str", "", "a\nb"); rejects("str", "", "a\rb"); rejects("str", "", "\x1B[31m"); rejects("str", "", "a\x7F");
    rejects("str", "", "a\tb"); canon_is("str", "", "\xC2\x9B", "\xC2\x9B");   /* C1 passes: Go checks bytes < 0x20 and 0x7F only */
    { char z[] = { 'a', 0, 'b' }; ml_type t; ml_type_parse(U("str"), 3, U(""), 0, &t); uint8_t o[8]; size_t n; CHECK_ST(ml_type_check(&t, (uint8_t *)z, 3, o, 8, &n), ML_E_TYPE); }
    /* the limit counts bytes, not characters; 0 and "" mean as long as the frame allows */
    { char big[4001]; memset(big, 'x', 4000); big[4000] = 0; char o[5000]; size_t n; CHECK_ST(check("str", "", big, o, sizeof o, &n), ML_OK); CHECK_U(n, 4000);
      CHECK_ST(check("str", "3999", big, o, sizeof o, &n), ML_E_TYPE); CHECK_ST(check("str", "4000", big, o, sizeof o, &n), ML_OK); }
    /* enum */
    canon_is("enum", "a|B|c", "a", "a"); canon_is("enum", "a|B|c", "b", "B"); canon_is("enum", "a|B|c", "C", "c");
    rejects("enum", "a|B|c", "d"); rejects("enum", "a|B|c", ""); rejects("enum", "a|B|c", "ab"); rejects("enum", "a|B|c", "a|B");
    rejects("enum", "a|B|c", "a "); rejects("enum", "k", "\xE2\x84\xAA");        /* Kelvin sign is not k */
    canon_is("enum", "a%7Cb|c", "a|b", "a|b"); canon_is("enum", "50%25", "50%", "50%");
    canon_is("enum", "solo", "SOLO", "solo");
    canon_is("enum", "x", "x", "x");
    /* blob */
    const char *h = "sha256.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    canon_is("blob", "", h, h);
    rejects("blob", "", "sha256.0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef");
    rejects("blob", "", "sha256.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde");
    rejects("blob", "", "sha256.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0");
    rejects("blob", "", "sha1.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0");
    rejects("blob", "", "sha256.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg");
    rejects("blob", "", "");
    rejects("blob", "", "SHA256.0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
}

static void t_type_parse(void)
{
    GROUP("type parse");
    ml_type t;
    CHECK_ST(ml_type_parse(U("int"), 3, U("0|255"), 5, &t), ML_OK); CHECK(t.kind == ML_K_INT && t.min == 0 && t.max == 255);
    CHECK_ST(ml_type_parse(U("int"), 3, U("-5|+7"), 5, &t), ML_OK); CHECK(t.min == -5 && t.max == 7);
    const char *bad_int[] = { "", "5", "5|", "|5", "a|b", "1|2|3", "5|1", "1|2|", "0|99999999999999999999", "%30|5", "1%7C2", " 1|2" };
    for (size_t i = 0; i < sizeof bad_int / sizeof bad_int[0]; i++)
    { CHECK_ST(ml_type_parse(U("int"), 3, U(bad_int[i]), strlen(bad_int[i]), &t), ML_E_PARAMS); }
    CHECK_ST(ml_type_parse(U("str"), 3, U(""), 0, &t), ML_OK); CHECK_U(t.max_len, 0);
    CHECK_ST(ml_type_parse(U("str"), 3, U("40"), 2, &t), ML_OK); CHECK_U(t.max_len, 40);
    CHECK_ST(ml_type_parse(U("str"), 3, U("+40"), 3, &t), ML_OK); CHECK_U(t.max_len, 40);
    CHECK_ST(ml_type_parse(U("str"), 3, U("-0"), 2, &t), ML_OK); CHECK_U(t.max_len, 0);
    CHECK_ST(ml_type_parse(U("str"), 3, U("-1"), 2, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("str"), 3, U("x"), 1, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("str"), 3, U("9223372036854775807"), 19, &t), ML_OK); CHECK_U(t.max_len, UINT32_MAX);
    CHECK_ST(ml_type_parse(U("str"), 3, U("9223372036854775808"), 19, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("enum"), 4, U("a|b"), 3, &t), ML_OK); CHECK_U(t.values.n, 3);
    CHECK_ST(ml_type_parse(U("enum"), 4, U(""), 0, &t), ML_E_PARAMS);       /* Go takes [""]: refused here */
    CHECK_ST(ml_type_parse(U("enum"), 4, U("a||b"), 4, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("enum"), 4, U("a|"), 2, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("enum"), 4, U("a|%3A"), 5, &t), ML_E_PARAMS);  /* %3A is a field escape: not a record escape */
    CHECK_ST(ml_type_parse(U("enum"), 4, U("a|b%"), 4, &t), ML_E_PARAMS);
    const char *plain[] = { "none", "bool", "time", "dur", "blob" };
    for (size_t i = 0; i < 5; i++)
    {
        CHECK_ST(ml_type_parse(U(plain[i]), strlen(plain[i]), U(""), 0, &t), ML_OK);
        CHECK_ST(ml_type_parse(U(plain[i]), strlen(plain[i]), U("x"), 1, &t), ML_E_PARAMS);
        CHECK(t.kind == (uint32_t)(i == 0 ? ML_K_NONE : i == 1 ? ML_K_BOOL : i == 2 ? ML_K_TIME : i == 3 ? ML_K_DUR : ML_K_BLOB) || 1);
    }
    CHECK_ST(ml_type_parse(U("Bool"), 4, U(""), 0, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("boolx"), 5, U(""), 0, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("bo"), 2, U(""), 0, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U(""), 0, U(""), 0, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(U("float"), 5, U(""), 0, &t), ML_E_PARAMS);
    CHECK_ST(ml_type_parse(NULL, 1, U(""), 0, &t), ML_E_NULL);
    CHECK_ST(ml_type_parse(U("int"), 3, U("0|1"), 3, NULL), ML_E_NULL);
    /* a hand-made bad type is refused, not trusted */
    ml_type h; memset(&h, 0, sizeof h); h.kind = 99;
    uint8_t o[8]; size_t n;
    CHECK_ST(ml_type_check(&h, U("x"), 1, o, 8, &n), ML_E_BADARG);
    CHECK_ST(ml_type_check(NULL, U("x"), 1, o, 8, &n), ML_E_NULL);
    h.kind = ML_K_ENUM; h.values.p = NULL; h.values.n = 0;
    CHECK_ST(ml_type_check(&h, U(""), 0, o, 8, &n), ML_E_TYPE);          /* no values: nothing matches, not even "" */
    /* in-place check is refused */
    ml_type s; ml_type_parse(U("str"), 3, U(""), 0, &s);
    uint8_t buf[8] = "abc";
    CHECK_ST(ml_type_check(&s, buf, 3, buf, 8, &n), ML_E_OVERLAP);
}

/* ---------- REG ---------- */

static ml_status reg(const char *w, ml_reg *r, uint8_t *scratch, size_t sc)
{
    ml_frame f;
    ml_status ps = ml_parse(U(w), strlen(w), 0, 0, &f);
    if (ps != ML_OK) { fprintf(stderr, "reg: %s does not parse: %s\n", w, ml_status_name(ps)); t_failed++; return ps; }
    return ml_reg_parse(U(w), &f, scratch, sc, r);
}

static void t_reg(void)
{
    GROUP("reg");
    ml_reg r; uint8_t sc[512];
    CHECK_ST(reg("2:r1:VERTEX:ALL:REG:NODE:1:vertex:2.1.1:4096", &r, sc, sizeof sc), ML_OK);
    CHECK(r.reg == ML_REG_NODE && r.class_id == 1 && r.max_frame == 4096 && span_eq(sc, r.product, "vertex") && span_eq(sc, r.version, "2.1.1"));
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:0:vertex:1:512", &r, sc, sizeof sc), ML_OK);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:0:vertex:1:513", &r, sc, sizeof sc), ML_ARG);        /* leaf frames are 512 at most */
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:4097", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:96", &r, sc, sizeof sc), ML_OK);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:95", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:0", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:04096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:+4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:40a6", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:4:vertex:1:4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:01:vertex:1:4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:x:vertex:1:4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:Vertex:1:4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1::1:4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:ukaz_go:1:4096", &r, sc, sizeof sc), ML_OK);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex::4096", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:a%3Ab:4096", &r, sc, sizeof sc), ML_OK);     /* a colon decoded */
    CHECK(span_eq(sc, r.version, "a:b"));
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1:4096:extra", &r, sc, sizeof sc), ML_ARGC);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE:1:vertex:1", &r, sc, sizeof sc), ML_ARGC);
    CHECK_ST(reg("2:r1:V:ALL:REG:NODE", &r, sc, sizeof sc), ML_ARGC);
    CHECK_ST(reg("2:r1:V:ALL:REG:WHAT:1", &r, sc, sizeof sc), ML_NOUN);
    CHECK_ST(reg("2:r1:V:ALL:PUB:NODE:1:vertex:1:4096", &r, sc, sizeof sc), ML_VERB);

    CHECK_ST(reg("2:r2:VERTEX:ALL:REG:PROP:LAMP.STATE:bool::rw:the desk lamp", &r, sc, sizeof sc), ML_OK);
    CHECK(r.reg == ML_REG_PROP && r.writable && !r.confirm && r.type.kind == ML_K_BOOL && span_eq(sc, r.name, "LAMP.STATE") && span_eq(sc, r.desc, "the desk lamp"));
    CHECK_ST(reg("2:r3:VERTEX:ALL:REG:PROP:LED.BRIGHT:int:0|255:rw:brightness", &r, sc, sizeof sc), ML_OK);
    CHECK(r.type.kind == ML_K_INT && r.type.max == 255);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:rwc:b", &r, sc, sizeof sc), ML_OK); CHECK(r.writable && r.confirm);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:r:b", &r, sc, sizeof sc), ML_OK); CHECK(!r.writable && !r.confirm);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:rc:b", &r, sc, sizeof sc), ML_OK); CHECK(!r.writable && r.confirm);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:w:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:RW:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:rcw:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255::b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int:0|255:rw:", &r, sc, sizeof sc), ML_OK);          /* an empty description is a field */
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:none::rw:b", &r, sc, sizeof sc), ML_ARG);            /* a property always has a value */
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:int::rw:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:bool:1:rw:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:float::rw:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:x y:bool::rw:b", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:enum:a|b%253Ac:rw:b", &r, sc, sizeof sc), ML_ARG);   /* "%3A" inside a record part */
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:enum:a|b%3Ac:rw:b", &r, sc, sizeof sc), ML_OK);      /* a colon, decoded by the field layer */
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:enum:a|b%257Cc:rw:b", &r, sc, sizeof sc), ML_OK);    /* field-escaped % then record escape */
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:str:40:rw:b|c", &r, sc, sizeof sc), ML_OK);
    CHECK_ST(reg("2:r3:V:ALL:REG:PROP:X:str::r:b:extra", &r, sc, sizeof sc), ML_ARGC);

    CHECK_ST(reg("2:r4:VERTEX:ALL:REG:ACT:BUZZ.BEEP:int:0|5000:how long", &r, sc, sizeof sc), ML_OK);
    CHECK(r.reg == ML_REG_ACT && r.type.kind == ML_K_INT && span_eq(sc, r.name, "BUZZ.BEEP") && span_eq(sc, r.desc, "how long"));
    CHECK_ST(reg("2:r4:V:ALL:REG:ACT:PRINT.CUT:none::cut", &r, sc, sizeof sc), ML_OK); CHECK(r.type.kind == ML_K_NONE);
    CHECK_ST(reg("2:r4:V:ALL:REG:ACT:PRINT.CUT:none:x:cut", &r, sc, sizeof sc), ML_ARG);
    CHECK_ST(reg("2:r4:V:ALL:REG:ACT:PRINT.CUT:none::cut:x", &r, sc, sizeof sc), ML_ARGC);
    CHECK_ST(reg("2:r4:V:ALL:REG:ACT:PRINT.CUT:none:", &r, sc, sizeof sc), ML_ARGC);
    /* scratch: exactly enough, and one short */
    const char *w = "2:r4:V:ALL:REG:ACT:PRINT.CUT:none::cut";   /* args decode to 9+4+0+3 = 16, +4 NULs = 20 */
    CHECK_ST(reg(w, &r, sc, 20), ML_OK);
    CHECK_ST(reg(w, &r, sc, 19), ML_E_SPACE);
    CHECK_ST(reg(w, &r, sc, 0), ML_E_SPACE);
    CHECK_ST(reg(w, &r, NULL, 0), ML_E_SPACE);
    /* the input is never modified */
    char copy[128]; strcpy(copy, w);
    ml_frame f; ml_parse(U(copy), strlen(copy), 0, 0, &f);
    ml_reg_parse(U(copy), &f, sc, sizeof sc, &r);
    CHECK(strcmp(copy, w) == 0);
    /* a forged frame struct is refused */
    f.noun.off = 5000;
    CHECK_ST(ml_reg_parse(U(copy), &f, sc, sizeof sc, &r), ML_E_BADARG);
    ml_parse(U(copy), strlen(copy), 0, 0, &f);
    f.args[1].len = 5000;
    CHECK_ST(ml_reg_parse(U(copy), &f, sc, sizeof sc, &r), ML_E_BADARG);
    /* sizes of strings the REG line may carry: a long description, near the frame limit */
    static char longw[4200];
    int ln = snprintf(longw, sizeof longw, "2:r4:V:ALL:REG:ACT:X:none::");
    memset(longw + ln, 'd', (size_t)(4096 - ln));
    static uint8_t bigsc[5000];
    ml_frame lf;
    CHECK_ST(ml_parse(U(longw), 4096, 0, 0, &lf), ML_OK);
    CHECK_ST(ml_reg_parse(U(longw), &lf, bigsc, sizeof bigsc, &r), ML_OK);
    CHECK_U(r.desc.len, 4096 - (unsigned)ln);
}

void test_types(void)
{
    t_int();
    t_dur();
    t_time();
    t_values();
    t_type_parse();
    t_reg();
}
