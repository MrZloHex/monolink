package marshal

import (
	"context"
	"crypto/ed25519"
	"crypto/x509"
	"encoding/base64"
	"encoding/pem"
	"errors"
	"fmt"
	"os"
	"slices"
	"strconv"
	"strings"
	"time"

	"github.com/MrZloHex/monolink"
)

// Tickets bind a person, panel, grants, and validity period. The hub enforces them.
// Wire times: issued in Unix milliseconds, expires in Unix seconds.
// STOP:TICKETS revokes tickets issued at or before its timestamp.

// Hub is the concentrator's address.
const Hub = "CONCENTRATOR"

const (
	NounTicket  = "TICKET"
	NounTickets = "TICKETS"
)

// TicketTTL bounds ticket validity.
const TicketTTL = 10 * time.Minute

// ClockSkew is the permitted clock difference.
const ClockSkew = time.Minute

// MaxTicketGrants reserves five frame arguments for ticket metadata.
const MaxTicketGrants = monolink.MaxArgs - 5

// ErrTicket reports a ticket that is malformed, forged or expired.
var ErrTicket = errors.New("marshal: bad ticket")

// Ticket is what marshal vouches for about one person at one panel.
type Ticket struct {
	Person  string
	Panel   string
	Issued  time.Time // to the millisecond; when marshal signed it, if not set
	Expires time.Time // to the second
	Grants  []string
	Sig     []byte
}

// message frames all signed fields with a ticket-specific domain prefix.
func (t Ticket) message() []byte {
	var b strings.Builder
	b.WriteString("monolith-ticket-2\x00")
	b.WriteString(t.Person)
	b.WriteByte(0)
	b.WriteString(t.Panel)
	b.WriteByte(0)
	b.WriteString(TimeArg(t.Issued))
	b.WriteByte(0)
	b.WriteString(strconv.FormatInt(t.Expires.Unix(), 10))
	for _, g := range t.Grants {
		b.WriteByte(0)
		b.WriteString(g)
	}
	return []byte(b.String())
}

// Sign signs a copy with millisecond issue time and second expiry precision.
func (t Ticket) Sign(key ed25519.PrivateKey) Ticket {
	if t.Issued.IsZero() {
		t.Issued = time.Now()
	}
	t.Issued = time.UnixMilli(t.Issued.UnixMilli())
	t.Expires = time.Unix(t.Expires.Unix(), 0)
	t.Grants = slices.Clone(t.Grants)
	t.Sig = ed25519.Sign(key, t.message())
	return t
}

// Check verifies the signature, expiry, issue time, and maximum lifetime.
func (t Ticket) Check(pub ed25519.PublicKey, now time.Time) error {
	if len(pub) != ed25519.PublicKeySize || !ed25519.Verify(pub, t.message(), t.Sig) {
		return fmt.Errorf("%w: not signed by marshal", ErrTicket)
	}
	switch {
	case !now.Before(t.Expires):
		return fmt.Errorf("%w: expired", ErrTicket)
	case t.Issued.After(now.Add(ClockSkew)):
		return fmt.Errorf("%w: issued in the future", ErrTicket)
	case t.Expires.After(now.Add(TicketTTL + ClockSkew)), t.Expires.Sub(t.Issued) > TicketTTL+ClockSkew:
		return fmt.Errorf("%w: lasts longer than a ticket may", ErrTicket)
	}
	return nil
}

// TimeArg is a moment as tickets and STOP:TICKETS carry it: Unix milliseconds.
func TimeArg(t time.Time) string { return strconv.FormatInt(t.UnixMilli(), 10) }

// ParseTimeArg reads what TimeArg wrote.
func ParseTimeArg(s string) (time.Time, error) {
	ms, err := strconv.ParseInt(s, 10, 64)
	if err != nil || ms < 0 {
		return time.Time{}, fmt.Errorf("%w: %q is not a time", ErrTicket, s)
	}
	return time.UnixMilli(ms), nil
}

// Args is the ticket as a frame's arguments.
func (t Ticket) Args() []string {
	return append([]string{t.Person, t.Panel, TimeArg(t.Issued), strconv.FormatInt(t.Expires.Unix(), 10),
		base64.RawURLEncoding.EncodeToString(t.Sig)}, t.Grants...)
}

// ParseTicket validates structure only; call Check to verify authenticity and validity.
func ParseTicket(args []string) (Ticket, error) {
	if len(args) < 5 || len(args) > monolink.MaxArgs {
		return Ticket{}, fmt.Errorf("%w: %d fields", ErrTicket, len(args))
	}
	if !ValidName(args[0]) {
		return Ticket{}, fmt.Errorf("%w: %q is not a person", ErrTicket, args[0])
	}
	if a, err := monolink.ParseAddress(args[1]); err != nil || a.Node != args[1] {
		return Ticket{}, fmt.Errorf("%w: %q is not a panel", ErrTicket, args[1])
	}
	issued, err := ParseTimeArg(args[2])
	if err != nil {
		return Ticket{}, fmt.Errorf("%w: issued %q", ErrTicket, args[2])
	}
	exp, err := strconv.ParseInt(args[3], 10, 64)
	if err != nil {
		return Ticket{}, fmt.Errorf("%w: expiry %q", ErrTicket, args[3])
	}
	sig, err := base64.RawURLEncoding.DecodeString(args[4])
	if err != nil || len(sig) != ed25519.SignatureSize {
		return Ticket{}, fmt.Errorf("%w: signature", ErrTicket)
	}
	for _, g := range args[5:] {
		if !ValidPattern(g) {
			return Ticket{}, fmt.Errorf("%w: %q is not a grant", ErrTicket, g)
		}
	}
	return Ticket{Person: args[0], Panel: args[1], Issued: issued, Expires: time.Unix(exp, 0),
		Grants: slices.Clone(args[5:]), Sig: sig}, nil
}

// LoadTicketKey reads an Ed25519 private key in PKCS #8 PEM format.
func LoadTicketKey(path string) (ed25519.PrivateKey, error) {
	der, err := pemBlock(path, "PRIVATE KEY")
	if err != nil {
		return nil, err
	}
	k, err := x509.ParsePKCS8PrivateKey(der)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	priv, ok := k.(ed25519.PrivateKey)
	if !ok {
		return nil, fmt.Errorf("%s: not an Ed25519 key", path)
	}
	return priv, nil
}

// LoadTicketPublicKey reads an Ed25519 public key in PKIX PEM format.
func LoadTicketPublicKey(path string) (ed25519.PublicKey, error) {
	der, err := pemBlock(path, "PUBLIC KEY")
	if err != nil {
		return nil, err
	}
	k, err := x509.ParsePKIXPublicKey(der)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	pub, ok := k.(ed25519.PublicKey)
	if !ok {
		return nil, fmt.Errorf("%s: not an Ed25519 key", path)
	}
	return pub, nil
}

func pemBlock(path, kind string) ([]byte, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	blk, _ := pem.Decode(b)
	if blk == nil || blk.Type != kind {
		return nil, fmt.Errorf("%s: no %s in it", path, kind)
	}
	return blk.Bytes, nil
}

// GetTicket fetches a session ticket as the bare node.
func GetTicket(ctx context.Context, c *monolink.Client, token string) (Ticket, error) {
	r, err := c.RequestAsNode(ctx, Node, monolink.VerbGet, NounTicket, token)
	if err != nil {
		return Ticket{}, err
	}
	if r.Noun != NounTicket {
		return Ticket{}, fmt.Errorf("marshal: expected a ticket, got %s:%s", r.Verb, r.Noun)
	}
	return ParseTicket(r.Args)
}

// PresentTicket shows the hub a ticket for this connection.
func PresentTicket(ctx context.Context, c *monolink.Client, t Ticket) error {
	_, err := c.RequestAsNode(ctx, Hub, monolink.VerbSet, NounTicket, t.Args()...)
	return err
}

// Ticketed fetches a session ticket and presents it to the hub.
func Ticketed(ctx context.Context, c *monolink.Client, token string) (Ticket, error) {
	t, err := GetTicket(ctx, c, token)
	if err != nil {
		return t, err
	}
	return t, PresentTicket(ctx, c, t)
}

// DropTicket removes this connection's ticket from the hub.
func DropTicket(ctx context.Context, c *monolink.Client) error {
	_, err := c.RequestAsNode(ctx, Hub, monolink.VerbStop, NounTicket)
	return err
}
