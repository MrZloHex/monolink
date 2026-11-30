//go:build cgo

package monolink

// Sep separates the fields of a frame.
const Sep = ":"

// Dialects. Only V2 exists on the wire (SPEC section 9): V1 survives as a
// name so old code compiles, and anything that asks for it is refused.
const (
	// Deprecated: v1 is removed. A Message or option naming it is an error.
	V1 = 1
	V2 = 2
)

// Message is a decoded frame: 2:ID:FROM:TO:VERB:NOUN[:ARG...]. Args hold
// unescaped values, which may be any bytes.
type Message struct {
	Version int    // V2; zero means V2, V1 is refused
	ID      string // correlates a reply to its request
	From    string
	To      string
	Verb    string
	Noun    string
	Args    []string
	Raw     string // the frame as received; empty for outgoing messages

	// Parts is set on the answer to a Request that arrived as a stream
	// (MORE...END): the number of MORE frames assembled into Args. Zero for
	// an ordinary one-frame message. Args of an assembled answer may number
	// more than MaxArgs; such a Message is not itself a frame.
	Parts int
}

// Parse decodes one v2 frame at the full frame limit. It does not trim: a
// trailing newline belongs to the last argument, and is the transport's to
// strip.
func Parse(raw string) (Message, error) { return ParseWith(raw, ParseOptions{}) }

// ParseWith decodes one frame under a frame limit and line mode of the caller's.
func ParseWith(raw string, o ParseOptions) (Message, error) {
	return decodeBytes([]byte(raw), o)
}

// Marshal encodes the frame at the full frame limit.
func (m Message) Marshal() (string, error) { return encode(m, ParseOptions{}) }

// MarshalWith encodes the frame under a frame limit and line mode of the caller's.
func (m Message) MarshalWith(o ParseOptions) (string, error) { return encode(m, o) }

// String returns the wire form, falling back to Raw on encoding errors.
func (m Message) String() string {
	if s, err := m.Marshal(); err == nil {
		return s
	}
	return m.Raw
}

// Arg returns argument i, or "" if there are fewer.
func (m Message) Arg(i int) string {
	if i < 0 || i >= len(m.Args) {
		return ""
	}
	return m.Args[i]
}
