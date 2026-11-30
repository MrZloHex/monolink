/*
 * monolink.h -- the monolink 1.0.0 wire, in freestanding C11.
 *
 * SPEC.txt Part III (the frame), Part IV (types, registration).
 * This header is the contract: the Go binding (cgo), monoweb (WASM), the
 * ESP32 boards and any later implementation sit behind it, and
 * testdata/conformance.json plus the fuzz corpus prove each of them.
 *
 * RULES OF THE CORE
 *   - Only <stddef.h>, <stdint.h>, <stdbool.h>. No libc call is made: no
 *     memcpy, strlen, malloc, printf. `make wasm` links it with no undefined
 *     symbol to prove it.
 *   - No global or static mutable state, no callbacks, no varargs, no
 *     unions, no bitfields, no allocation. The caller owns every buffer.
 *     Every struct is plain, with fixed-width members.
 *   - Inputs are (pointer, length). Nothing relies on NUL termination of an
 *     input. A pointer may be NULL only when its length is 0; otherwise
 *     ML_E_NULL. Output buffers are (pointer, capacity); on success an
 *     output is NUL-terminated when capacity > length written (the NUL is
 *     not counted), and on failure its contents are unspecified.
 *   - Time is a caller-supplied uint64 of milliseconds on any monotonic
 *     clock. Entropy is caller-supplied. Neither is ever read from the
 *     environment.
 *   - Arithmetic on lengths is overflow-checked; nothing reads past a
 *     length or writes past a capacity.
 *   - A function is thread-safe on distinct objects; none locks anything.
 *
 * STATUS CODES
 *   Values 1..11 are the closed set of wire ERR codes (SPEC section 13) and
 *   have those exact meanings. Values from 32 distinguish what went wrong
 *   inside the core; ml_wire_code() maps every status to the ERR code a node
 *   should answer with (0 for ML_OK, and for conditions that have no
 *   answer, ML_INTERNAL is never invented: see the table in monolink.c).
 */
#ifndef MONOLINK_H
#define MONOLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Version and limits (SPEC section 15). Normative.                    */
/* ------------------------------------------------------------------ */

#define ML_VERSION_MAJOR 1
#define ML_VERSION_MINOR 0
#define ML_VERSION_PATCH 0

#define ML_MAX_FRAME       4096u /* bytes, escaped, no newline       */
#define ML_MAX_FRAME_LEAF   512u /* class 0 nodes                    */
#define ML_MIN_FRAME_DECL    96u /* least a node may declare in REG: the hub's own
                                    ERR to it, "2:" id(8) from(31) to(31) ERR code(8)
                                    with their separators, is 87 bytes, and must fit */
#define ML_MAX_ARGS           16u
#define ML_MAX_ADDRESS        63u
#define ML_MAX_NODE           31u
#define ML_MAX_ID              8u
#define ML_MAX_VERB           15u
#define ML_MAX_NOUN           63u
#define ML_MAX_MORE           64u /* MORE parts of one streamed reply */
#define ML_DEFAULT_WINDOW     16u /* requests a node keeps in flight  */

/* There is NO per-argument limit: an argument may be as long as the frame
 * allows. Header fields keep the limits above. */

/* Default lifetimes for ml_reqtab, milliseconds. */
#define ML_LATE_MS_DEFAULT   300000u /* a given-up request is remembered 5 min */
#define ML_LINGER_MS_DEFAULT  30000u /* an answered request, 30 s              */

/* Parse/build flags. */
#define ML_F_LINE 1u /* the transport is line framed (USART): refuse CR, LF
                        and NUL anywhere in the frame (ML_E_CTRL). Without
                        it a frame is bytes, as on WebSocket: the core
                        accepts any byte in an argument, and never alters
                        one. */

/* ------------------------------------------------------------------ */
/* Status                                                              */
/* ------------------------------------------------------------------ */

typedef enum ml_status {
    ML_OK = 0,

    /* the wire's closed ERR set, SPEC section 13 */
    ML_VERB = 1,
    ML_NOUN = 2,
    ML_ARGC = 3,
    ML_ARG = 4,
    ML_NAC = 5,
    ML_STATE = 6,
    ML_BUSY = 7,
    ML_TIMEOUT = 8,
    ML_DENIED = 9,
    ML_MEM = 10,
    ML_INTERNAL = 11,

    /* distinctions made by the core */
    ML_E_NULL = 32,     /* NULL pointer with a non-zero length, or NULL result */
    ML_E_BADARG,        /* a caller's parameter is out of range              */
    ML_E_SPACE,         /* output buffer too small                           */
    ML_E_OVERLAP,       /* input and output overlap (other than in place)    */
    ML_E_EMPTY,         /* empty frame                                       */
    ML_E_VERSION,       /* frame does not start with "2:" (v1 is removed)    */
    ML_E_SHORT,         /* fewer than the six header fields                  */
    ML_E_TOO_LONG,      /* frame over the limit in force                     */
    ML_E_ID,            /* header id outside 1..8 of [0-9a-z]                */
    ML_E_ADDRESS,       /* from / to / peer outside the address grammar      */
    ML_E_VERB_SYNTAX,   /* header verb outside 1..15 of [A-Z]                */
    ML_E_NOUN_SYNTAX,   /* header noun outside 1..63 of [A-Za-z0-9_.-]       */
    ML_E_ARGS,          /* more than 16 arguments                            */
    ML_E_ESCAPE,        /* a '%' that is not a known escape                  */
    ML_E_CTRL,          /* ML_F_LINE and a CR, LF or NUL                     */
    ML_E_NUMBER,        /* numeric text outside its grammar or range         */
    ML_E_TYPE,          /* a value that does not fit its type                */
    ML_E_PARAMS,        /* type parameters outside their grammar             */
    ML_E_STREAM,        /* a streamed reply broke its rules (see ml_violation)*/
    ML_E_DUP,           /* id already pending or remembered                  */
    ML_E_FULL,          /* no free slot                                      */
    ML_E_NOTFOUND,      /* no such request                                   */
    ML_E_UTF8,          /* the frame is not valid UTF-8 (SPEC section 9)     */
    ML_E_COUNT_
} ml_status;

/* The ERR code to answer with: ML_VERB..ML_INTERNAL, or ML_OK when no
 * answer is possible or none is owed (a frame that never parsed has no id to
 * answer). */
ml_status   ml_wire_code(ml_status s);
/* A static, NUL-terminated name, e.g. "E_ESCAPE"; "?" for an unknown value.
 * Never changes at run time. */
const char *ml_status_name(ml_status s);
/* ERR noun of a wire code ("ARGC"), NULL when s is not 1..11. */
const char *ml_code_noun(ml_status s);
/* True when the noun (ptr,len) is one of the closed ERR set. */
bool        ml_code_known(const uint8_t *noun, size_t len);

/* ------------------------------------------------------------------ */
/* Plain pieces                                                        */
/* ------------------------------------------------------------------ */

typedef struct ml_str {
    const uint8_t *p;
    size_t         n;
} ml_str;

/* A string literal as an ml_str. */
#define ML_LIT(s) ((ml_str){ (const uint8_t *)(s), sizeof(s) - 1u })

/* A view of part of a buffer; offsets are bytes from the buffer's start. */
typedef struct ml_span {
    uint32_t off;
    uint32_t len;
} ml_span;

/* ------------------------------------------------------------------ */
/* Field and record layers (SPEC section 10)                           */
/* ------------------------------------------------------------------ */

/* Field layer, every field of a frame:   "%" <-> %25    ":" <-> %3A
 * Record layer, each part of a record:   "%" <-> %25    "|" <-> %7C
 * On read ONLY those escapes are known; hex digits may be either case;
 * any other "%" sequence, including a truncated one, is ML_E_ESCAPE and is
 * never passed through. Every other byte, including NUL, CR and LF, is data;
 * but a frame as a whole is UTF-8 (ml_parse and ml_build refuse what is not),
 * so an argument is text in which any character may stand.
 *
 * Escape never runs in place. Unescape may run in place (dst == src): the
 * output never outruns the input. Any other overlap is ML_E_OVERLAP.
 * *out_len (may be NULL) receives the bytes written. */
size_t    ml_escape_len(const uint8_t *src, size_t len);        /* saturates at SIZE_MAX */
size_t    ml_record_escape_len(const uint8_t *src, size_t len); /* saturates at SIZE_MAX */
ml_status ml_escape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len);
ml_status ml_unescape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len);
ml_status ml_record_escape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len);
ml_status ml_record_unescape(uint8_t *dst, size_t cap, const uint8_t *src, size_t len, size_t *out_len);
/* Validity and decoded length without writing: ML_OK or ML_E_ESCAPE. */
ml_status ml_unescaped_len(const uint8_t *src, size_t len, size_t *out_len);
ml_status ml_record_unescaped_len(const uint8_t *src, size_t len, size_t *out_len);

/* Record: split a DECODED argument (joined parts, record escapes intact) at
 * each "|" into at most `cap` parts, validating every part's record
 * escapes. Spans index into `joined`; decode a part with
 * ml_record_unescape. n parts = 1 + number of "|" (an empty argument is one
 * empty part). *nparts receives the count; more than `cap` parts is
 * ML_E_SPACE. */
ml_status ml_record_split(const uint8_t *joined, size_t len, ml_span *parts, size_t cap,
                          size_t *nparts);
/* The inverse: record-escape each part and join with "|". The result is a
 * decoded argument; send it through the field layer (ml_build does). */
ml_status ml_record_join(uint8_t *dst, size_t cap, const ml_str *parts, size_t nparts,
                         size_t *out_len);

/* ------------------------------------------------------------------ */
/* Addresses (SPEC section 11)                                         */
/* ------------------------------------------------------------------ */

/* [bubble/]NODE[.actor]. bubble, actor: [a-z0-9][a-z0-9_-]*. node:
 * [A-Z][A-Z0-9_]*, at most 31. Whole address at most 63 bytes. Spans index
 * into the address; a part that is absent has len 0 (a present part is
 * never empty). */
typedef struct ml_address {
    ml_span bubble;
    ml_span node;
    ml_span actor;
} ml_address;

/* out may be NULL to validate only. ML_OK or ML_E_ADDRESS. */
ml_status ml_address_parse(const uint8_t *s, size_t len, ml_address *out);
/* True for exactly "ALL". */
bool ml_address_is_all(const uint8_t *s, size_t len);

/* Header grammar. */
bool ml_valid_id(const uint8_t *s, size_t len);   /* 1..8 of [0-9a-z]            */
bool ml_valid_verb(const uint8_t *s, size_t len); /* 1..15 of [A-Z]              */
bool ml_valid_noun(const uint8_t *s, size_t len); /* 1..63 of [A-Za-z0-9_.-]     */

/* ------------------------------------------------------------------ */
/* Frames (SPEC section 9)                                             */
/* ------------------------------------------------------------------ */

/* A parsed frame: views into the buffer that was parsed. Header spans are
 * the wire text (header fields never carry an escape: a '%' there is an
 * error). Argument spans are still field-escaped; decode with
 * ml_unescape. The buffer must outlive the views. */
typedef struct ml_frame {
    ml_span  id, from, to, verb, noun;
    ml_span  args[ML_MAX_ARGS];
    uint32_t argc;
    uint32_t len; /* bytes of the frame */
} ml_frame;

/* True when the bytes are well-formed UTF-8, strictly (RFC 3629): no overlong
 * form, no surrogate (U+D800..U+DFFF), nothing above U+10FFFF, no truncated or
 * stray continuation byte. NUL and the other controls are valid. Empty is
 * valid; NULL with a non-zero length is not. Escapes decode to ASCII only,
 * so a frame is valid exactly when its arguments are. */
bool ml_utf8_valid(const uint8_t *s, size_t len);

/* Parse and validate one v2 frame, without copying.
 *   max_frame  the limit in force: 0 means ML_MAX_FRAME; anything larger is
 *              clamped to ML_MAX_FRAME. Pass ML_MAX_FRAME_LEAF for a class 0
 *              receiver, or a node's declared REG limit.
 *   flags      0 or ML_F_LINE.
 * Checks, in order: length (ML_E_EMPTY, ML_E_TOO_LONG), version (frame must
 * start "2:", else ML_E_VERSION -- v1 is removed), six fields
 * (ML_E_SHORT), arg count (ML_E_ARGS), header grammar (ML_E_ID,
 * ML_E_ADDRESS, ML_E_VERB_SYNTAX, ML_E_NOUN_SYNTAX), every argument's
 * escapes (ML_E_ESCAPE), with ML_F_LINE the control bytes (ML_E_CTRL), and
 * last that every argument is valid UTF-8 (ML_E_UTF8; see ml_utf8_valid).
 * On failure *out is zeroed. A frame the core accepts will always unescape.
 * A trailing newline is NOT stripped: the transport does that. */
ml_status ml_parse(const uint8_t *buf, size_t len, size_t max_frame, uint32_t flags, ml_frame *out);

/* Well-known verbs, SPEC Appendix A, plus MORE and END (section 12). */
typedef enum ml_verb {
    ML_VB_OTHER = 0,
    ML_VB_PING,
    ML_VB_PONG,
    ML_VB_OK,
    ML_VB_ERR,
    ML_VB_GET,
    ML_VB_SET,
    ML_VB_DO,
    ML_VB_PUB,
    ML_VB_REG,
    ML_VB_FIRE,
    ML_VB_AUTH,
    ML_VB_NEW,
    ML_VB_STOP,
    ML_VB_MORE,
    ML_VB_END
} ml_verb;

ml_verb ml_verb_of(const uint8_t *buf, const ml_frame *f);
/* True when span s of buf equals the literal (lit, n). Span bounds are
 * checked against buflen. */
bool    ml_span_is(const uint8_t *buf, size_t buflen, ml_span s, const uint8_t *lit, size_t n);

/* A message to send: unescaped values. args may be NULL when argc is 0. */
typedef struct ml_msg {
    ml_str       id, from, to, verb, noun;
    const ml_str *args;
    uint32_t     argc;
} ml_msg;

/* Validate and encode a frame. max_frame and flags as for ml_parse; a frame
 * over the limit is ML_E_TOO_LONG, not truncated. *out_len receives the
 * length. Header fields are validated (never escaped); arguments are
 * escaped. A message that builds always parses back to the same values. */
ml_status ml_build(uint8_t *dst, size_t cap, size_t max_frame, uint32_t flags, const ml_msg *m,
                   size_t *out_len);

/* Wire size ml_build would produce, without writing (ML_OK or the same
 * errors as ml_build, except ML_E_SPACE). */
ml_status ml_build_size(size_t max_frame, uint32_t flags, const ml_msg *m, size_t *out_len);

/* ------------------------------------------------------------------ */
/* Streamed replies (SPEC section 12)                                  */
/* ------------------------------------------------------------------ */

/* A request gets one reply or a stream:
 *     2:<id>:<from>:<to>:MORE:<noun>:<seq>[:<arg>...]     seq 1..64, from 1,
 *     2:<id>:<from>:<to>:END:<noun>:<count>                 strictly consecutive
 * count = number of MORE frames (1..64). Same id, noun, from and to
 * throughout. ERR at any point ends the stream. At most ML_MAX_MORE parts. */

/* Why a stream is void. */
typedef enum ml_violation {
    ML_VI_NONE = 0,
    ML_VI_BAD_SEQ,         /* MORE without a seq, or a seq not a plain decimal  */
    ML_VI_SEQ_ZERO,        /* seq 0                                             */
    ML_VI_SEQ_CAP,         /* seq over 64: the cap is exceeded                  */
    ML_VI_GAP,             /* seq ahead of the next expected                    */
    ML_VI_DUPLICATE,       /* seq already seen / behind the next expected       */
    ML_VI_NOUN_CHANGED,    /* noun differs from the first part's                */
    ML_VI_COUNT_MISMATCH,  /* END's count is not the number of MORE seen        */
    ML_VI_BAD_END,         /* END with no count, a bad count, or extra args     */
    ML_VI_END_FIRST,       /* END before any MORE                               */
    ML_VI_AFTER_END,       /* a frame after END, ERR or a complete OK           */
    ML_VI_MIXED,           /* OK after MORE                                     */
    ML_VI_NOT_A_REPLY      /* a verb other than OK, ERR, MORE, END              */
} ml_violation;

typedef enum ml_stream_state {
    ML_ST_IDLE = 0,    /* nothing yet                         */
    ML_ST_PARTS = 1,   /* MORE seen, END awaited              */
    ML_ST_DONE = 2,    /* complete: a single OK, END, or ERR  */
    ML_ST_VOID = 3     /* a violation was reported            */
} ml_stream_state;

/* What one frame did to a stream. */
typedef enum ml_stream_event {
    ML_SE_VIOLATION = 0, /* the stream is void; see ml_stream.violation        */
    ML_SE_SINGLE,        /* an OK in IDLE: an ordinary one-frame answer         */
    ML_SE_PART,          /* a MORE accepted; part number in .seq                */
    ML_SE_END,           /* END accepted: stream complete, .seen parts          */
    ML_SE_ERROR          /* an ERR: the exchange ends with an error             */
} ml_stream_event;

/* Caller-owned reassembly state for ONE streamed reply. Zero it with
 * ml_stream_init. The first MORE pins the noun. */
typedef struct ml_stream {
    uint32_t state;     /* ml_stream_state                    */
    uint32_t violation; /* ml_violation, when state is VOID   */
    uint32_t seen;      /* MORE parts accepted                */
    uint32_t noun_len;
    uint8_t  noun[ML_MAX_NOUN + 1];
} ml_stream;

void ml_stream_init(ml_stream *s);
/* Feed the next frame of the reply (already parsed, from the right peer: the
 * stream does not look at from or to). On ML_OK *ev says what happened. A
 * violation is not a status error: it returns ML_OK with ML_SE_VIOLATION
 * so a caller cannot mistake it for a bad call. The first violation is kept:
 * every later frame is ML_SE_VIOLATION again and ml_stream.violation does not
 * change; a frame after a complete reply (ML_ST_DONE) is ML_VI_AFTER_END.
 * *seq receives the part
 * number for ML_SE_PART and the count for ML_SE_END (may be NULL). */
ml_status ml_stream_feed(ml_stream *s, const uint8_t *buf, const ml_frame *f,
                         ml_stream_event *ev, uint32_t *seq);

/* Sender side. Plans a reply of payload arguments as MORE...END frames, each
 * within max_frame, and emits them one at a time. Planning fails up front
 * (nothing is ever half-sent) when the payload would need more than
 * ML_MAX_MORE parts, when one argument cannot fit alone in a frame, or when
 * the payload is empty (an empty answer is a single OK). Whole arguments are
 * never split: the payload is already split into arguments. Each MORE
 * carries as many arguments as fit, at most 15 (the seq takes one slot).
 * The id, from, to, noun and args must outlive the stream. */
typedef struct ml_stream_out {
    ml_str       id, from, to, noun;
    const ml_str *args;
    uint32_t     argc;
    uint32_t     max_frame;
    uint32_t     next_arg; /* cursor into args                   */
    uint32_t     parts;    /* MORE frames planned in all         */
    uint32_t     emitted;  /* frames emitted, END included       */
} ml_stream_out;

ml_status ml_stream_out_init(ml_stream_out *o, size_t max_frame, ml_str id, ml_str from, ml_str to,
                             ml_str noun, const ml_str *args, size_t argc);
/* Writes the next frame: ML_OK with *out_len set, or ML_E_NOTFOUND when the
 * stream has been fully emitted (END was the last frame). ML_E_SPACE if cap
 * is too small, leaving the cursor where it was. */
ml_status ml_stream_out_next(ml_stream_out *o, uint8_t *dst, size_t cap, size_t *out_len);
/* MORE frames planned (END's count); frames left to emit. */
uint32_t  ml_stream_out_parts(const ml_stream_out *o);
bool      ml_stream_out_done(const ml_stream_out *o);

/* ------------------------------------------------------------------ */
/* Request table (SPEC section 12): many requests in flight            */
/* ------------------------------------------------------------------ */

/* A caller-owned array of slots. A slot is FREE, PENDING (a request awaiting
 * its answer), or a MARKER: LATE (the asker gave up or the stream was void)
 * or CLOSED (answered). A marker swallows every later frame with that id
 * from that peer -- for the whole of a multi-frame reply, and until it
 * expires: it is never spent by a frame (monolink SECURITY_REVIEW #4). Memory
 * is bounded by the slot count; markers are evicted oldest first when a new
 * request needs the room, a PENDING slot never is. A window of
 * ML_DEFAULT_WINDOW (16) slots is the default; markers share the array, so a
 * caller wanting 16 in flight and a memory of recent ids passes more.
 *
 * Time: `now` is uint64 ms, any monotonic clock. The table remembers the
 * greatest `now` it has been given and never goes back: a clock that steps
 * backwards is treated as standing still (timeouts neither fire early nor
 * stretch). Deadlines saturate at UINT64_MAX, which means "never".
 *
 * The peer is the address a request was sent to. A reply must come from the
 * same bubble and node (the actor is ignored: a reply from VERTEX answers a
 * request to VERTEX.mzh's panel session just as well). Requests to ALL are
 * refused: they expect no reply. */
typedef struct ml_slot {
    uint32_t state; /* 0 free, 1 pending, 2 late, 3 closed */
    uint32_t tag;   /* the caller's, returned with every match */
    uint8_t  id[ML_MAX_ID + 1];
    uint8_t  id_len;
    uint8_t  peer[ML_MAX_ADDRESS + 1]; /* bubble/NODE, actor dropped */
    uint8_t  peer_len;
    uint64_t deadline; /* pending: when it times out; marker: when it is forgotten */
    uint64_t timeout;  /* pending: ms, re-armed by each MORE */
    uint64_t born;     /* ordering for eviction and expiry */
    ml_stream stream;
} ml_slot;

typedef struct ml_reqtab {
    ml_slot  *slots;
    uint32_t  cap;
    uint32_t  self_len;
    uint8_t   self[ML_MAX_NODE + 1]; /* this node, or empty: do not check `to` */
    uint64_t  now;        /* greatest time seen */
    uint64_t  late_ms;
    uint64_t  linger_ms;
    uint64_t  evicted;    /* markers evicted to make room: a late reply may leak */
    uint64_t  voided;     /* streams voided                                      */
} ml_reqtab;

/* slots: cap zeroed-or-not ml_slot (init zeroes them). cap 1..2^24. self is
 * this node's name (NODE, no actor): a frame whose `to` names another node is
 * not ours. Empty self disables the check (a hub keeping one table per
 * connection routes by connection instead). */
ml_status ml_reqtab_init(ml_reqtab *t, ml_slot *slots, size_t cap, const uint8_t *self, size_t self_len);
/* Lifetimes; 0 keeps the default. Call right after init. */
void      ml_reqtab_set_lifetimes(ml_reqtab *t, uint64_t late_ms, uint64_t linger_ms);

/* A fresh id from 64 bits of caller entropy: 8 chars of [0-9a-z] written to
 * out[0..7] and out[8] = NUL. Starts at entropy mod 36^8 and steps to the
 * next value until it collides with no pending or remembered id, so it
 * never reuses one. (The modulo bias is below 2^-22: ignore it.) */
ml_status ml_reqtab_new_id(const ml_reqtab *t, uint64_t entropy, uint8_t out[ML_MAX_ID + 1]);

/* Register a request. ML_E_ID / ML_E_ADDRESS, ML_E_BADARG (timeout 0), ML_E_DUP (id
 * pending or remembered), ML_E_FULL (every slot is pending: the window is
 * full; the caller answers ERR:BUSY). *slot_out (may be NULL) receives the
 * slot index. */
ml_status ml_reqtab_open(ml_reqtab *t, const uint8_t *id, size_t id_len, const uint8_t *to,
                        size_t to_len, uint32_t tag, uint64_t now, uint64_t timeout_ms,
                        uint32_t *slot_out);
/* The same id sent again (SPEC: a retried request carries the same id):
 * re-arms the deadline and forgets any stream progress. Only a PENDING
 * request; ML_E_NOTFOUND otherwise (a request that timed out is retried
 * under a new id). */
ml_status ml_reqtab_retry(ml_reqtab *t, const uint8_t *id, size_t id_len, uint64_t now,
                         uint64_t timeout_ms);
/* The asker gives up (cancelled): PENDING becomes LATE. ML_E_NOTFOUND if not
 * pending. *tag_out may be NULL. */
ml_status ml_reqtab_cancel(ml_reqtab *t, const uint8_t *id, size_t id_len, uint64_t now);

typedef enum ml_match_kind {
    ML_M_NONE = 0,     /* not a reply to anything here: unknown id, or not to this node.
                          Caller policy; a hub or node SHOULD drop an unasked reply. */
    ML_M_STRAY,        /* id known, but from another peer: not consumed, not suppressed;
                          drop it. */
    ML_M_SUPPRESS,     /* belongs to a request given up on or already answered: swallow */
    ML_M_PROGRESS,     /* a MORE accepted; timeout re-armed; wait for more            */
    ML_M_DONE,         /* the answer is complete (see .event)                         */
    ML_M_VOID          /* the stream broke its rules; asker gets an error; the rest of
                          the stream will be suppressed (see .violation)              */
} ml_match_kind;

typedef struct ml_match {
    uint32_t kind;      /* ml_match_kind                                              */
    uint32_t event;     /* ml_stream_event, for PROGRESS / DONE                       */
    uint32_t violation; /* ml_violation, for VOID                                     */
    uint32_t seq;       /* part number (PROGRESS) or count (END)                      */
    uint32_t slot;      /* the slot, for PROGRESS / DONE / VOID                       */
    uint32_t tag;       /* the caller's tag from open                                 */
} ml_match;

/* Route one parsed frame. Only OK, ERR, MORE and END are replies; any other
 * verb is ML_M_NONE (it is not for the table). ML_OK on every outcome; the
 * match says which. After DONE the slot is a CLOSED marker; after VOID, a
 * LATE one. */
ml_status ml_reqtab_feed(ml_reqtab *t, const uint8_t *buf, const ml_frame *f, uint64_t now,
                        ml_match *m);

typedef struct ml_expired {
    uint32_t tag;
    uint8_t  id[ML_MAX_ID + 1];
    uint8_t  id_len;
} ml_expired;

/* Requests whose deadline has passed, oldest deadline first (ties by slot
 * index); each becomes a LATE marker. Markers past their lifetime are freed.
 * At most `cap` are reported per call; the rest stay pending for the next. */
ml_status ml_reqtab_expire(ml_reqtab *t, uint64_t now, ml_expired *out, size_t cap, size_t *n);
/* The earliest deadline of any PENDING request, or UINT64_MAX when none:
 * when to call ml_reqtab_expire next. */
uint64_t  ml_reqtab_next_deadline(const ml_reqtab *t);
/* Counts: pending, markers. */
void      ml_reqtab_counts(const ml_reqtab *t, uint32_t *pending, uint32_t *markers);

/* ------------------------------------------------------------------ */
/* Integers                                                            */
/* ------------------------------------------------------------------ */

/* Exactly Go's strconv.ParseInt(s, 10, 64): an optional sign, then one or
 * more digits (leading zeros allowed, no underscores or spaces), within
 * int64. ML_OK or ML_E_NUMBER. */
ml_status ml_parse_i64(const uint8_t *s, size_t len, int64_t *out);
/* Decimal text of v into out (at least ML_I64_CHARS bytes); returns the
 * length. */
#define ML_I64_CHARS 20u
size_t    ml_format_i64(int64_t v, uint8_t *out);

/* ------------------------------------------------------------------ */
/* Types (SPEC section 19) and registration (section 20)               */
/* ------------------------------------------------------------------ */

typedef enum ml_kind {
    ML_K_NONE = 0, /* an action that takes no argument */
    ML_K_BOOL,     /* ON | OFF, either case on read, ON/OFF on write      */
    ML_K_INT,      /* decimal, within [min,max]                           */
    ML_K_STR,      /* text, no control byte, at most max_len              */
    ML_K_ENUM,     /* one of the values, ASCII case-insensitively         */
    ML_K_TIME,     /* RFC 3339, strict profile: see below                 */
    ML_K_DUR,      /* Go duration, "3h12m"                                */
    ML_K_BLOB      /* sha256.<64 lower-case hex>                          */
} ml_kind;

typedef struct ml_type {
    uint32_t kind;    /* ml_kind                                            */
    uint32_t max_len; /* str: at most this many bytes; 0 = as long as the frame carries */
    int64_t  min;     /* int                                                */
    int64_t  max;     /* int                                                */
    ml_str   values;  /* enum: the record "a|b|c" of a DECODED REG argument,
                         borrowed; every part non-empty                    */
} ml_type;

/* Decode REG's kind and params (both already field-unescaped). int params
 * are "min|max" (min <= max); enum params are "a|b|..."; str params are
 * empty or a non-negative decimal; every other kind takes empty params.
 * ML_E_PARAMS on anything else, ML_E_NUMBER is folded into it. `values` of
 * an enum type borrows params. */
ml_status ml_type_parse(const uint8_t *kind, size_t klen, const uint8_t *params, size_t plen,
                        ml_type *out);

/* Validate a DECODED value against a type and write its canonical form.
 * ML_E_TYPE if it does not fit, ML_E_SPACE if cap is too small; cap of
 * vlen + 32 always suffices. The canonical forms:
 *   none  the empty string only.
 *   bool  "ON" or "OFF".
 *   int   re-formatted decimal ("+007" -> "7").
 *   str   unchanged; refuses any byte < 0x20 or 0x7F (a terminal escape).
 *   enum  the declared spelling of the matching value.
 *   time  YYYY-MM-DDTHH:MM:SS then "Z" or +HH:MM/-HH:MM. Fractional seconds
 *         are accepted and DROPPED. An offset of zero, either sign, is "Z".
 *         Strict profile: 4-digit year, 2-digit fields, T upper case, Z upper
 *         case, hour 00-23, minute/second 00-59, offset hh 00-23 mm 00-59, a
 *         day that exists in that month (leap years counted).
 *   dur   Go's ParseDuration grammar, written as Duration.String() does
 *         ("90m" -> "1h30m0s", "0" -> "0s"). Overflow of int64 ns is refused.
 *   blob  unchanged: "sha256." and 64 lower-case hex digits. */
ml_status ml_type_check(const ml_type *t, const uint8_t *v, size_t vlen, uint8_t *out, size_t cap,
                        size_t *out_len);

typedef enum ml_reg_kind {
    ML_REG_NODE = 1,
    ML_REG_PROP = 2,
    ML_REG_ACT = 3
} ml_reg_kind;

/* A parsed REG line. Spans index into the scratch buffer given to
 * ml_reg_parse (decoded text); `type.values` also points into it. */
typedef struct ml_reg {
    uint32_t reg;       /* ml_reg_kind                                   */
    uint32_t class_id;  /* NODE: 0..3                                    */
    uint32_t max_frame; /* NODE: ML_MIN_FRAME_DECL..4096 (leaf: ..512)   */
    uint32_t writable;  /* PROP: access has w                            */
    uint32_t confirm;   /* PROP: access has c                            */
    ml_span  product;   /* NODE                                          */
    ml_span  version;   /* NODE                                          */
    ml_span  name;      /* PROP, ACT                                     */
    ml_span  desc;      /* PROP, ACT                                     */
    ml_type  type;      /* PROP, ACT                                     */
} ml_reg;

/* Validate a REG frame (SPEC section 20):
 *   REG:NODE:<class>:<product>:<version>:<max frame>       4 args
 *   REG:PROP:<name>:<kind>:<params>:<access>:<desc>        5 args
 *   REG:ACT:<name>:<kind>:<params>:<desc>                  4 args
 * Arity is fixed: ML_ARGC for the wrong count; ML_NOUN for a noun that is
 * not NODE, PROP or ACT, or a verb that is not REG (ML_VERB); ML_ARG for a
 * value outside its grammar. product: [a-z0-9][a-z0-9_.-]* up to 31; version:
 * 1..32 printable bytes (no control byte); name: the noun grammar; PROP kind
 * is never none; access is r, rw, rc or rwc. `scratch` receives each
 * argument decoded (field layer), each followed by a NUL, and always
 * suffices at frame length + 16 bytes. The input is never modified. */
ml_status ml_reg_parse(const uint8_t *buf, const ml_frame *f, uint8_t *scratch, size_t scratch_cap,
                       ml_reg *out);

#ifdef __cplusplus
}
#endif

#endif /* MONOLINK_H */
