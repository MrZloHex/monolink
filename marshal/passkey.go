package marshal

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"slices"
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"
)

const (
	KindWebAuthn = "webauthn"
	KindEd25519  = "ed25519"
)

// Supported COSE algorithms; RSA keys exceed the field limit.
const (
	AlgES256 = -7
	AlgEdDSA = -8
)

// MaxCredentialID limits the encoded credential ID in bytes.
const MaxCredentialID = 255

// MaxLabel limits credential labels in bytes.
const MaxLabel = 48

// ErrPasskey reports a credential or a signature that is not accepted.
var ErrPasskey = errors.New("marshal: passkey refused")

// Credential is one key a person may sign in with.
type Credential struct {
	Kind  string `json:"kind"`
	ID    string `json:"id"`    // base64url; for ed25519, the key's own fingerprint
	Alg   int    `json:"alg"`   // COSE
	Key   string `json:"key"`   // SubjectPublicKeyInfo, DER, base64url
	Count uint32 `json:"count"` // the authenticator's signature counter, as last seen
	Label string `json:"label,omitempty"`
}

// PublicKey parses the DER key and checks its algorithm.
func (c Credential) PublicKey() (crypto.PublicKey, error) {
	der, err := base64.RawURLEncoding.DecodeString(c.Key)
	if err != nil {
		return nil, fmt.Errorf("%w: key encoding", ErrPasskey)
	}
	pub, err := x509.ParsePKIXPublicKey(der)
	if err != nil {
		return nil, fmt.Errorf("%w: key: %v", ErrPasskey, err)
	}
	ok := false
	switch k := pub.(type) {
	case *ecdsa.PublicKey:
		ok = c.Alg == AlgES256 && k.Curve == elliptic.P256()
	case ed25519.PublicKey:
		ok = c.Alg == AlgEdDSA
	}
	if !ok {
		return nil, fmt.Errorf("%w: a %T for algorithm %d", ErrPasskey, pub, c.Alg)
	}
	return pub, nil
}

// Check reports whether c is a credential marshal can keep.
func (c Credential) Check() error {
	if c.Kind != KindWebAuthn && c.Kind != KindEd25519 {
		return fmt.Errorf("%w: kind %q", ErrPasskey, c.Kind)
	}
	if c.Kind == KindEd25519 && c.Alg != AlgEdDSA {
		return fmt.Errorf("%w: an ed25519 key must be EdDSA", ErrPasskey)
	}
	if id, err := base64.RawURLEncoding.DecodeString(c.ID); err != nil || len(id) == 0 || len(c.ID) > MaxCredentialID {
		return fmt.Errorf("%w: credential id", ErrPasskey)
	}
	if !ValidLabel(c.Label) {
		return fmt.Errorf("%w: label", ErrPasskey)
	}
	_, err := c.PublicKey()
	return err
}

// ValidLabel requires printable text within MaxLabel bytes, excluding :, |, and %.
func ValidLabel(s string) bool {
	if len(s) > MaxLabel || !utf8.ValidString(s) || strings.ContainsAny(s, ":|%") {
		return false
	}
	for _, r := range s {
		if !unicode.IsPrint(r) {
			return false
		}
	}
	return true
}

// Ref returns a short credential identifier for wire records.
func (c Credential) Ref() string {
	h := sha256.Sum256([]byte(c.ID))
	return hex.EncodeToString(h[:8])
}

// Args returns kind, ID, algorithm, key, and label.
func (c Credential) Args() []string {
	return []string{c.Kind, c.ID, strconv.Itoa(c.Alg), c.Key, c.Label}
}

// ParseCredential validates wire fields; the label is optional.
func ParseCredential(args []string) (Credential, error) {
	if len(args) != 4 && len(args) != 5 {
		return Credential{}, fmt.Errorf("%w: %d fields", ErrPasskey, len(args))
	}
	alg, err := strconv.Atoi(args[2])
	if err != nil {
		return Credential{}, fmt.Errorf("%w: algorithm %q", ErrPasskey, args[2])
	}
	c := Credential{Kind: args[0], ID: args[1], Alg: alg, Key: args[3]}
	if len(args) == 5 {
		c.Label = args[4]
	}
	return c, c.Check()
}

func verify(pub crypto.PublicKey, msg, sig []byte) bool {
	switch k := pub.(type) {
	case *ecdsa.PublicKey:
		h := sha256.Sum256(msg)
		return ecdsa.VerifyASN1(k, h[:], sig)
	case ed25519.PublicKey:
		return ed25519.Verify(k, msg, sig)
	}
	return false
}

// RelyingParty specifies the RP ID and allowed browser origins.
type RelyingParty struct {
	ID      string   // monolith-system.net
	Origins []string // https://monolith-system.net
}

// Assertion is a browser's answer to a challenge.
type Assertion struct {
	CredentialID string // base64url
	AuthData     []byte
	ClientData   []byte // the JSON, as the browser made it
	Signature    []byte
}

// clientDataField bounds chunks of variable-length browser client data.
const clientDataField = 256

// PasskeyArgs encodes nonce, credential ID, auth data, signature, and chunked client data.
func PasskeyArgs(nonce string, a Assertion) []string {
	enc := base64.RawURLEncoding.EncodeToString
	out := []string{nonce, a.CredentialID, enc(a.AuthData), enc(a.Signature)}
	for cd := enc(a.ClientData); cd != ""; {
		n := min(len(cd), clientDataField)
		out = append(out, cd[:n])
		cd = cd[n:]
	}
	return out
}

// ParsePasskeyArgs reads what PasskeyArgs wrote.
func ParsePasskeyArgs(args []string) (nonce string, a Assertion, err error) {
	if len(args) < 5 {
		return "", Assertion{}, fmt.Errorf("%w: %d fields", ErrPasskey, len(args))
	}
	dec := base64.RawURLEncoding.DecodeString
	a.CredentialID = args[1]
	if a.AuthData, err = dec(args[2]); err != nil {
		return "", Assertion{}, fmt.Errorf("%w: authenticator data encoding", ErrPasskey)
	}
	if a.Signature, err = dec(args[3]); err != nil {
		return "", Assertion{}, fmt.Errorf("%w: signature encoding", ErrPasskey)
	}
	if a.ClientData, err = dec(strings.Join(args[4:], "")); err != nil {
		return "", Assertion{}, fmt.Errorf("%w: client data encoding", ErrPasskey)
	}
	return args[0], a, nil
}

// authenticator data flags, WebAuthn §6.1
const (
	flagUserPresent  = 0x01
	flagUserVerified = 0x04
)

// VerifyAssertion checks the challenge, origin, RP ID, presence, verification,
// counter, and signature. It returns the counter to persist.
func (rp RelyingParty) VerifyAssertion(c Credential, challenge string, a Assertion) (uint32, error) {
	if c.Kind != KindWebAuthn {
		return 0, fmt.Errorf("%w: not a passkey", ErrPasskey)
	}
	var cd struct {
		Type        string `json:"type"`
		Challenge   string `json:"challenge"`
		Origin      string `json:"origin"`
		CrossOrigin bool   `json:"crossOrigin"`
	}
	if err := json.Unmarshal(a.ClientData, &cd); err != nil {
		return 0, fmt.Errorf("%w: client data", ErrPasskey)
	}
	switch {
	case cd.Type != "webauthn.get":
		return 0, fmt.Errorf("%w: not an assertion", ErrPasskey)
	case subtle.ConstantTimeCompare([]byte(cd.Challenge), []byte(challenge)) != 1:
		return 0, fmt.Errorf("%w: not this challenge", ErrPasskey)
	case cd.CrossOrigin || !slices.Contains(rp.Origins, cd.Origin):
		return 0, fmt.Errorf("%w: from %q", ErrPasskey, cd.Origin)
	case len(a.AuthData) < 37:
		return 0, fmt.Errorf("%w: authenticator data", ErrPasskey)
	}
	rpHash := sha256.Sum256([]byte(rp.ID))
	if subtle.ConstantTimeCompare(a.AuthData[:32], rpHash[:]) != 1 {
		return 0, fmt.Errorf("%w: made for another site", ErrPasskey)
	}
	flags := a.AuthData[32]
	if flags&flagUserPresent == 0 || flags&flagUserVerified == 0 {
		return 0, fmt.Errorf("%w: the person was not verified", ErrPasskey)
	}
	count := binary.BigEndian.Uint32(a.AuthData[33:37])
	if (count != 0 || c.Count != 0) && count <= c.Count {
		return 0, fmt.Errorf("%w: its counter went back — a copied key?", ErrPasskey)
	}
	pub, err := c.PublicKey()
	if err != nil {
		return 0, err
	}
	cdHash := sha256.Sum256(a.ClientData)
	if !verify(pub, append(slices.Clone(a.AuthData), cdHash[:]...), a.Signature) {
		return 0, fmt.Errorf("%w: signature", ErrPasskey)
	}
	return count, nil
}

// KeyMessage binds person, panel, and nonce under a signing domain prefix.
func KeyMessage(name, panel, nonce string) []byte {
	return []byte("monolith-key\x00" + name + "\x00" + panel + "\x00" + nonce)
}

// Ed25519Credential uses the public key SHA-256 as its ID.
func Ed25519Credential(pub ed25519.PublicKey, label string) (Credential, error) {
	der, err := x509.MarshalPKIXPublicKey(pub)
	if err != nil {
		return Credential{}, err
	}
	id := sha256.Sum256(pub)
	return Credential{Kind: KindEd25519, ID: base64.RawURLEncoding.EncodeToString(id[:]), Alg: AlgEdDSA,
		Key: base64.RawURLEncoding.EncodeToString(der), Label: label}, nil
}

// VerifyKey checks a panel key's signature over KeyMessage.
func VerifyKey(c Credential, name, panel, nonce string, sig []byte) error {
	if c.Kind != KindEd25519 {
		return fmt.Errorf("%w: not a panel key", ErrPasskey)
	}
	pub, err := c.PublicKey()
	if err != nil {
		return err
	}
	if !verify(pub, KeyMessage(name, panel, nonce), sig) {
		return fmt.Errorf("%w: signature", ErrPasskey)
	}
	return nil
}
