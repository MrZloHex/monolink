package monolink

/*
#cgo CFLAGS: -std=gnu11 -O2 -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fstack-clash-protection -fno-strict-aliasing -Wall
#include <stdlib.h>
#include "bridge.h"
*/
import "C"

import (
	"errors"
	"unsafe"
)

// Hardening: the #cgo flags above are those cgo allows in a source file. What it
// does not (-fcf-protection=full, amd64) a release adds through CGO_CFLAGS, as
// deploy/build.sh does, together with the static link.
//
// The wire is implemented once, in C (c/monolink.h), and this package stands
// on it: every parse, build, escape, address, type and request-table decision
// below is the core's. The Go here is I/O, goroutines and glue.
//
// Memory. cgo allows Go memory to be passed to C for the length of one call if
// it holds no Go pointers, and forbids C keeping any. So: Go passes flat byte
// buffers and plain structs (bridge.h builds the core's pointer views on the C
// stack); outputs are Go slices sized before the call; and the one structure
// C keeps between calls, the request table, lives in C memory (reqtab.go).

func bptr(b []byte) *C.uint8_t {
	if len(b) == 0 {
		return nil
	}
	return (*C.uint8_t)(unsafe.Pointer(&b[0]))
}

// sptr views a string's bytes for a call that only reads them.
func sptr(s string) *C.uint8_t {
	if s == "" {
		return nil
	}
	return (*C.uint8_t)(unsafe.Pointer(unsafe.StringData(s)))
}

func statusName(st C.ml_status) string { return C.GoString(C.ml_status_name(st)) }

// CoreError is a refusal by the C core. It unwraps to the sentinel of the
// operation (ErrFrame, ErrEscape, ErrAddress, ErrValue, ErrStream), and
// Status names what the core found ("E_ESCAPE"): that is stable and the
// conformance table's vocabulary. It never carries the data it refused.
type CoreError struct {
	Status string
	Detail string
	base   error
}

func (e *CoreError) Error() string {
	s := e.base.Error()
	if e.Detail != "" {
		s += ": " + e.Detail
	}
	return s + " (" + e.Status + ")"
}

func (e *CoreError) Unwrap() error { return e.base }

func coreErr(base error, st C.ml_status, detail string) error {
	return &CoreError{Status: statusName(st), Detail: detail, base: base}
}

func localErr(base error, status, detail string) error {
	return &CoreError{Status: status, Detail: detail, base: base}
}

// StatusOf is the core's status name behind err ("E_TOO_LONG"), or "".
func StatusOf(err error) string {
	var ce *CoreError
	if errors.As(err, &ce) {
		return ce.Status
	}
	return ""
}

// Sentinels.
var (
	// ErrFrame reports a frame outside the grammar.
	ErrFrame = errors.New("monolink: bad frame")
	// ErrEscape reports a "%" that does not begin a known escape.
	ErrEscape = errors.New("monolink: bad escape")
	// ErrAddress reports an address outside the grammar.
	ErrAddress = errors.New("monolink: bad address")
	// ErrValue reports a value that does not fit its type.
	ErrValue = errors.New("monolink: value does not fit its type")
	// ErrV1Removed is returned for anything that asks for the v1 dialect.
	ErrV1Removed = errors.New("monolink: the v1 dialect is removed; frames are v2 (SPEC section 9)")
)

// coreLimits reads the limits the core was compiled with.
func coreLimits() map[string]uint32 {
	var l C.mlgo_limits
	C.mlgo_get_limits(&l)
	return map[string]uint32{
		"max_frame": uint32(l.max_frame), "max_frame_leaf": uint32(l.max_frame_leaf),
		"min_frame_decl": uint32(l.min_frame_decl), "max_args": uint32(l.max_args),
		"max_address": uint32(l.max_address), "max_node": uint32(l.max_node),
		"max_id": uint32(l.max_id), "max_verb": uint32(l.max_verb),
		"max_noun": uint32(l.max_noun), "max_more": uint32(l.max_more),
		"default_window": uint32(l.default_window),
	}
}

func frameLimit(n int) int {
	if n <= 0 || n > MaxFrame {
		return MaxFrame
	}
	return n
}

func flagsOf(line bool) C.uint32_t {
	if line {
		return C.ML_F_LINE
	}
	return 0
}

// ParseOptions are the knobs of ParseWith and MarshalWith.
type ParseOptions struct {
	// MaxFrame is the frame limit in force: 0 means MaxFrame; MaxFrameLeaf for
	// a class 0 receiver, or a node's declared REG limit.
	MaxFrame int
	// Line is set where the transport is line framed (USART): CR, LF and NUL
	// anywhere in a frame are refused.
	Line bool
}

// decodeBytes parses one frame and decodes every field. buf is only read.
func decodeBytes(buf []byte, o ParseOptions) (Message, error) {
	outCap := len(buf) + 1
	if outCap > MaxFrame+1 {
		outCap = MaxFrame + 1 // a longer frame is refused before anything is written
	}
	out := make([]byte, outCap)
	var m C.mlgo_msg
	st := C.mlgo_decode(bptr(buf), C.size_t(len(buf)), C.size_t(frameLimit(o.MaxFrame)), flagsOf(o.Line),
		bptr(out), C.size_t(len(out)), &m)
	if st != C.ML_OK {
		return Message{}, coreErr(ErrFrame, st, "")
	}
	text := string(out[:m.decoded])
	span := func(s C.ml_span) string { return text[s.off : s.off+s.len] }
	msg := Message{
		Version: V2,
		ID:      span(m.id),
		From:    span(m.from),
		To:      span(m.to),
		Verb:    span(m.verb),
		Noun:    span(m.noun),
		Raw:     string(buf),
	}
	if m.argc > 0 {
		msg.Args = make([]string, m.argc)
		for i := range msg.Args {
			msg.Args[i] = span(m.args[i])
		}
	}
	return msg, nil
}

// encode builds the wire of m. Where a frame must be refused before the core
// is called -- too many arguments, or text that cannot fit however it is
// escaped -- the status is the one the core would give, and the same.
func encode(m Message, o ParseOptions) (string, error) {
	if m.Version != 0 && m.Version != V2 {
		return "", localErr(ErrV1Removed, "E_VERSION", "")
	}
	limit := frameLimit(o.MaxFrame)
	if len(m.Args) > MaxArgs {
		return "", localErr(ErrFrame, "E_ARGS", "")
	}
	total := len(m.ID) + len(m.From) + len(m.To) + len(m.Verb) + len(m.Noun)
	for _, a := range m.Args {
		total += len(a)
	}
	if total > limit {
		return "", localErr(ErrFrame, "E_TOO_LONG", "")
	}
	pack := make([]byte, 0, total)
	lens := make([]C.uint32_t, 0, 5+len(m.Args))
	add := func(s string) {
		pack = append(pack, s...)
		lens = append(lens, C.uint32_t(len(s)))
	}
	add(m.ID)
	add(m.From)
	add(m.To)
	add(m.Verb)
	add(m.Noun)
	for _, a := range m.Args {
		add(a)
	}
	dst := make([]byte, limit+1)
	var n C.size_t
	st := C.mlgo_build(bptr(dst), C.size_t(len(dst)), C.size_t(limit), flagsOf(o.Line),
		bptr(pack), &lens[0], C.uint32_t(len(m.Args)), &n)
	if st != C.ML_OK {
		return "", coreErr(ErrFrame, st, "")
	}
	return string(dst[:n]), nil
}
