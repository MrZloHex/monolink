/* field/record unescape vs model, escape -> unescape identity, split/join */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static uint8_t a[9000], b[9000], c[9000];
    if (size > 4500) { return 0; }
    for (int layer = 0; layer < 2; layer++)
    {
        size_t n1 = 0, n2 = 0;
        ml_status s1 = layer ? ml_record_unescape(a, sizeof a, data, size, &n1) : ml_unescape(a, sizeof a, data, size, &n1);
        size_t un = 0;
        ml_status sv = layer ? ml_record_unescaped_len(data, size, &un) : ml_unescaped_len(data, size, &un);
        MUST(sv == s1 || (s1 == ML_E_SPACE && sv == ML_OK));
        if (s1 == ML_OK)
        {
            MUST(un == n1 && n1 <= size);
            memcpy(b, data, size);
            s1 = layer ? ml_record_unescape(b, sizeof b, b, size, &n2) : ml_unescape(b, sizeof b, b, size, &n2);
            MUST(s1 == ML_OK && n1 == n2 && memcmp(a, b, n1) == 0);
            /* re-escape and decode again is the identity on the decoded bytes */
            size_t en = 0, dn = 0;
            MUST((layer ? ml_record_escape(c, sizeof c, a, n1, &en) : ml_escape(c, sizeof c, a, n1, &en)) == ML_OK);
            MUST(en == (layer ? ml_record_escape_len(a, n1) : ml_escape_len(a, n1)));
            for (size_t i = 0; i < en; i++) { MUST(c[i] != (layer ? '|' : ':')); }
            MUST((layer ? ml_record_unescape(b, sizeof b, c, en, &dn) : ml_unescape(b, sizeof b, c, en, &dn)) == ML_OK);
            MUST(dn == n1 && memcmp(a, b, n1) == 0);
        }
        else
        {
            /* a refusal leaves an in-place input exactly as it was */
            memcpy(b, data, size);
            s1 = layer ? ml_record_unescape(b, sizeof b, b, size, &n2) : ml_unescape(b, sizeof b, b, size, &n2);
            MUST(s1 == ML_E_ESCAPE && memcmp(b, data, size) == 0);
        }
    }
    /* any bytes are a valid thing to escape */
    size_t en = 0, dn = 0;
    MUST(ml_escape(c, sizeof c, data, size, &en) == ML_OK);
    MUST(ml_unescape(b, sizeof b, c, en, &dn) == ML_OK && dn == size && (size == 0 || memcmp(b, data, size) == 0));
    /* split/join: split any bytes as a record, parts decode or the whole is refused */
    ml_span sp[64]; size_t np = 0;
    ml_status ss = ml_record_split(data, size, sp, 64, &np);
    if (ss == ML_OK)
    {
        MUST(np >= 1 && np <= 64);
        size_t bars = 0;
        for (size_t i = 0; i < size; i++) { bars += data[i] == '|'; }
        MUST(np == bars + 1);
        ml_str parts[64]; static uint8_t store[64][4600];
        for (size_t i = 0; i < np; i++)
        {
            size_t pn = 0;
            MUST(ml_record_unescape(store[i], sizeof store[i], data + sp[i].off, sp[i].len, &pn) == ML_OK);
            parts[i].p = store[i]; parts[i].n = pn;
        }
        size_t jn = 0;
        if (ml_record_join(c, sizeof c, parts, np, &jn) == ML_OK)
        {
            ml_span sp2[64]; size_t np2 = 0;
            MUST(ml_record_split(c, jn, sp2, 64, &np2) == ML_OK && np2 == np);
            for (size_t i = 0; i < np; i++)
            {
                size_t pn = 0;
                MUST(ml_record_unescape(b, sizeof b, c + sp2[i].off, sp2[i].len, &pn) == ML_OK);
                MUST(pn == parts[i].n && (pn == 0 || memcmp(b, parts[i].p, pn) == 0));
            }
        }
    }
    else { MUST(ss == ML_E_ESCAPE || ss == ML_E_SPACE); }
    return 0;
}
