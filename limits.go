//go:build cgo

package monolink

// Protocol limits (SPEC section 15), the core's: a test compares each with
// the value the C core was compiled with.
const (
	MaxFrame     = 4096 // bytes, escaped, excluding any newline
	MaxFrameLeaf = 512  // bytes, for class 0 nodes
	MinFrameDecl = 96   // the least a node may declare in REG:NODE: the hub's own ERR to the longest-named node (87 bytes) fits
	MaxArgs      = 16
	MaxAddress   = 63 // bytes
	MaxNode      = 31 // bytes, the node part of an address
	MaxID        = 8  // bytes
	MaxVerb      = 15
	MaxNoun      = 63
	MaxMore      = 64 // MORE parts of one streamed reply
	// DefaultWindow is the number of requests a client keeps in flight.
	DefaultWindow = 16

	// MaxField was the 256-byte limit of one escaped field. It is gone from
	// the protocol: an argument is as long as the frame allows (MaxFrame).
	// The name stays so that code which used it as a size of its own compiles,
	// with its old value; nothing in this package applies it.
	//
	// Deprecated: not a protocol limit.
	MaxField = 256
)
