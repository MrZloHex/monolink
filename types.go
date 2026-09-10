package monolink

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
	"time"
)

// Type is the type of a property or action argument. SPEC.txt §19.
//
// A type is a contract with the panels: they render controls from it — a
// slider for an int with a range, a switch for a bool, a picker for an
// enum — rather than from a list someone typed.
type Type struct {
	Kind   string   // one of the Kind* constants
	Min    int64    // int
	Max    int64    // int
	MaxLen int      // str; 0 means up to MaxField
	Values []string // enum
}

// Kinds, as they appear in REG.
const (
	KindNone = "none" // an action that takes no argument
	KindBool = "bool" // ON | OFF
	KindInt  = "int"
	KindStr  = "str"
	KindEnum = "enum"
	KindTime = "time" // RFC 3339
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

// ErrValue reports a value that does not fit its type.
var ErrValue = errors.New("monolink: value does not fit its type")

// Params is the type's REG parameter field: an int's range, an enum's
// values, a str's length. Empty for the rest.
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

// ParseType rebuilds a Type from the kind and params fields of a REG — what
// a panel does to render a control.
func ParseType(kind, params string) (Type, error) {
	switch kind {
	case KindNone, KindBool, KindTime, KindDur, KindBlob:
		return Type{Kind: kind}, nil
	case KindInt:
		p, err := SplitRecord(params)
		if err != nil || len(p) != 2 {
			return Type{}, fmt.Errorf("%w: int range %q", ErrValue, params)
		}
		lo, e1 := strconv.ParseInt(p[0], 10, 64)
		hi, e2 := strconv.ParseInt(p[1], 10, 64)
		if e1 != nil || e2 != nil || lo > hi {
			return Type{}, fmt.Errorf("%w: int range %q", ErrValue, params)
		}
		return Int(lo, hi), nil
	case KindEnum:
		p, err := SplitRecord(params)
		if err != nil || len(p) == 0 {
			return Type{}, fmt.Errorf("%w: enum %q", ErrValue, params)
		}
		return Enum(p...), nil
	case KindStr:
		if params == "" {
			return Str(0), nil
		}
		n, err := strconv.Atoi(params)
		if err != nil || n < 0 {
			return Type{}, fmt.Errorf("%w: str length %q", ErrValue, params)
		}
		return Str(n), nil
	}
	return Type{}, fmt.Errorf("%w: unknown kind %q", ErrValue, kind)
}

// Check validates a value and returns its canonical form: "on" becomes
// "ON", "007" becomes "7", a duration is normalised. Nodes store and
// publish the canonical form, so panels never see two spellings of one
// value.
func (t Type) Check(v string) (string, error) {
	bad := func() (string, error) { return "", fmt.Errorf("%w: %q is not %s", ErrValue, v, t.Kind) }
	switch t.Kind {
	case KindNone:
		if v != "" {
			return bad()
		}
		return "", nil
	case KindBool:
		switch strings.ToUpper(v) {
		case "ON":
			return "ON", nil
		case "OFF":
			return "OFF", nil
		}
		return bad()
	case KindInt:
		n, err := strconv.ParseInt(v, 10, 64)
		if err != nil || n < t.Min || n > t.Max {
			return "", fmt.Errorf("%w: %q is not an int in %d..%d", ErrValue, v, t.Min, t.Max)
		}
		return strconv.FormatInt(n, 10), nil
	case KindStr:
		max := t.MaxLen
		if max <= 0 {
			max = MaxField
		}
		if len(v) > max {
			return "", fmt.Errorf("%w: %d bytes, at most %d", ErrValue, len(v), max)
		}
		return v, nil
	case KindEnum:
		for _, e := range t.Values {
			if strings.EqualFold(e, v) {
				return e, nil
			}
		}
		return "", fmt.Errorf("%w: %q is not one of %v", ErrValue, v, t.Values)
	case KindTime:
		ts, err := time.Parse(time.RFC3339, v)
		if err != nil {
			return bad()
		}
		return ts.Format(time.RFC3339), nil
	case KindDur:
		d, err := time.ParseDuration(v)
		if err != nil {
			return bad()
		}
		return d.String(), nil
	case KindBlob:
		if !IsBlob(v) {
			return bad()
		}
		return v, nil
	}
	return "", fmt.Errorf("%w: unknown kind %q", ErrValue, t.Kind)
}

// IsBlob reports whether s names an object: sha256.<64 lower-case hex>.
// Colon-free by construction, so a handle crosses the control plane as an
// ordinary argument.
func IsBlob(s string) bool {
	const prefix = "sha256."
	if len(s) != len(prefix)+64 || !strings.HasPrefix(s, prefix) {
		return false
	}
	for i := len(prefix); i < len(s); i++ {
		c := s[i]
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	return true
}
