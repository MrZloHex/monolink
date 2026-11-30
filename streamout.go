package monolink

/*
#include "bridge.h"
*/
import "C"

import "errors"

// ErrTooBig is the answer to a reply that cannot be sent even as a stream:
// it needs more than MaxMore parts, or holds one argument that cannot fit a
// frame alone. Nothing of it was sent; the answerer replies ERR:MEM
// (SPEC section 12).
var ErrTooBig = errors.New("monolink: answer does not fit a stream")

// planStream returns every frame of an answer sent as MORE...END, planned by
// the core before any is sent: the plan fails as a whole or not at all.
func planStream(maxFrame int, id, from, to, noun string, args []string) ([]string, error) {
	limit := frameLimit(maxFrame)
	if len(args) == 0 {
		return nil, localErr(ErrFrame, "E_ARGC", "an empty answer is a single OK")
	}
	if len(args) > C.MLGO_MAX_PAYLOAD_ARGS {
		return nil, localErr(ErrTooBig, "E_TOO_LONG", "")
	}
	total := len(id) + len(from) + len(to) + len(noun)
	for _, a := range args {
		total += len(a)
	}
	if total > (MaxMore+1)*limit {
		return nil, localErr(ErrTooBig, "E_TOO_LONG", "")
	}
	pack := make([]byte, 0, total)
	lens := make([]C.uint32_t, 0, 4+len(args))
	add := func(s string) {
		pack = append(pack, s...)
		lens = append(lens, C.uint32_t(len(s)))
	}
	add(id)
	add(from)
	add(to)
	add(noun)
	for _, a := range args {
		add(a)
	}
	// every argument escapes to three bytes at worst; every frame adds a header
	outCap := 3*total + (MaxMore+1)*(MaxFrameHeader+16)
	if outCap > (MaxMore+1)*limit {
		outCap = (MaxMore + 1) * limit
	}
	out := make([]byte, outCap+1)
	var flens [MaxMore + 1]C.uint32_t
	var n C.uint32_t
	st := C.mlgo_stream_plan(C.size_t(limit), bptr(pack), &lens[0], C.uint32_t(len(args)),
		bptr(out), C.size_t(len(out)), &flens[0], &n)
	switch st {
	case C.ML_OK:
	case C.ML_E_TOO_LONG, C.ML_MEM:
		return nil, coreErr(ErrTooBig, st, "")
	default:
		// nothing the plan could fail on is the asker's to fix: the answer
		// cannot be sent, so callers answer ERR:MEM and never stay silent
		return nil, coreErr(ErrTooBig, st, "")
	}
	frames := make([]string, n)
	off := 0
	for i := range frames {
		frames[i] = string(out[off : off+int(flens[i])])
		off += int(flens[i])
	}
	return frames, nil
}

// MaxFrameHeader bounds the six header fields of a frame, separators included:
// "2:" + id + from + to + verb + noun + the seq.
const MaxFrameHeader = 2 + (MaxID + 1) + (MaxAddress + 1) + (MaxAddress + 1) + (MaxVerb + 1) + (MaxNoun + 1) + 3
