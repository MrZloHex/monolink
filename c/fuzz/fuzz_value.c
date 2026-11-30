/* type parse + value check: canonical forms are fixed points; capacity behaves */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) { return 0; }
    static const char *kinds[] = { "none", "bool", "int", "str", "enum", "time", "dur", "blob" };
    const char *kind = kinds[data[0] % 8];
    size_t pl = data[1] % 40; if (pl > size - 2) { pl = size - 2; }
    const uint8_t *params = data + 2, *v = data + 2 + pl;
    size_t vl = size - 2 - pl;
    ml_type t;
    if (ml_type_parse((const uint8_t *)kind, strlen(kind), params, pl, &t) != ML_OK) { return 0; }
    static uint8_t out[8000], out2[8000], small[64];
    size_t n = 0, n2 = 0;
    ml_status st = ml_type_check(&t, v, vl, out, vl + 32 > sizeof out ? sizeof out : vl + 32, &n);
    MUST(st == ML_OK || st == ML_E_TYPE || (st == ML_E_SPACE && vl + 32 > sizeof out));
    if (st != ML_OK) { return 0; }
    MUST(n <= vl + 32);
    /* the canonical form is valid and is its own canonical form */
    MUST(ml_type_check(&t, out, n, out2, sizeof out2, &n2) == ML_OK);
    MUST(n2 == n && memcmp(out, out2, n) == 0);
    /* every smaller capacity gives space or the same answer; never a write outside */
    for (size_t cap = 0; cap <= 48 && cap <= n + 1; cap++)
    {
        memset(small, 0xA5, sizeof small);
        ml_status s2 = ml_type_check(&t, v, vl, small, cap, &n2);
        if (cap < n) { MUST(s2 == ML_E_SPACE); }
        else { MUST(s2 == ML_OK && n2 == n && memcmp(small, out, n) == 0); }
        for (size_t i = cap; i < sizeof small; i++) { MUST(small[i] == 0xA5); }
    }
    switch (t.kind)
    {
    case ML_K_INT: { int64_t a, b; MUST(ml_parse_i64(v, vl, &a) == ML_OK && ml_parse_i64(out, n, &b) == ML_OK && a == b && a >= t.min && a <= t.max); break; }
    case ML_K_STR: MUST(n == vl && memcmp(out, v, n) == 0); for (size_t i = 0; i < n; i++) { MUST(out[i] >= 0x20 && out[i] != 0x7F); } break;
    case ML_K_BOOL: MUST((n == 2 && !memcmp(out, "ON", 2)) || (n == 3 && !memcmp(out, "OFF", 3))); break;
    case ML_K_NONE: MUST(n == 0 && vl == 0); break;
    case ML_K_BLOB: MUST(n == 71 && !memcmp(out, v, 71)); break;
    case ML_K_TIME: MUST(n == 20 || n == 25); MUST(out[n - 1] == 'Z' || out[n - 6] == '+' || out[n - 6] == '-'); break;
    default: break;
    }
    return 0;
}
