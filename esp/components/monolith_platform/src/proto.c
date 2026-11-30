#include "proto.h"

#include <stdint.h>
#include <string.h>

/* The core takes (pointer, length); the board holds C strings. */
static ml_str
cstr(const char *s)
{
    return (ml_str){ (const uint8_t *)s, strlen(s) };
}

static void
copy_span(char *dst, size_t dst_sz, const char *raw, ml_span s)
{
    size_t n = (s.len < dst_sz - 1) ? s.len : dst_sz - 1;
    memcpy(dst, raw + s.off, n);
    dst[n] = '\0';
}

/* The decoded argument, cut to what `dst` holds: the first two arguments are
 * copied into fixed fields for the handlers that only want a word. The wire
 * text is cut where it does not split an escape; its decoded form is never
 * longer than it. */
static void
decode_bounded(char *dst, size_t dst_sz, const char *raw, ml_span s)
{
    size_t n = s.len;
    if (n > dst_sz - 1)
    {
        n = dst_sz - 1;
        const uint8_t *w = (const uint8_t *)raw + s.off;
        if (n >= 1 && w[n - 1] == '%') { n -= 1; }
        else if (n >= 2 && w[n - 2] == '%') { n -= 2; }
    }
    size_t out = 0;
    if (ml_unescape((uint8_t *)dst, dst_sz, (const uint8_t *)raw + s.off, n, &out) != ML_OK)
    { dst[0] = '\0'; }
}

esp_err_t
proto_parse(const char *raw, size_t len, proto_frame_t *f)
{
    if (!raw || !f)
    { return ESP_ERR_INVALID_ARG; }

    memset(f, 0, sizeof(*f));

    /* ML_F_LINE: the handlers hold C strings and the frame is one message, so a
     * CR, LF or NUL anywhere in it is refused, whole, never half used. */
    ml_frame mf;
    if (ml_parse((const uint8_t *)raw, len, PROTO_MAX_FRAME, ML_F_LINE, &mf) != ML_OK)
    { return ESP_ERR_INVALID_ARG; }

    f->version = 2;
    copy_span(f->id,   sizeof(f->id),   raw, mf.id);
    copy_span(f->from, sizeof(f->from), raw, mf.from);
    copy_span(f->to,   sizeof(f->to),   raw, mf.to);
    copy_span(f->verb, sizeof(f->verb), raw, mf.verb);
    copy_span(f->noun, sizeof(f->noun), raw, mf.noun);
    f->argc = (unsigned char)mf.argc;

    if (mf.argc > 0)
    {
        size_t tail = len - mf.args[0].off;
        if (tail > PROTO_MAX_TAIL)
        { return ESP_ERR_INVALID_ARG; }   /* cannot happen under PROTO_MAX_FRAME */
        memcpy(f->tail, raw + mf.args[0].off, tail);
        f->tail[tail] = '\0';
        decode_bounded(f->arg1, sizeof(f->arg1), raw, mf.args[0]);
    }
    if (mf.argc > 1)
    { decode_bounded(f->arg2, sizeof(f->arg2), raw, mf.args[1]); }
    return ESP_OK;
}

int
proto_arg(const proto_frame_t *f, size_t i, char *out, size_t cap)
{
    if (!f || !out || cap == 0 || i >= f->argc)
    { return -1; }
    const char *p = f->tail;
    for (size_t k = 0; k < i; k++)
    {
        p = strchr(p, ':');
        if (!p) { return -1; }
        p++;
    }
    const char *e   = strchr(p, ':');
    size_t      len = e ? (size_t)(e - p) : strlen(p);

    size_t n = 0;
    if (ml_unescaped_len((const uint8_t *)p, len, &n) != ML_OK || n >= cap)
    { return -1; }
    if (ml_unescape((uint8_t *)out, cap, (const uint8_t *)p, len, &n) != ML_OK)
    { return -1; }
    return (int)n;
}

int
proto_text(proto_frame_t *f)
{
    if (!f)
    { return -1; }
    size_t n = 0;
    uint8_t *t = (uint8_t *)f->tail;
    if (ml_unescape(t, sizeof(f->tail), t, strlen(f->tail), &n) != ML_OK)
    { return -1; }
    return (int)n;
}

int
proto_build_v2(char *buf, size_t sz,
               const char *id, const char *from, const char *to,
               const char *payload)
{
    if (!buf || !id || !from || !to || !payload || sz < 3)
    { return -1; }

    /* verb, noun, then up to ML_MAX_ARGS arguments */
    ml_str part[2 + ML_MAX_ARGS];
    size_t np = 0;
    for (const char *p = payload;;)
    {
        if (np == sizeof(part) / sizeof(part[0])) { return -1; }
        const char *e = strchr(p, ':');
        part[np++] = (ml_str){ (const uint8_t *)p, e ? (size_t)(e - p) : strlen(p) };
        if (!e) { break; }
        p = e + 1;
    }
    if (np < 2)
    { return -1; }

    ml_msg m = { .id = cstr(id), .from = cstr(from), .to = cstr(to),
                 .verb = part[0], .noun = part[1],
                 .args = part + 2, .argc = (uint32_t)(np - 2) };
    size_t n = 0;
    if (ml_build((uint8_t *)buf, sz, ML_MAX_FRAME, 0, &m, &n) != ML_OK || n >= sz)
    { return -1; }
    return (int)n;
}
