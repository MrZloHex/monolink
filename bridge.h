/*
 * bridge.h -- the Go binding's thin layer over the C core (c/monolink.h).
 *
 * cgo forbids handing C a Go structure that holds Go pointers, and the core's
 * messages are views (pointer, length). So Go passes FLAT data -- one byte
 * buffer and an array of lengths, neither holding a pointer -- and these
 * functions build the views on the C stack for the length of one call. Nothing
 * here keeps a pointer it was given. The only thing C owns across calls is
 * the request table, which lives in C memory (mlgo_tab_new) and is freed by
 * mlgo_tab_free.
 */
#ifndef MLGO_BRIDGE_H
#define MLGO_BRIDGE_H

#include "c/monolink.h"

/* mlgo_decode: parse one frame and unescape every field into `out` (cap must be
 * at least len + 1). The spans index `out`. */
typedef struct mlgo_msg {
    uint32_t argc;
    uint32_t decoded;
    ml_span  id, from, to, verb, noun;
    ml_span  args[ML_MAX_ARGS];
} mlgo_msg;

ml_status mlgo_decode(const uint8_t *buf, size_t len, size_t max_frame, uint32_t flags,
                      uint8_t *out, size_t out_cap, mlgo_msg *m);

/* mlgo_build: `pack` holds id, from, to, verb, noun and the arguments end to end;
 * lens[0..4] are the five header lengths, lens[5..] the arguments'. */
ml_status mlgo_build(uint8_t *dst, size_t cap, size_t max_frame, uint32_t flags,
                     const uint8_t *pack, const uint32_t *lens, uint32_t argc, size_t *out_len);

/* mlgo_stream_plan: every MORE...END frame of a reply, back to back in `out`,
 * their lengths in flens (at most ML_MAX_MORE + 1). pack = id, from, to, noun,
 * then the payload arguments; lens likewise (4 + argc). Nothing is written
 * unless the whole plan fits. */
#define MLGO_MAX_PAYLOAD_ARGS (ML_MAX_MORE * (ML_MAX_ARGS - 1u))
ml_status mlgo_stream_plan(size_t max_frame, const uint8_t *pack, const uint32_t *lens, uint32_t argc,
                           uint8_t *out, size_t out_cap, uint32_t *flens, uint32_t *nframes);

/* record layer over a pack of parts */
ml_status mlgo_record_join(uint8_t *dst, size_t cap, const uint8_t *pack, const uint32_t *lens,
                           uint32_t n, size_t *out_len);
/* split a decoded argument and decode each part into `out` (cap >= len + 1);
 * spans index `out`. */
ml_status mlgo_record_split(const uint8_t *joined, size_t len, uint8_t *out, size_t out_cap,
                            ml_span *parts, size_t cap, size_t *nparts);

ml_status mlgo_type_check(uint32_t kind, uint32_t max_len, int64_t min, int64_t max,
                          const uint8_t *values, size_t vlen, const uint8_t *v, size_t n,
                          uint8_t *out, size_t cap, size_t *out_len);
ml_status mlgo_type_parse(const uint8_t *kind, size_t klen, const uint8_t *params, size_t plen,
                          uint32_t *kind_out, uint32_t *max_len, int64_t *min, int64_t *max);

/* A parsed REG frame with nothing but numbers and spans (into `scratch`, the
 * decoded text), so Go may hold it. kind and values describe PROP and ACT. */
typedef struct mlgo_reg {
    uint32_t reg, class_id, max_frame, writable, confirm, kind, max_len;
    int64_t  min, max;
    ml_span  product, version, name, desc, values;
} mlgo_reg;
ml_status mlgo_reg_parse(const uint8_t *buf, size_t len, uint8_t *scratch, size_t scratch_cap,
                         mlgo_reg *out);

/* One streamed reply's state, in Go memory (it holds no pointer): feed one
 * frame. ev and seq as ml_stream_feed; the violation stays in s->violation. */
ml_status mlgo_stream_feed(ml_stream *s, const uint8_t *buf, size_t len, uint32_t *ev, uint32_t *seq);

/* The limits, as compiled, so a test can compare Go's constants. */
typedef struct mlgo_limits {
    uint32_t max_frame, max_frame_leaf, min_frame_decl, max_args, max_address, max_node, max_id,
             max_verb, max_noun, max_more, default_window;
} mlgo_limits;
void mlgo_get_limits(mlgo_limits *l);

/* ---- the request table, in C memory ---- */
typedef struct mlgo_tab mlgo_tab;
mlgo_tab *mlgo_tab_new(const uint8_t *self, size_t self_len, uint32_t cap, ml_status *st);
void      mlgo_tab_free(mlgo_tab *t);
ml_status mlgo_tab_new_id(const mlgo_tab *t, uint64_t entropy, uint8_t out[ML_MAX_ID + 1]);
ml_status mlgo_tab_open(mlgo_tab *t, const uint8_t *id, size_t id_len, const uint8_t *to, size_t to_len,
                        uint32_t tag, uint64_t now, uint64_t timeout_ms);
ml_status mlgo_tab_cancel(mlgo_tab *t, const uint8_t *id, size_t id_len, uint64_t now);
/* re-arm a PENDING request under the same id and forget its stream progress */
ml_status mlgo_tab_retry(mlgo_tab *t, const uint8_t *id, size_t id_len, uint64_t now, uint64_t timeout_ms);
/* free the marker (LATE or CLOSED) left under id, if any: for a table that keeps no memory of
 * finished requests (Tracker); a PENDING slot is never touched */
void      mlgo_tab_forget(mlgo_tab *t, const uint8_t *id, size_t id_len);
/* parse (at the hub's full limit) and route one frame */
ml_status mlgo_tab_feed(mlgo_tab *t, const uint8_t *buf, size_t len, uint64_t now, ml_match *m);
ml_status mlgo_tab_expire(mlgo_tab *t, uint64_t now, ml_expired *out, size_t cap, size_t *n);
uint64_t  mlgo_tab_next_deadline(const mlgo_tab *t);
void      mlgo_tab_counts(const mlgo_tab *t, uint32_t *pending, uint32_t *markers, uint64_t *evicted,
                          uint64_t *voided);

#endif
