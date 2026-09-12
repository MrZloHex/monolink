package monolink

import (
	"errors"
	"strings"
)

// Fields escape % and :; record parts escape % and | before field escaping.

// ErrEscape reports a "%" that does not begin a known escape.
var ErrEscape = errors.New("monolink: bad escape")

// Escape encodes s as a v2 field.
func Escape(s string) string {
	if !strings.ContainsAny(s, "%:") {
		return s
	}
	var b strings.Builder
	b.Grow(len(s) + 8)
	for i := 0; i < len(s); i++ {
		switch s[i] {
		case '%':
			b.WriteString("%25")
		case ':':
			b.WriteString("%3A")
		default:
			b.WriteByte(s[i])
		}
	}
	return b.String()
}

// Unescape accepts only %25 and %3A (case-insensitive hex).
func Unescape(s string) (string, error) {
	return unescape(s, map[string]byte{"25": '%', "3A": ':'})
}

// Record escapes and joins parts; apply field escaping when sending.
func Record(parts ...string) string {
	enc := make([]string, len(parts))
	for i, p := range parts {
		if strings.ContainsAny(p, "%|") {
			p = strings.NewReplacer("%", "%25", "|", "%7C").Replace(p)
		}
		enc[i] = p
	}
	return strings.Join(enc, "|")
}

// SplitRecord is the inverse of Record. It takes a decoded argument.
func SplitRecord(arg string) ([]string, error) {
	raw := strings.Split(arg, "|")
	out := make([]string, len(raw))
	for i, r := range raw {
		p, err := unescape(r, map[string]byte{"25": '%', "7C": '|'})
		if err != nil {
			return nil, err
		}
		out[i] = p
	}
	return out, nil
}

func unescape(s string, known map[string]byte) (string, error) {
	if !strings.Contains(s, "%") {
		return s, nil
	}
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		if s[i] != '%' {
			b.WriteByte(s[i])
			continue
		}
		if i+2 >= len(s) { // "%" needs two more bytes
			return "", ErrEscape
		}
		c, ok := known[strings.ToUpper(s[i+1:i+3])]
		if !ok {
			return "", ErrEscape
		}
		b.WriteByte(c)
		i += 2
	}
	return b.String(), nil
}
