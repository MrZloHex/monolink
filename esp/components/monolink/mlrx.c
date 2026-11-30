#include "mlrx.h"

#include <string.h>

void
mlrx_init(mlrx_t *r, char *buf, size_t cap)
{
    r->buf      = buf;
    r->cap      = cap;
    r->len      = 0;
    r->skipping = false;
    r->skipped  = 0;
    r->done     = false;
}

mlrx_event
mlrx_feed(mlrx_t *r, const char *data, size_t n, bool frame_done, bool fin)
{
    if (r->done)
    {   /* the last message was handed over, and its bytes with it */
        r->len = 0; r->skipping = false; r->skipped = 0; r->done = false;
    }

    if (r->skipping)
    { r->skipped += n; }
    else if (n <= r->cap - r->len)
    {
        if (n) { memcpy(r->buf + r->len, data, n); }
        r->len += n;
    }
    else
    {   /* it outgrew the buffer: drop it whole, count the rest */
        r->skipping = true;
        r->skipped  = r->len + n;
        r->len      = 0;
    }

    if (!(frame_done && fin))
    { return MLRX_MORE; }

    r->done = true;
    return r->skipping ? MLRX_TOO_LONG : MLRX_MESSAGE;
}

bool
mlrx_empty_frame(int opcode, int payload_len)
{
    return payload_len == 0 && (opcode == 0 || opcode == 1 || opcode == 2);
}
