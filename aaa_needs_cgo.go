//go:build !cgo

package monolink

// monolink 1.0 is built on the C core and needs cgo: set CGO_ENABLED=1 and
// have a C compiler (release builds also link statically: see deploy/build.sh).
var _ = monolink_needs_cgo__set_CGO_ENABLED_1_and_install_a_C_compiler
