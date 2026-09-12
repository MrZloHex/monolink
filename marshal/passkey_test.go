package marshal

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"testing"
)

type softKey struct {
	priv  *ecdsa.PrivateKey
	id    []byte
	count uint32
}

func newSoftKey(t *testing.T) (*softKey, Credential) {
	t.Helper()
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	der, err := x509.MarshalPKIXPublicKey(&priv.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	k := &softKey{priv: priv, id: make([]byte, 16)}
	rand.Read(k.id)
	return k, Credential{Kind: KindWebAuthn, ID: base64.RawURLEncoding.EncodeToString(k.id), Alg: AlgES256,
		Key: base64.RawURLEncoding.EncodeToString(der)}
}

func (k *softKey) assert(t *testing.T, typ, rpID, origin, challenge string, flags byte) Assertion {
	t.Helper()
	k.count++
	cd, _ := json.Marshal(map[string]any{"type": typ, "challenge": challenge, "origin": origin, "crossOrigin": false})
	h := sha256.Sum256([]byte(rpID))
	ad := append(h[:], flags)
	ad = binary.BigEndian.AppendUint32(ad, k.count)
	cdh := sha256.Sum256(cd)
	mh := sha256.Sum256(append(append([]byte{}, ad...), cdh[:]...))
	sig, err := ecdsa.SignASN1(rand.Reader, k.priv, mh[:])
	if err != nil {
		t.Fatal(err)
	}
	return Assertion{CredentialID: base64.RawURLEncoding.EncodeToString(k.id), AuthData: ad, ClientData: cd, Signature: sig}
}

var site = RelyingParty{ID: "monolith-system.net", Origins: []string{"https://monolith-system.net"}}

const origin = "https://monolith-system.net"

func TestAPasskeyAnswersOnlyThisSitesChallenge(t *testing.T) {
	k, cred := newSoftKey(t)
	if err := cred.Check(); err != nil {
		t.Fatal(err)
	}
	count, err := site.VerifyAssertion(cred, "the-challenge", k.assert(t, "webauthn.get", site.ID, origin, "the-challenge", 0x05))
	if err != nil || count != 1 {
		t.Fatalf("a good assertion: %d, %v", count, err)
	}
	cred.Count = count

	for name, a := range map[string]Assertion{
		"another challenge":     k.assert(t, "webauthn.get", site.ID, origin, "another", 0x05),
		"another origin":        k.assert(t, "webauthn.get", site.ID, "https://evil.example", "the-challenge", 0x05),
		"made for another site": k.assert(t, "webauthn.get", "evil.example", origin, "the-challenge", 0x05),
		"no fingerprint":        k.assert(t, "webauthn.get", site.ID, origin, "the-challenge", 0x01),
		"not an assertion":      k.assert(t, "webauthn.create", site.ID, origin, "the-challenge", 0x05),
	} {
		if _, err := site.VerifyAssertion(cred, "the-challenge", a); !errors.Is(err, ErrPasskey) {
			t.Errorf("%s: %v", name, err)
		}
	}

	good := k.assert(t, "webauthn.get", site.ID, origin, "the-challenge", 0x05)
	tampered := good
	tampered.Signature = append([]byte{}, good.Signature...)
	tampered.Signature[len(tampered.Signature)-1] ^= 1
	if _, err := site.VerifyAssertion(cred, "the-challenge", tampered); !errors.Is(err, ErrPasskey) {
		t.Errorf("a tampered signature: %v", err)
	}
	if _, err := site.VerifyAssertion(cred, "the-challenge", good); err != nil {
		t.Fatalf("the untampered one: %v", err)
	}

	k.count = 0
	if _, err := site.VerifyAssertion(cred, "the-challenge", k.assert(t, "webauthn.get", site.ID, origin, "the-challenge", 0x05)); !errors.Is(err, ErrPasskey) {
		t.Errorf("a counter gone back: %v", err)
	}
}

// Synced passkeys may use a zero counter.
func TestAPasskeyWithoutACounter(t *testing.T) {
	k, cred := newSoftKey(t)
	for range 3 {
		k.count = ^uint32(0) // assert adds one: zero
		if _, err := site.VerifyAssertion(cred, "c", k.assert(t, "webauthn.get", site.ID, origin, "c", 0x05)); err != nil {
			t.Fatal(err)
		}
	}
}

func TestAPanelKeySignsItsPersonIn(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	cred, err := Ed25519Credential(pub, "laptop")
	if err != nil {
		t.Fatal(err)
	}
	if err := cred.Check(); err != nil {
		t.Fatal(err)
	}
	sig := ed25519.Sign(priv, KeyMessage("mzh", "MONOVIEW", "n1"))
	if err := VerifyKey(cred, "mzh", "MONOVIEW", "n1", sig); err != nil {
		t.Fatal(err)
	}
	for name, c := range map[string][3]string{
		"another person": {"dasha", "MONOVIEW", "n1"},
		"another panel":  {"mzh", "MONOWEB", "n1"},
		"another nonce":  {"mzh", "MONOVIEW", "n2"},
	} {
		if err := VerifyKey(cred, c[0], c[1], c[2], sig); !errors.Is(err, ErrPasskey) {
			t.Errorf("%s: %v", name, err)
		}
	}
}

func TestACredentialCrossesTheWire(t *testing.T) {
	_, cred := newSoftKey(t)
	cred.Label = "dasha's phone"
	got, err := ParseCredential(cred.Args())
	if err != nil || got != cred {
		t.Fatalf("got %+v, %v", got, err)
	}
	if _, err := ParseCredential(cred.Args()[:3]); !errors.Is(err, ErrPasskey) {
		t.Fatalf("three fields: %v", err)
	}
	for _, l := range []string{"a:b", "a|b", "100%", "tab\there", string(make([]byte, MaxLabel+1))} {
		args := append(cred.Args()[:4], l)
		if _, err := ParseCredential(args); !errors.Is(err, ErrPasskey) {
			t.Errorf("label %q accepted", l)
		}
	}
	if !ValidLabel("телефон Даши") {
		t.Error("a label in Russian refused")
	}
}

func TestAnAssertionCrossesTheWire(t *testing.T) {
	k, cred := newSoftKey(t)
	a := k.assert(t, "webauthn.get", site.ID, origin, "the-challenge", 0x05)
	a.ClientData = append(a.ClientData[:len(a.ClientData)-1],
		[]byte(`,"other_keys_can_be_added_here":"do not compare clientDataJSON against a template. See https://goo.gl/yabPex"}`)...)
	args := PasskeyArgs("the-challenge", a)
	if len(args) < 6 {
		t.Fatalf("client data in %d fields; expected it split", len(args)-4)
	}
	for _, f := range args {
		if len(f) > 256 {
			t.Fatalf("a field of %d bytes", len(f))
		}
	}
	nonce, back, err := ParsePasskeyArgs(args)
	if err != nil || nonce != "the-challenge" || string(back.ClientData) != string(a.ClientData) {
		t.Fatalf("back: %q %q, %v", nonce, back.ClientData, err)
	}
	// The signature covers the original client data.
	if _, err := site.VerifyAssertion(cred, "the-challenge", back); !errors.Is(err, ErrPasskey) {
		t.Fatalf("the grown client data: %v", err)
	}
}

func TestOnlyWellFormedCredentialsAreKept(t *testing.T) {
	_, good := newSoftKey(t)
	pub, _, _ := ed25519.GenerateKey(rand.Reader)
	panelKey, _ := Ed25519Credential(pub, "")
	for name, c := range map[string]Credential{
		"an unknown kind":            {Kind: "password", ID: good.ID, Alg: AlgES256, Key: good.Key},
		"a P-256 key claiming EdDSA": {Kind: KindWebAuthn, ID: good.ID, Alg: AlgEdDSA, Key: good.Key},
		"a panel key that is not Ed": {Kind: KindEd25519, ID: good.ID, Alg: AlgES256, Key: good.Key},
		"no id":                      {Kind: KindWebAuthn, ID: "", Alg: AlgES256, Key: good.Key},
		"not a key":                  {Kind: KindWebAuthn, ID: good.ID, Alg: AlgES256, Key: "AAAA"},
	} {
		if err := c.Check(); !errors.Is(err, ErrPasskey) {
			t.Errorf("%s: %v", name, err)
		}
	}
	if err := panelKey.Check(); err != nil {
		t.Errorf("a panel key: %v", err)
	}
}
