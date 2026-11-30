/* REG lines: raw frames, and structured ones built from fuzzed fields */
#include "fuzz_common.h"

static void check_reg(const uint8_t *w, size_t wn)
{
    ml_frame f; ml_reg r; static uint8_t sc[4200];
    if (ml_parse(w, wn, 0, 0, &f) != ML_OK) { return; }
    ml_status st = ml_reg_parse(w, &f, sc, f.len + 16u, &r);
    if (st != ML_OK) { return; }
    MUST(r.reg >= 1 && r.reg <= 3);
    MUST((size_t)r.name.off + r.name.len <= f.len + 16u && (size_t)r.desc.off + r.desc.len <= f.len + 16u);
    if (r.reg == ML_REG_NODE)
    {
        MUST(r.class_id <= 3 && r.max_frame >= ML_MIN_FRAME_DECL && r.max_frame <= ML_MAX_FRAME);
        MUST(r.class_id != 0 || r.max_frame <= ML_MAX_FRAME_LEAF);
        MUST(r.product.len >= 1 && r.product.len <= 31 && r.version.len >= 1 && r.version.len <= 32);
        MUST((size_t)r.product.off + r.product.len <= f.len + 16u);
    }
    else
    {
        MUST(ml_valid_noun(sc + r.name.off, r.name.len));
        MUST(r.type.kind <= ML_K_BLOB);
        MUST(r.reg != ML_REG_PROP || r.type.kind != ML_K_NONE);
        MUST(r.type.kind != ML_K_INT || r.type.min <= r.type.max);
        if (r.type.kind == ML_K_ENUM)
        {
            MUST(r.type.values.n > 0 && r.type.values.p >= sc && r.type.values.p + r.type.values.n <= sc + f.len + 16u);
        }
        /* the type it registers can check a value without trouble */
        uint8_t out[200]; size_t n;
        ml_status cs = ml_type_check(&r.type, (const uint8_t *)"1", 1, out, sizeof out, &n);
        MUST(cs == ML_OK || cs == ML_E_TYPE);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2) { return 0; }
    check_reg(data, size);
    /* structured: noun by first byte, fields separated by 0xFE */
    static const char *nouns[3] = { "NODE", "PROP", "ACT" };
    ml_str args[ML_MAX_ARGS]; uint32_t argc = 0;
    size_t st = 1;
    for (size_t i = 1; i <= size && argc < ML_MAX_ARGS; i++)
    {
        if (i == size || data[i] == 0xFE) { args[argc].p = data + st; args[argc].n = i - st; argc++; st = i + 1; }
    }
    const char *noun = nouns[data[0] % 3];
    ml_msg m = { ML_LIT("r1"), ML_LIT("NODEX"), ML_LIT("ALL"), ML_LIT("REG"), { (const uint8_t *)noun, strlen(noun) }, args, argc };
    static uint8_t w[4200]; size_t wn;
    if (ml_build(w, sizeof w, 0, 0, &m, &wn) == ML_OK) { check_reg(w, wn); }
    return 0;
}
