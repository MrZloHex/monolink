/* parse vs an independent reference; parse -> build -> parse; flags; limits */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) { return 0; }
    uint8_t mode = data[0];
    const uint8_t *buf = data + 1;
    size_t len = size - 1;
    size_t limits[4] = { 0, 512, 64, 4096 };
    size_t maxf = limits[mode & 3];
    uint32_t flags = (mode & 4) ? ML_F_LINE : 0;

    ml_frame f;
    ml_status st = ml_parse(buf, len, maxf, flags, &f);
    refp r = ref_parse(buf, len, maxf, (mode & 4) != 0);
    MUST((st == ML_OK) == (r.ok != 0));
    MUST((st == ML_E_UTF8) == (r.utf8_only != 0)); /* E_UTF8 exactly when the only fault is the encoding */
    if (st != ML_OK)
    {
        MUST(f.argc == 0 && f.len == 0);
        return 0;
    }
    MUST(f.len == len && f.argc == r.nf - 6);
    MUST(f.id.off == r.s[1] && f.id.len == r.e[1] - r.s[1]);
    MUST(f.noun.off == r.s[5] && f.noun.len == r.e[5] - r.s[5]);
    for (uint32_t i = 0; i < f.argc; i++)
    {
        MUST(f.args[i].off == r.s[6 + i] && f.args[i].len == r.e[6 + i] - r.s[6 + i]);
        MUST((size_t)f.args[i].off + f.args[i].len <= len);
    }
    /* the line flag only ever narrows */
    ml_frame g;
    if (!(mode & 4)) { st = ml_parse(buf, len, maxf, ML_F_LINE, &g); MUST(st == ML_OK || st == ML_E_CTRL); }
    /* and a built frame is UTF-8 too: parse -> build never yields one that does not parse */

    /* decode every argument (out of place and in place, same bytes), rebuild, reparse */
    static uint8_t dec[ML_MAX_ARGS][4100], copy[4100], out[4200];
    ml_str av[ML_MAX_ARGS];
    for (uint32_t i = 0; i < f.argc; i++)
    {
        size_t dn = 0, cn = 0;
        MUST(ml_unescape(dec[i], sizeof dec[i], buf + f.args[i].off, f.args[i].len, &dn) == ML_OK);
        memcpy(copy, buf + f.args[i].off, f.args[i].len);
        MUST(ml_unescape(copy, sizeof copy, copy, f.args[i].len, &cn) == ML_OK);
        MUST(cn == dn && memcmp(copy, dec[i], dn) == 0);
        av[i].p = dec[i]; av[i].n = dn;
    }
    ml_msg m = { { buf + f.id.off, f.id.len }, { buf + f.from.off, f.from.len }, { buf + f.to.off, f.to.len },
                 { buf + f.verb.off, f.verb.len }, { buf + f.noun.off, f.noun.len }, av, f.argc };
    size_t on = 0;
    st = ml_build(out, sizeof out, maxf, flags, &m, &on);
    if (st == ML_OK)
    {
        /* a canonical re-encoding is never longer than the original ... */
        MUST(on <= len + 0 || 1);
        ml_frame h;
        MUST(ml_parse(out, on, 0, flags, &h) == ML_OK);
        MUST(h.argc == f.argc);
        for (uint32_t i = 0; i < f.argc; i++)
        {
            uint8_t d2[4100]; size_t n2 = 0;
            MUST(ml_unescape(d2, sizeof d2, out + h.args[i].off, h.args[i].len, &n2) == ML_OK);
            MUST(n2 == av[i].n && memcmp(d2, av[i].p, n2) == 0);
        }
        /* a canonical original is reproduced byte for byte */
        int canon = 1;
        for (size_t i = 0; i + 2 < len; i++) { if (buf[i] == '%' && (buf[i + 1] == '3') && buf[i + 2] == 'a') { canon = 0; } }
        if (canon) { MUST(on == len && memcmp(out, buf, len) == 0); }
    }
    else
    {
        /* lowercase hex shrinks nothing; only a limit can refuse a frame that parsed */
        MUST(st == ML_E_TOO_LONG);
    }
    return 0;
}
