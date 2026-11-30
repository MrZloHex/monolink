/* ml_int.h -- internal helpers of the monolink core. Not part of the API.
 * Freestanding: no libc, no memcpy (a compiler may turn a loop into one,
 * hence -ffreestanding in every build). */
#ifndef ML_INT_H
#define ML_INT_H

#include "monolink.h"

static inline bool ml_is_digit(uint8_t c) { return c >= '0' && c <= '9'; }
static inline bool ml_is_lower(uint8_t c) { return c >= 'a' && c <= 'z'; }
static inline bool ml_is_upper(uint8_t c) { return c >= 'A' && c <= 'Z'; }
static inline bool ml_is_alnum_lower(uint8_t c) { return ml_is_lower(c) || ml_is_digit(c); }

static inline uint8_t ml_upper(uint8_t c) { return (c >= 'a' && c <= 'z') ? (uint8_t)(c - 32u) : c; }

/* -1 when c is not a hex digit. */
static inline int ml_hexval(uint8_t c)
{
    if (c >= '0' && c <= '9') { return (int)(c - '0'); }
    if (c >= 'a' && c <= 'f') { return (int)(c - 'a') + 10; }
    if (c >= 'A' && c <= 'F') { return (int)(c - 'A') + 10; }
    return -1;
}

static inline void ml_zero(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    for (size_t i = 0; i < n; i++) { b[i] = 0; }
}

static inline void ml_copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++) { dst[i] = src[i]; }
}

static inline bool ml_eq(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
    if (an != bn) { return false; }
    for (size_t i = 0; i < an; i++) { if (a[i] != b[i]) { return false; } }
    return true;
}

static inline bool ml_add_ok(size_t a, size_t b, size_t *r)
{
    if (a > SIZE_MAX - b) { return false; }
    *r = a + b;
    return true;
}

/* Do [a, a+an) and [b, b+bn) share a byte? Safe against wrap. */
static inline bool ml_overlap(const void *a, size_t an, const void *b, size_t bn)
{
    if (an == 0 || bn == 0) { return false; }
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    uintptr_t xe = (an > UINTPTR_MAX - x) ? UINTPTR_MAX : x + an;
    uintptr_t ye = (bn > UINTPTR_MAX - y) ? UINTPTR_MAX : y + bn;
    return x < ye && y < xe;
}

/* The field/record layer special characters. */
#define ML_LAYER_FIELD  ((uint8_t)':')
#define ML_LAYER_RECORD ((uint8_t)'|')

/* Internal: is [p, p+n) valid text for a span of the buffer? */
static inline bool ml_span_ok(ml_span s, size_t buflen)
{
    return (size_t)s.off <= buflen && (size_t)s.len <= buflen - (size_t)s.off;
}

/* time/duration, in ml_types.c */
ml_status ml_time_canon(const uint8_t *v, size_t n, uint8_t *out, size_t cap, size_t *out_len);
ml_status ml_dur_canon(const uint8_t *v, size_t n, uint8_t *out, size_t cap, size_t *out_len);

#endif
