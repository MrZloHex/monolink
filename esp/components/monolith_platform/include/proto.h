#ifndef __PROTO_H__
#define __PROTO_H__

#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"
#include "monolink.h"

/*
 * The boards' view of a monolink 1.0.0 frame (SPEC.txt Part III): the bytes
 * are parsed and built by the core (monolink.h, the `monolink` component);
 * this file only keeps the parsed frame in the shape the handlers read.
 *
 * Wire format:  2:<ID>:<FROM>:<TO>:<VERB>:<NOUN>[:<ARG>...]
 *
 * v2 alone: a frame that is not is refused by the parser, the hub carries no
 * other. No newline is added or removed here: over WebSocket a frame is one
 * message, and a newline would be data.
 */

/*
 * The largest frame this node takes, escaped, no newline: what it declares in
 * REG:NODE (SPEC §15), and what its receive buffer holds. Never declare more
 * than the buffers hold: the hub refuses to send a node a frame over its
 * declared limit, and trusts that it can hold one up to it. Between
 * ML_MIN_FRAME_DECL (96) and ML_MAX_FRAME (4096); a class 0 node at most
 * ML_MAX_FRAME_LEAF (512).
 *
 * One size for every board: sized for the largest frame any receives (ukaz's
 * OK:AGENDA, whose tail carries a whole day: a class entry runs ~90 bytes once
 * the title is Cyrillic, so six classes plus a few deadlines needs roughly
 * 900). The buffers this sizes are static or on the heap, one set per
 * connection, never nested -- see deliver_line().
 */
#define PROTO_MAX_FRAME  1152

/* An address, verb, noun or id in a proto_frame_t, with its NUL. The core's
 * longest address is ML_MAX_ADDRESS (63). */
#define PROTO_MAX_FIELD    64

/*
 * The arguments of a frame as they arrived, joined by ':'. Sized to hold
 * whatever fits in PROTO_MAX_FRAME: the shortest header, "2:a:A:B:C:D:", is
 * 12 bytes, so no frame the core lets through can have more.
 */
#define PROTO_MAX_TAIL   (PROTO_MAX_FRAME - 12)

/*
 * Inbound and outbound are not the same size, and must not share a limit.
 * Inbound has to hold a whole day of agenda (above). Outbound never does:
 * everything a node sends is a short reply or query. Sizing the TX buffers
 * to PROTO_MAX_FRAME put two ~1.1 KB arrays on the network task's stack on
 * every reply, which overflowed it and rebooted the device. A longer payload
 * (a certificate request) is sent from the heap.
 */
#define PROTO_MAX_REPLY   160   /* payload: "VERB:NOUN[:ARGS]" */
#define PROTO_MAX_TX      320   /* whole frame: "2:<id>:<from>:<to>:<payload>" */

/*
 * One parsed frame. to, from, verb, noun, id, arg1 and arg2 are decoded (arg1
 * and arg2 cut to PROTO_MAX_FIELD - 1 bytes: read a longer argument with
 * proto_arg). `tail` is the argument section exactly as it arrived, escaped,
 * so code that splits it on ':' still splits correctly; use proto_arg or
 * proto_text for values.
 */
typedef struct
{
    unsigned char version;              /* always 2: v1 is refused */
    char id   [ML_MAX_ID + 1];          /* echoed in the reply */
    unsigned char argc;                 /* arguments after NOUN */
    bool action;                        /* set by the dispatcher: asked as DO */
    char to   [PROTO_MAX_FIELD];
    char from [PROTO_MAX_FIELD];
    char verb [PROTO_MAX_FIELD];
    char noun [PROTO_MAX_FIELD];
    char arg1 [PROTO_MAX_FIELD];
    char arg2 [PROTO_MAX_FIELD];
    char tail [PROTO_MAX_TAIL + 1];     /* the arguments as they arrived */
} proto_frame_t;

/*
 * Parse one frame of `len` bytes (not NUL-terminated, no newline; `raw` is
 * not modified) by ml_parse with ML_F_LINE: version, grammar, escapes, no CR, LF
 * or NUL anywhere, UTF-8, at most PROTO_MAX_FRAME bytes. ESP_ERR_INVALID_ARG if it is malformed, in whatever
 * way; the caller drops it.
 */
esp_err_t
proto_parse(const char *raw, size_t len, proto_frame_t *f);

/*
 * Argument i, decoded. Returns its length, or -1 if there is no such argument
 * or it does not fit with its NUL in `cap`.
 */
int
proto_arg(const proto_frame_t *f, size_t i, char *out, size_t cap);

/*
 * Turn f->tail into the frame's arguments as one text, in place, and return
 * its length: the decoded arguments joined by ':' (an escaped field has no
 * raw ':', so it is unescaped by the core in one pass).
 *
 * After this the tail is no longer wire form. In place because the frame is
 * the network task's own, and a kilobyte copy is more than it can spare.
 */
int
proto_text(proto_frame_t *f);

/*
 * A frame "2:<id>:<from>:<to>:<payload>", no newline, answering a request or
 * announcing. payload is "VERB:NOUN[:ARG...]": split at each ':' into the
 * verb, the noun and the arguments, which the core validates (UTF-8 too) and
 * escapes, so a '%' in one is sent as %25. Returns the length, or -1 if the
 * payload cannot be a frame or does not fit in `sz` with its NUL.
 */
int
proto_build_v2(char *buf, size_t sz,
               const char *id, const char *from, const char *to,
               const char *payload);

#endif /* __PROTO_H__ */
