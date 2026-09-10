package monolink

import (
	"errors"
	"fmt"
	"strings"
)

// Two dialects share the wire. SPEC.txt Part III.
//
//	v1   TO:VERB:NOUN[:ARG...]:FROM                 no escaping
//	v2   2:ID:FROM:TO:VERB:NOUN[:ARG...]            escaped, correlated
//
// A v2 frame begins with a digit and a v1 frame with a letter, so one
// character tells them apart and both can run on one bus while nodes
// migrate. Parse accepts both. Marshal writes whichever Version says.
const Sep = ":"

// Dialects.
const (
	V1 = 1
	V2 = 2
)

// Message is one frame, decoded. Args hold decoded values: a colon a
// person typed is a colon here, whatever it was on the wire.
type Message struct {
	Version int    // V1 or V2; zero marshals as V1
	ID      string // v2 only: correlates a reply to its request
	From    string
	To      string
	Verb    string
	Noun    string
	Args    []string
	Raw     string // the frame as received; empty for outgoing messages
}

// ErrFrame reports a frame outside the grammar.
var ErrFrame = errors.New("monolink: bad frame")

func frameErr(format string, a ...any) error {
	return fmt.Errorf("%w: %s", ErrFrame, fmt.Sprintf(format, a...))
}

// Parse decodes one frame of either dialect.
func Parse(raw string) (Message, error) {
	if raw == "" {
		return Message{}, frameErr("empty")
	}
	if raw[0] >= '0' && raw[0] <= '9' {
		return parseV2(raw)
	}
	return parseV1(raw)
}

func parseV1(raw string) (Message, error) {
	p := strings.Split(raw, Sep)
	if len(p) < 4 {
		return Message{}, frameErr("v1 needs TO:VERB:NOUN:FROM, got %q", raw)
	}
	return Message{
		Version: V1,
		To:      p[0],
		Verb:    p[1],
		Noun:    p[2],
		Args:    p[3 : len(p)-1],
		From:    p[len(p)-1],
		Raw:     raw,
	}, nil
}

func parseV2(raw string) (Message, error) {
	if len(raw) > MaxFrame {
		return Message{}, frameErr("frame of %d bytes exceeds %d", len(raw), MaxFrame)
	}
	p := strings.Split(raw, Sep)
	if p[0] != "2" {
		return Message{}, frameErr("unknown version %q", p[0])
	}
	if len(p) < 6 {
		return Message{}, frameErr("v2 header is VERSION:ID:FROM:TO:VERB:NOUN")
	}
	if len(p)-6 > MaxArgs {
		return Message{}, frameErr("%d arguments, at most %d", len(p)-6, MaxArgs)
	}
	for i, f := range p {
		if len(f) > MaxField {
			return Message{}, frameErr("field %d is %d bytes, at most %d", i, len(f), MaxField)
		}
	}
	dec := make([]string, len(p))
	for i, f := range p {
		v, err := Unescape(f)
		if err != nil {
			return Message{}, frameErr("field %d: %v", i, err)
		}
		dec[i] = v
	}
	m := Message{
		Version: V2,
		ID:      dec[1],
		From:    dec[2],
		To:      dec[3],
		Verb:    dec[4],
		Noun:    dec[5],
		Args:    dec[6:],
		Raw:     raw,
	}
	if err := m.validateV2(); err != nil {
		return Message{}, err
	}
	return m, nil
}

func (m Message) validateV2() error {
	if !validID(m.ID) {
		return frameErr("id %q is not 1..%d of [0-9a-z]", m.ID, MaxID)
	}
	if _, err := ParseAddress(m.From); err != nil {
		return frameErr("from %q: %v", m.From, err)
	}
	if _, err := ParseAddress(m.To); err != nil {
		return frameErr("to %q: %v", m.To, err)
	}
	if !validVerb(m.Verb) {
		return frameErr("verb %q is not upper case letters", m.Verb)
	}
	if !validNoun(m.Noun) {
		return frameErr("noun %q", m.Noun)
	}
	if len(m.Args) > MaxArgs {
		return frameErr("%d arguments, at most %d", len(m.Args), MaxArgs)
	}
	return nil
}

// Marshal encodes the message in its dialect. It refuses rather than
// corrupts: a v1 argument containing a colon is an error, because v1 has
// no way to carry one.
func (m Message) Marshal() (string, error) {
	if m.Version == V2 {
		if err := m.validateV2(); err != nil {
			return "", err
		}
		f := make([]string, 0, 6+len(m.Args))
		f = append(f, "2", m.ID, m.From, m.To, m.Verb, m.Noun)
		for _, a := range m.Args {
			f = append(f, a)
		}
		for i := range f {
			f[i] = Escape(f[i])
			if len(f[i]) > MaxField {
				return "", frameErr("field %d is %d bytes escaped, at most %d", i, len(f[i]), MaxField)
			}
		}
		out := strings.Join(f, Sep)
		if len(out) > MaxFrame {
			return "", frameErr("frame of %d bytes exceeds %d", len(out), MaxFrame)
		}
		return out, nil
	}
	fields := append([]string{m.To, m.Verb, m.Noun}, m.Args...)
	fields = append(fields, m.From)
	for _, f := range fields {
		if strings.Contains(f, Sep) {
			return "", frameErr("v1 cannot carry %q: it has no escaping", f)
		}
	}
	return strings.Join(fields, Sep), nil
}

// String is the wire form, or the received frame if the message cannot be
// marshalled. For logs; use Marshal to send.
func (m Message) String() string {
	if s, err := m.Marshal(); err == nil {
		return s
	}
	return m.Raw
}

// Encode builds a v1 frame. Kept for code written against monolink v0.1.
func Encode(to, verb, noun, from string, args ...string) string {
	return strings.Join(append(append([]string{to, verb, noun}, args...), from), Sep)
}

// Arg returns argument i, or "" if there are fewer.
func (m Message) Arg(i int) string {
	if i < 0 || i >= len(m.Args) {
		return ""
	}
	return m.Args[i]
}

func validID(s string) bool {
	if len(s) < 1 || len(s) > MaxID {
		return false
	}
	for i := 0; i < len(s); i++ {
		if !lowerByte(s[i]) {
			return false
		}
	}
	return true
}

func validVerb(s string) bool {
	if len(s) < 1 || len(s) > 15 {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] < 'A' || s[i] > 'Z' {
			return false
		}
	}
	return true
}

// validNoun: 1..63 of [A-Za-z0-9_.-]; nouns are namespaced, LAMP.STATE.
func validNoun(s string) bool {
	if len(s) < 1 || len(s) > MaxAddress {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !(c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '_' || c == '.' || c == '-') {
			return false
		}
	}
	return true
}
