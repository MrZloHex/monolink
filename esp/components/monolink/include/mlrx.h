/*
 * mlrx.h -- one WebSocket message, one frame.
 *
 * Since monolink 1.0.0 the hub passes an argument's bytes unchanged, and CR
 * and LF are data in it. A board that cut a message at a newline would parse
 * what follows as a frame of its own, from a sender it never checked: text
 * that reaches a board in an argument (a place name, a label) could forge
 * one. So a message is never split: this assembles the payloads of the
 * WebSocket frames of ONE message (continuation frames included) into the
 * caller's buffer, and hands it over whole when the final frame is complete.
 * A message longer than the buffer is dropped whole, never cut.
 *
 * Plain C, no ESP-IDF: it runs on a host (each board's `make conformance`).
 */
#ifndef MLRX_H
#define MLRX_H

#include <stdbool.h>
#include <stddef.h>

typedef enum
{
    MLRX_MORE = 0,      /* the message is not complete */
    MLRX_MESSAGE,       /* complete: mlrx_t.buf holds mlrx_t.len bytes, valid until the next feed */
    MLRX_TOO_LONG       /* complete, but over the buffer: dropped whole (mlrx_t.skipped bytes) */
} mlrx_event;

typedef struct
{
    char   *buf;
    size_t  cap;
    size_t  len;        /* bytes held */
    bool    skipping;   /* the message outgrew the buffer: its rest is only counted */
    size_t  skipped;    /* its bytes so far, once skipping */
    bool    done;       /* the last feed ended a message: the next starts a new one */
} mlrx_t;

/* buf has room for cap bytes of one message. Also the reset between connections. */
void mlrx_init(mlrx_t *r, char *buf, size_t cap);

/*
 * n bytes of the current message's payload. frame_done: they end the payload
 * of the WebSocket frame they came from; fin: that frame is the message's
 * last (the FIN flag). The message is complete when both are true; the result
 * is then MLRX_MESSAGE or MLRX_TOO_LONG and the assembler is empty for the
 * next message (the bytes in buf stay until the next feed).
 */
mlrx_event mlrx_feed(mlrx_t *r, const char *data, size_t n, bool frame_done, bool fin);

/*
 * A read of the transport that returned 0 bytes is a timeout, or a data frame
 * with no payload -- and the second may be a message's FIN (a fragmented
 * message may end in an empty frame). Which one, from what the transport
 * reports after the read: the opcode of the frame whose header it just read
 * (RFC 6455: 0 continuation, 1 text, 2 binary; anything else -- control
 * frames, or none because the read timed out before a header -- is not one)
 * and the payload length of that frame. A mid-frame timeout keeps the
 * frame's opcode but its length is not 0. True: feed (0 bytes, frame_done,
 * the FIN flag) to mlrx_feed, or the next message is glued on to this one.
 */
bool mlrx_empty_frame(int opcode, int payload_len);

#endif /* MLRX_H */
