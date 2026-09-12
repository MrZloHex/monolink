package monolink

// Protocol limits (SPEC §15). Check all implementations before changing them.
const (
	MaxFrame     = 4096 // bytes, escaped, excluding any newline
	MaxFrameLeaf = 512  // bytes, for class 0 nodes
	MaxField     = 256  // bytes, escaped
	MaxArgs      = 16
	MaxAddress   = 63 // bytes
	MaxNode      = 31 // bytes, the node part of an address
	MaxID        = 8  // bytes
)
