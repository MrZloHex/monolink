package monolink

// Normative limits. SPEC.txt §15.
//
// These are shared by every implementation, including a 4 KB-stack ESP8266
// and, behind a bridge, an ATmega328P. Change one only after checking every
// buffer that assumes it: the costliest bug in this bubble's history was a
// limit that moved while three call sites still held the old value.
const (
	MaxFrame     = 4096 // bytes, escaped, excluding any newline
	MaxFrameLeaf = 512  // bytes, for class 0 nodes
	MaxField     = 256  // bytes, escaped
	MaxArgs      = 16
	MaxAddress   = 63 // bytes
	MaxNode      = 31 // bytes, the node part of an address
	MaxID        = 8  // bytes
)
