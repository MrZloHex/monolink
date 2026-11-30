/* build from arbitrary fields: success parses back to the same values; failure is a clean error */
#include "fuzz_common.h"

static ml_str piece(cur *c, size_t maxn)
{
    uint8_t l = cu8(c); const uint8_t *p; ml_str s;
    size_t n = ctake(c, (size_t)l * (maxn / 255 + 1) > maxn ? maxn : (size_t)l * (maxn / 255 + 1), &p);
    s.p = p; s.n = n; return s;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    cur c = { data, size };
    uint8_t mode = cu8(&c);
    size_t limits[4] = { 0, 512, 64, 4096 };
    ml_str id = piece(&c, 12), from = piece(&c, 70), to = piece(&c, 70), verb = piece(&c, 20), noun = piece(&c, 70);
    ml_str args[ML_MAX_ARGS + 2]; uint32_t ac = cu8(&c) % (ML_MAX_ARGS + 2);
    for (uint32_t i = 0; i < ac; i++) { args[i] = piece(&c, 600); }
    ml_msg m = { id, from, to, verb, noun, args, ac };
    static uint8_t out[8200];
    size_t cap = (mode & 8) ? (size_t)cu8(&c) * 4 : sizeof out, n = 0, sz = 0;
    uint32_t flags = (mode & 4) ? ML_F_LINE : 0;
    ml_status ss = ml_build_size(limits[mode & 3], flags, &m, &sz);
    ml_status st = ml_build(out, cap, limits[mode & 3], flags, &m, &n);
    if (ss == ML_OK) { MUST(st == ML_OK || st == ML_E_SPACE); if (st == ML_OK) { MUST(n == sz); } else { MUST(sz > cap); } }
    else { MUST(st == ss); }
    {   /* E_UTF8 exactly when an argument is not UTF-8 (and nothing earlier is wrong) */
        int allok = 1; for (uint32_t i = 0; i < ac; i++) { if (!r_utf8(args[i].p, args[i].n)) { allok = 0; } }
        if (ss == ML_OK) { MUST(allok); }
        if (ss == ML_E_UTF8) { MUST(!allok); }
    }
    if (st != ML_OK) { return 0; }
    MUST(n <= (limits[mode & 3] ? limits[mode & 3] : 4096));
    ml_frame f;
    MUST(ml_parse(out, n, limits[mode & 3], flags, &f) == ML_OK);
    MUST(f.argc == ac && f.id.len == id.n && memcmp(out + f.id.off, id.p, id.n) == 0);
    MUST(f.noun.len == noun.n && memcmp(out + f.noun.off, noun.p, noun.n) == 0);
    for (uint32_t i = 0; i < ac; i++)
    {
        static uint8_t d[8200]; size_t dn;
        MUST(ml_unescape(d, sizeof d, out + f.args[i].off, f.args[i].len, &dn) == ML_OK);
        MUST(dn == args[i].n && (dn == 0 || memcmp(d, args[i].p, dn) == 0));
    }
    return 0;
}
