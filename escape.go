package monolink

/*
#include "bridge.h"
*/
import "C"

// Fields escape % and :; record parts escape % and | before field escaping.
// Both layers are the core's (SPEC section 10).

// Escape encodes s as a field.
func Escape(s string) string {
	need := C.ml_escape_len(sptr(s), C.size_t(len(s)))
	out := make([]byte, uint64(need)+1)
	var n C.size_t
	if st := C.ml_escape(bptr(out), C.size_t(len(out)), sptr(s), C.size_t(len(s)), &n); st != C.ML_OK {
		return "" // unreachable: the buffer is sized by the core
	}
	return string(out[:n])
}

// Unescape decodes a field. Only %25 and %3A are known, in either case of hex;
// anything else after a "%" is ErrEscape.
func Unescape(s string) (string, error) {
	out := make([]byte, len(s)+1)
	var n C.size_t
	if st := C.ml_unescape(bptr(out), C.size_t(len(out)), sptr(s), C.size_t(len(s)), &n); st != C.ML_OK {
		return "", coreErr(ErrEscape, st, "")
	}
	return string(out[:n]), nil
}

// Record escapes and joins parts; apply field escaping when sending (a Message
// does). An empty list is an empty record.
func Record(parts ...string) string {
	if len(parts) == 0 {
		return ""
	}
	total := 0
	for _, p := range parts {
		total += len(p)
	}
	pack := make([]byte, 0, total)
	lens := make([]C.uint32_t, len(parts))
	for i, p := range parts {
		pack = append(pack, p...)
		lens[i] = C.uint32_t(len(p))
	}
	out := make([]byte, 3*total+len(parts)+1) // every byte escapes to three at worst
	var n C.size_t
	if st := C.mlgo_record_join(bptr(out), C.size_t(len(out)), bptr(pack), &lens[0], C.uint32_t(len(parts)), &n); st != C.ML_OK {
		return "" // unreachable: the buffer is sized for the worst case
	}
	return string(out[:n])
}

// SplitRecord is the inverse of Record. It takes a decoded argument.
func SplitRecord(arg string) ([]string, error) {
	spans := make([]C.ml_span, len(arg)+1) // at most one part per byte, and one more
	out := make([]byte, len(arg)+1)
	var n C.size_t
	if st := C.mlgo_record_split(sptr(arg), C.size_t(len(arg)), bptr(out), C.size_t(len(out)),
		&spans[0], C.size_t(len(spans)), &n); st != C.ML_OK {
		return nil, coreErr(ErrEscape, st, "")
	}
	text := string(out)
	parts := make([]string, n)
	for i := range parts {
		parts[i] = text[spans[i].off : spans[i].off+spans[i].len]
	}
	return parts, nil
}
