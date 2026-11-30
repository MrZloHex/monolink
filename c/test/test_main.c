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

int main(int argc, char **argv)
{
    const char *conf = argc > 1 ? argv[1] : "../testdata/conformance.json";
    test_codec();
    test_stream();
    test_reqtab();
    test_types();
    test_conf(conf);
    printf("%ld checks, %ld failed\n", t_checks, t_failed);
    return t_failed ? 1 : 0;
}
