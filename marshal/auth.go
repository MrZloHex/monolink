// Package marshal provides authentication, grant matching, tickets, and panel calls.
package marshal

import (
	"strings"

	"github.com/MrZloHex/monolink"
)

// Node is marshal's address.
const Node = "MARSHAL"

// The nouns marshal is asked about and answers with.
const (
	NounUser      = "USER"
	NounUsers     = "USERS"
	NounChallenge = "CHALLENGE"
	NounPasskey   = "PASSKEY"
	NounKey       = "KEY"
	NounKeys      = "KEYS"
	NounEnrol     = "ENROL"
	NounInvite    = "INVITE"
	NounRedeem    = "REDEEM"
	NounSession   = "SESSION"
	NounSessions  = "SESSIONS"
	NounAllow     = "ALLOW"
	NounGrant     = "GRANT"
	NounGrants    = "GRANTS"
)

// ValidName accepts [a-z0-9][a-z0-9_-]* up to 31 bytes.
func ValidName(name string) bool {
	if name == "" || len(name) > 31 {
		return false
	}
	a, err := monolink.ParseAddress("MARSHAL." + name)
	return err == nil && a.Actor == name
}

// Action builds NODE.VERB.NOUN, dropping the destination bubble and actor.
func Action(to, verb, noun string) string {
	node := to
	if a, err := monolink.ParseAddress(to); err == nil {
		node = a.Node
	}
	return node + "." + verb + "." + noun
}

// ValidPattern accepts an action, a prefix ending in .*, or *.
func ValidPattern(p string) bool {
	if p == "" || len(p) > 128 {
		return false
	}
	for i := 0; i < len(p); i++ {
		c := p[i]
		switch {
		case c >= 'A' && c <= 'Z', c >= 'a' && c <= 'z', c >= '0' && c <= '9',
			c == '_', c == '-', c == '.':
		case c == '*' && i == len(p)-1 && (i == 0 || p[i-1] == '.'):
		default:
			return false
		}
	}
	return true
}

// Allowed matches exact grants or trailing-* prefixes against an action.
func Allowed(grants []string, action string) bool {
	for _, g := range grants {
		if prefix, wild := strings.CutSuffix(g, "*"); wild {
			if strings.HasPrefix(action, prefix) {
				return true
			}
		} else if g == action {
			return true
		}
	}
	return false
}
