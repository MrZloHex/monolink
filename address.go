package monolink

/*
#include "bridge.h"
*/
import "C"

// Address is [bubble/]NODE[.actor]; ALL broadcasts (SPEC section 11).
type Address struct {
	Bubble string // lower case, empty for this bubble
	Node   string // upper case
	Actor  string // lower case, empty when the node acts for itself
}

// ParseAddress validates and splits an address by the core's grammar.
func ParseAddress(s string) (Address, error) {
	var a C.ml_address
	if st := C.ml_address_parse(sptr(s), C.size_t(len(s)), &a); st != C.ML_OK {
		return Address{}, coreErr(ErrAddress, st, "")
	}
	span := func(p C.ml_span) string { return s[p.off : p.off+p.len] }
	return Address{Bubble: span(a.bubble), Node: span(a.node), Actor: span(a.actor)}, nil
}

// String renders the address in its wire form.
func (a Address) String() string {
	s := a.Node
	if a.Actor != "" {
		s += "." + a.Actor
	}
	if a.Bubble != "" {
		s = a.Bubble + "/" + s
	}
	return s
}

// WithActor returns a copy with the actor set.
func (a Address) WithActor(actor string) Address {
	a.Actor = actor
	return a
}

// nodeOf strips bubble and actor from an address: dom/MONOVIEW.mzh -> MONOVIEW.
// For an address the core refused it returns the input unchanged.
func nodeOf(addr string) string {
	if a, err := ParseAddress(addr); err == nil {
		return a.Node
	}
	return addr
}
