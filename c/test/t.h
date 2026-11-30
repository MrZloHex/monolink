/* t.h -- a tiny test harness. Test code is hosted C and may use libc. */
#ifndef T_H
#define T_H
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../monolink.h"

extern long t_checks, t_failed;
extern const char *t_group;

#define CHECK(c) do { t_checks++; if (!(c)) { t_failed++; \
    fprintf(stderr, "FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, t_group, #c); } } while (0)
#define CHECK_ST(got, want) do { ml_status g_ = (got); ml_status w_ = (want); t_checks++; \
    if (g_ != w_) { t_failed++; fprintf(stderr, "FAIL %s:%d [%s]: %s = %s, want %s\n", __FILE__, __LINE__, \
    t_group, #got, ml_status_name(g_), ml_status_name(w_)); } } while (0)
#define CHECK_U(got, want) do { unsigned long long g_ = (unsigned long long)(got), w_ = (unsigned long long)(want); \
    t_checks++; if (g_ != w_) { t_failed++; fprintf(stderr, "FAIL %s:%d [%s]: %s = %llu, want %llu\n", \
    __FILE__, __LINE__, t_group, #got, g_, w_); } } while (0)

#define GROUP(name) (t_group = (name))

/* Bytes of a C string / literal. */
#define U(s) ((const uint8_t *)(s))
#define SL(s) ((size_t)(sizeof(s) - 1u))

/* A buffer with canary bytes on both sides: a write outside [p, p+cap) is caught
 * even without ASan. */
typedef struct { uint8_t raw[8192 + 64]; uint8_t *p; size_t cap; } guard;
void guard_init(guard *g, size_t cap);
int  guard_ok(const guard *g);

/* Is span s of buf equal to the literal? */
int span_eq(const uint8_t *buf, ml_span s, const char *lit);
int bytes_eq(const uint8_t *a, size_t an, const uint8_t *b, size_t bn);

/* xorshift PRNG, deterministic */
uint64_t rnd(uint64_t *st);

void test_codec(void);
void test_stream(void);
void test_reqtab(void);
void test_types(void);
void test_conf(const char *path);
#endif
