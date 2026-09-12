package marshal

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"testing"
	"time"
)

func ticketKey(t *testing.T) (ed25519.PublicKey, ed25519.PrivateKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return pub, priv
}

func TestATicketIsBelievedOnlyAsSigned(t *testing.T) {
	pub, priv := ticketKey(t)
	now := time.Now()
	good := Ticket{Person: "dasha", Panel: "MONOWEB", Expires: now.Add(TicketTTL), Grants: []string{"VERTEX.*", "GOVERNOR.GET.*"}}.Sign(priv)
	if err := good.Check(pub, now); err != nil {
		t.Fatalf("a good ticket: %v", err)
	}

	otherPub, _ := ticketKey(t)
	forged := good
	forged.Grants = append(slices.Clone(good.Grants), "*")
	moved := good
	moved.Panel = "MONOVIEW"
	renamed := good
	renamed.Person = "mzh"
	longer := good
	longer.Expires = good.Expires.Add(time.Hour)
	earlier := good
	earlier.Issued = good.Issued.Add(-time.Hour)

	// Valid signatures still require bounded lifetimes and issue times.
	forever := Ticket{Person: "dasha", Panel: "MONOWEB", Issued: now, Expires: now.AddDate(73, 0, 0), Grants: []string{"*"}}.Sign(priv)
	stretched := Ticket{Person: "dasha", Panel: "MONOWEB", Issued: now.Add(-2 * time.Hour), Expires: now.Add(5 * time.Minute)}.Sign(priv)
	ahead := Ticket{Person: "dasha", Panel: "MONOWEB", Issued: now.Add(time.Hour), Expires: now.Add(time.Hour + TicketTTL)}.Sign(priv)
	for name, c := range map[string]struct {
		t   Ticket
		pub ed25519.PublicKey
		at  time.Time
	}{
		"a grant added":      {forged, pub, now},
		"another panel":      {moved, pub, now},
		"another person":     {renamed, pub, now},
		"lengthened":         {longer, pub, now},
		"backdated":          {earlier, pub, now},
		"for 73 years":       {forever, pub, now},
		"issued long before": {stretched, pub, now},
		"issued ahead":       {ahead, pub, now},
		"someone else's key": {good, otherPub, now},
		"expired":            {good, pub, good.Expires},
	} {
		if err := c.t.Check(c.pub, c.at); !errors.Is(err, ErrTicket) {
			t.Errorf("%s: %v", name, err)
		}
	}
}

func TestATicketCrossesTheWireIntact(t *testing.T) {
	pub, priv := ticketKey(t)
	sent := Ticket{Person: "mzh", Panel: "MONOVIEW", Expires: time.Now().Add(TicketTTL), Grants: []string{"*"}}.Sign(priv)
	got, err := ParseTicket(sent.Args())
	if err != nil {
		t.Fatal(err)
	}
	if got.Person != "mzh" || got.Panel != "MONOVIEW" || !got.Issued.Equal(sent.Issued) || !got.Expires.Equal(sent.Expires) ||
		!slices.Equal(got.Grants, []string{"*"}) || sent.Issued.IsZero() {
		t.Fatalf("got %+v", got)
	}
	if err := got.Check(pub, time.Now()); err != nil {
		t.Fatalf("parsed, it no longer checks: %v", err)
	}

	sig := sent.Args()[4]
	for name, args := range map[string][]string{
		"too few":         {"mzh", "MONOVIEW", "1", "1"},
		"not a person":    {"Mzh", "MONOVIEW", "1", "1", sig},
		"not a panel":     {"mzh", "MONOVIEW.mzh", "1", "1", sig},
		"not an issue":    {"mzh", "MONOVIEW", "then", "1", sig},
		"not an expiry":   {"mzh", "MONOVIEW", "1", "soon", sig},
		"not a signature": {"mzh", "MONOVIEW", "1", "1", "c2ln"},
		"not a grant":     {"mzh", "MONOVIEW", "1", "1", sig, "VERTEX:SET"},
	} {
		if _, err := ParseTicket(args); !errors.Is(err, ErrTicket) {
			t.Errorf("%s: %v", name, err)
		}
	}
}

func TestTicketKeysLoadFromPEM(t *testing.T) {
	pub, priv := ticketKey(t)
	dir := t.TempDir()
	write := func(name, kind string, der []byte) string {
		p := filepath.Join(dir, name)
		if err := os.WriteFile(p, pem.EncodeToMemory(&pem.Block{Type: kind, Bytes: der}), 0o600); err != nil {
			t.Fatal(err)
		}
		return p
	}
	privDER, _ := x509.MarshalPKCS8PrivateKey(priv)
	pubDER, _ := x509.MarshalPKIXPublicKey(pub)
	gotPriv, err := LoadTicketKey(write("ticket.key", "PRIVATE KEY", privDER))
	if err != nil || !gotPriv.Equal(priv) {
		t.Fatalf("private key: %v", err)
	}
	gotPub, err := LoadTicketPublicKey(write("ticket.pub", "PUBLIC KEY", pubDER))
	if err != nil || !gotPub.Equal(pub) {
		t.Fatalf("public key: %v", err)
	}
	if _, err := LoadTicketKey(filepath.Join(dir, "ticket.pub")); err == nil {
		t.Fatal("a public key was taken for a private one")
	}
}
