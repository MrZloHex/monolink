/*
 * The boards' host conformance run: monolink's table (testdata/conformance.json,
 * format 2) through the C core as the board builds it, then through the board's
 * own proto.c, the layer between the core and its handlers.
 *
 *     conformance_test <conformance.json>
 *
 * Built by each board's `make conformance`. The core half is monolink/c's own
 * test_conf.c, unchanged; this file is only the harness it needs.
 */
#include "t.h"

long t_checks, t_failed;
const char *t_group = "";

void guard_init(guard *g, size_t cap)
{
    memset(g->raw, 0xA5, sizeof g->raw);
    g->p = g->raw + 32;
    g->cap = cap;
}

int guard_ok(const guard *g)
{
    for (size_t i = 0; i < 32; i++) { if (g->raw[i] != 0xA5) { return 0; } }
    for (size_t i = g->cap; i < g->cap + 32; i++) { if (g->p[i] != 0xA5) { return 0; } }
    return 1;
}

int span_eq(const uint8_t *buf, ml_span s, const char *lit)
{
    return bytes_eq(buf + s.off, s.len, (const uint8_t *)lit, strlen(lit));
}

int bytes_eq(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
    return an == bn && (an == 0 || memcmp(a, b, an) == 0);
}

uint64_t rnd(uint64_t *st)
{
    uint64_t x = *st ? *st : 0x9E3779B97F4A7C15ull;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    *st = x;
    return x;
}

void test_adapter(const char *path);

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s conformance.json\n", argv[0]); return 2; }
    test_conf(argv[1]);
    long core_checks = t_checks;
    test_adapter(argv[1]);
    printf("monolink conformance: core %ld checks, board proto layer %ld checks, %ld failed\n",
           core_checks, t_checks - core_checks, t_failed);
    return t_failed ? 1 : 0;
}
