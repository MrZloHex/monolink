// Package marshal is the shared half of MARSHAL — people, sessions and
// grants, SPEC.txt §24: how a secret becomes a verifier, how a panel proves
// it knows one, how a grant is matched, and the calls a panel makes. The
// service and every panel import it, so they cannot disagree.
//
// A secret never crosses the bus. The concentrator relays every frame to
// every client (SPEC §26), so what travels is a challenge and an HMAC over
// it, keyed with an argon2id verifier that only marshal keeps.
package marshal

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"strconv"
	"strings"

	"golang.org/x/crypto/argon2"

	"github.com/MrZloHex/monolink"
)

// Node is marshal's address.
const Node = "MARSHAL"

// The nouns marshal is asked about and answers with.
const (
	NounUser      = "USER"
	NounUsers     = "USERS"
	NounProof     = "PROOF"
	NounEnrol     = "ENROL"
	NounChallenge = "CHALLENGE"
	NounSession   = "SESSION"
	NounSessions  = "SESSIONS"
	NounAllow     = "ALLOW"
	NounGrant     = "GRANT"
	NounGrants    = "GRANTS"
)

// KDF says how a secret becomes a verifier. On the wire it is a record
// (SPEC §14): argon2id|<memory KiB>|<passes>|<threads>|<salt, base64url>.
// The panel that sets a secret chooses it; marshal keeps it beside the
// verifier and hands it back with every challenge.
type KDF struct {
	Memory  uint32 // KiB
	Time    uint32 // passes
	Threads uint8
	Salt    []byte
}

// A new verifier costs OWASP's argon2id floor, 19 MiB and two passes: a
// phone running monoweb has to afford it as well, and nobody signs in often.
const (
	defaultMemory  = 19 * 1024
	defaultTime    = 2
	defaultThreads = 1
	saltLen        = 16
	verifierLen    = 32
)

// Bounds a KDF read from the wire must sit inside. The upper ones stop a
// record from making a panel allocate a gigabyte.
const (
	minMemory  = 8 * 1024
	maxMemory  = 256 * 1024
	maxTime    = 8
	maxThreads = 8
	minSalt    = 8
	maxSalt    = 64
)

// ErrKDF reports a KDF record this package will not use.
var ErrKDF = errors.New("marshal: unusable kdf")

// NewKDF returns the default cost with a fresh salt.
func NewKDF() (KDF, error) {
	salt := make([]byte, saltLen)
	if _, err := rand.Read(salt); err != nil {
		return KDF{}, err
	}
	return KDF{Memory: defaultMemory, Time: defaultTime, Threads: defaultThreads, Salt: salt}, nil
}

// String is the record form.
func (k KDF) String() string {
	return monolink.Record("argon2id",
		strconv.FormatUint(uint64(k.Memory), 10),
		strconv.FormatUint(uint64(k.Time), 10),
		strconv.FormatUint(uint64(k.Threads), 10),
		base64.RawURLEncoding.EncodeToString(k.Salt))
}

// ParseKDF reads the record form, refusing anything outside the bounds.
func ParseKDF(s string) (KDF, error) {
	p, err := monolink.SplitRecord(s)
	if err != nil || len(p) != 5 || p[0] != "argon2id" {
		return KDF{}, ErrKDF
	}
	m, err1 := strconv.ParseUint(p[1], 10, 32)
	t, err2 := strconv.ParseUint(p[2], 10, 32)
	th, err3 := strconv.ParseUint(p[3], 10, 8)
	salt, err4 := base64.RawURLEncoding.DecodeString(p[4])
	if errors.Join(err1, err2, err3, err4) != nil {
		return KDF{}, ErrKDF
	}
	if m < minMemory || m > maxMemory || t < 1 || t > maxTime ||
		th < 1 || th > maxThreads || len(salt) < minSalt || len(salt) > maxSalt {
		return KDF{}, ErrKDF
	}
	return KDF{Memory: uint32(m), Time: uint32(t), Threads: uint8(th), Salt: salt}, nil
}

// Verifier derives, from secret, what marshal keeps: argon2id, in hex.
//
// It stands in for the secret on the bus, so for signing in it is worth as
// much as the password — but it gives the password itself back to nobody,
// which matters because people reuse them.
func (k KDF) Verifier(secret string) string {
	return hex.EncodeToString(argon2.IDKey([]byte(secret), k.Salt, k.Time, k.Memory, k.Threads, verifierLen))
}

// ValidVerifier reports whether v has the shape Verifier produces.
func ValidVerifier(v string) bool {
	if len(v) != 2*verifierLen || strings.ToLower(v) != v {
		return false
	}
	_, err := hex.DecodeString(v)
	return err == nil
}

// Proof answers a challenge: HMAC-SHA256 keyed with the verifier, over the
// person, the panel asking and the nonce. Binding the panel makes a proof
// seen on the bus worthless from anywhere else, even before its nonce is
// spent.
func Proof(verifier, name, panel, nonce string) string {
	mac := hmac.New(sha256.New, []byte(verifier))
	mac.Write([]byte("monolith-auth\x00" + name + "\x00" + panel + "\x00" + nonce))
	return hex.EncodeToString(mac.Sum(nil))
}

// CheckProof reports whether proof answers the challenge, in constant time.
func CheckProof(verifier, name, panel, nonce, proof string) bool {
	return hmac.Equal([]byte(Proof(verifier, name, panel, nonce)), []byte(proof))
}

// ValidName reports whether name can be a person: the actor part of an
// address (SPEC §11), [a-z0-9][a-z0-9_-]*, at most 31 bytes.
func ValidName(name string) bool {
	if name == "" || len(name) > 31 {
		return false
	}
	a, err := monolink.ParseAddress("MARSHAL." + name)
	return err == nil && a.Actor == name
}

// Action is a frame in the dotted form grants are written in:
// ("VERTEX", "SET", "LED.BRIGHT") is VERTEX.SET.LED.BRIGHT. Bubble and
// actor are dropped from to; a grant names nodes, not who they act for.
func Action(to, verb, noun string) string {
	node := to
	if a, err := monolink.ParseAddress(to); err == nil {
		node = a.Node
	}
	return node + "." + verb + "." + noun
}

// ValidPattern reports whether p can be a grant: an action, or a prefix of
// one ending in "*". Letters, digits, "_", "-" and "." only, so a grant
// never needs escaping in a record or on the wire.
func ValidPattern(p string) bool {
	if p == "" || len(p) > 128 {
		return false
	}
	for i := 0; i < len(p); i++ {
		c := p[i]
		switch {
		case c >= 'A' && c <= 'Z', c >= 'a' && c <= 'z', c >= '0' && c <= '9',
			c == '_', c == '-', c == '.':
		case c == '*' && i == len(p)-1:
		default:
			return false
		}
	}
	return true
}

// Allowed reports whether a grant covers action. A grant is an action, or
// a prefix of one ending in "*"; "*" alone is the whole bubble. Nothing is
// permitted that no grant names.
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
