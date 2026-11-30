package monolink

/*
#include "bridge.h"
*/
import "C"

import (
	"strconv"
	"strings"
)

// Type describes a property or action argument (SPEC section 19). Validity is
// the core's (ml_type_check): this struct is only how a node declares one.
type Type struct {
	Kind   string   // one of the Kind* constants
	Min    int64    // int
	Max    int64    // int
	MaxLen int      // str; 0 means as long as the frame carries
	Values []string // enum
}

// Kinds, as they appear in REG.
const (
	KindNone = "none" // an action that takes no argument
	KindBool = "bool" // ON | OFF
	KindInt  = "int"
	KindStr  = "str"
	KindEnum = "enum"
	KindTime = "time" // RFC 3339, strict profile
	KindDur  = "dur"  // Go duration, 3h12m
	KindBlob = "blob" // sha256.<64 hex>, an object in reservoir
)

func None() Type                 { return Type{Kind: KindNone} }
func Bool() Type                 { return Type{Kind: KindBool} }
func Int(min, max int64) Type    { return Type{Kind: KindInt, Min: min, Max: max} }
func Str(maxLen int) Type        { return Type{Kind: KindStr, MaxLen: maxLen} }
func Enum(values ...string) Type { return Type{Kind: KindEnum, Values: values} }
func Time() Type                 { return Type{Kind: KindTime} }
func Dur() Type                  { return Type{Kind: KindDur} }
func Blob() Type                 { return Type{Kind: KindBlob} }

var kindNumber = map[string]C.uint32_t{
	KindNone: C.ML_K_NONE, KindBool: C.ML_K_BOOL, KindInt: C.ML_K_INT, KindStr: C.ML_K_STR,
	KindEnum: C.ML_K_ENUM, KindTime: C.ML_K_TIME, KindDur: C.ML_K_DUR, KindBlob: C.ML_K_BLOB,
}

var kindName = func() map[C.uint32_t]string {
	m := map[C.uint32_t]string{}
	for k, v := range kindNumber {
		m[v] = k
	}
	return m
}()

// Params encodes the type parameters for REG.
func (t Type) Params() string {
	switch t.Kind {
	case KindInt:
		return Record(strconv.FormatInt(t.Min, 10), strconv.FormatInt(t.Max, 10))
	case KindEnum:
		return Record(t.Values...)
	case KindStr:
		if t.MaxLen > 0 {
			return strconv.Itoa(t.MaxLen)
		}
	}
	return ""
}

// ParseType decodes a REG type and its parameters by the core's grammar.
func ParseType(kind, params string) (Type, error) {
	var k, maxLen C.uint32_t
	var lo, hi C.int64_t
	if st := C.mlgo_type_parse(sptr(kind), C.size_t(len(kind)), sptr(params), C.size_t(len(params)),
		&k, &maxLen, &lo, &hi); st != C.ML_OK {
		return Type{}, coreErr(ErrValue, st, "type "+quote(kind))
	}
	t := Type{Kind: kindName[k]}
	switch k {
	case C.ML_K_INT:
		t.Min, t.Max = int64(lo), int64(hi)
	case C.ML_K_STR:
		t.MaxLen = int(maxLen)
	case C.ML_K_ENUM:
		vals, err := SplitRecord(params)
		if err != nil {
			return Type{}, err
		}
		t.Values = vals
	}
	return t, nil
}

// quote makes a short, printable form of a kind name for an error text.
func quote(s string) string {
	if len(s) > 16 {
		s = s[:16]
	}
	return strconv.QuoteToASCII(s)
}

// describe says what a type accepts, without any value: an error for a
// person may be logged or sent back, and a value may be a secret.
func (t Type) describe() string {
	switch t.Kind {
	case KindInt:
		return "an int in " + strconv.FormatInt(t.Min, 10) + ".." + strconv.FormatInt(t.Max, 10)
	case KindStr:
		if t.MaxLen > 0 {
			return "text of at most " + strconv.Itoa(t.MaxLen) + " bytes without control characters"
		}
		return "text without control characters"
	case KindEnum:
		return "one of " + strings.Join(t.Values, ", ")
	case KindNone:
		return "empty"
	}
	return "a " + t.Kind
}

// Check validates a value against the type and returns its canonical form
// (core: ml_type_check). The error names what the type accepts, never the value.
func (t Type) Check(v string) (string, error) {
	k, ok := kindNumber[t.Kind]
	if !ok {
		return "", localErr(ErrValue, "E_PARAMS", "unknown kind "+quote(t.Kind))
	}
	var values string
	if k == C.ML_K_ENUM {
		values = Record(t.Values...)
	}
	maxLen := C.uint32_t(0)
	if t.MaxLen > 0 {
		maxLen = C.uint32_t(t.MaxLen)
	}
	out := make([]byte, len(v)+32) // the core's documented sufficient size
	var n C.size_t
	st := C.mlgo_type_check(k, maxLen, C.int64_t(t.Min), C.int64_t(t.Max),
		sptr(values), C.size_t(len(values)), sptr(v), C.size_t(len(v)),
		bptr(out), C.size_t(len(out)), &n)
	if st != C.ML_OK {
		return "", coreErr(ErrValue, st, "not "+t.describe())
	}
	return string(out[:n]), nil
}

// IsBlob validates sha256.<64 lower-case hex>.
func IsBlob(s string) bool {
	_, err := Blob().Check(s)
	return err == nil
}
