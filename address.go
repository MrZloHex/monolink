package monolink

import (
	"errors"
	"strings"
)

// Address is [bubble/]node[.actor]. SPEC.txt §11.
//
//	VERTEX            a node in this bubble
//	MONOVIEW.mzh      a person at a panel
//	dom/VERTEX        a node in another bubble   (reserved: rubikon)
//	ALL               every node in this bubble
//
// Three axes, three separators, and the character classes do not overlap,
// so no address is ambiguous.
type Address struct {
	Bubble string // lower case, empty for this bubble
	Node   string // upper case
	Actor  string // lower case, empty when the node acts for itself
}

// ErrAddress reports an address outside the grammar.
var ErrAddress = errors.New("monolink: bad address")

// ParseAddress validates and splits an address.
func ParseAddress(s string) (Address, error) {
	if s == "" || len(s) > MaxAddress {
		return Address{}, ErrAddress
	}
	var a Address
	rest := s
	if i := strings.IndexByte(rest, '/'); i >= 0 {
		a.Bubble, rest = rest[:i], rest[i+1:]
		if !isName(a.Bubble, lowerByte) {
			return Address{}, ErrAddress
		}
	}
	if i := strings.IndexByte(rest, '.'); i >= 0 {
		a.Actor, rest = rest[i+1:], rest[:i]
		if !isName(a.Actor, lowerByte) {
			return Address{}, ErrAddress
		}
	}
	a.Node = rest
	if len(a.Node) > MaxNode || !isNode(a.Node) {
		return Address{}, ErrAddress
	}
	return a, nil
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

// WithActor returns the address qualified by a person. A panel sends as
// its node qualified by whoever is signed in: MONOVIEW.mzh.
func (a Address) WithActor(actor string) Address {
	a.Actor = actor
	return a
}

// isNode: [A-Z][A-Z0-9_]*
func isNode(s string) bool {
	if s == "" || s[0] < 'A' || s[0] > 'Z' {
		return false
	}
	for i := 1; i < len(s); i++ {
		c := s[i]
		if !(c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '_') {
			return false
		}
	}
	return true
}

// isName: [a-z0-9][a-z0-9_-]*  (bubbles and actors)
func isName(s string, first func(byte) bool) bool {
	if s == "" || !first(s[0]) {
		return false
	}
	for i := 1; i < len(s); i++ {
		c := s[i]
		if !(lowerByte(c) || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

func lowerByte(c byte) bool { return c >= 'a' && c <= 'z' || c >= '0' && c <= '9' }
