// Package stream is the stream plane. SPEC.txt §22.
//
// A clip is an object and belongs in reservoir. A doorbell is not: it never
// ends. The control plane negotiates a stream, and then the two nodes
// concerned connect directly; no sample ever touches the bus, and no third
// node is told it happened.
//
//	caller  -- NEW:STREAM:<kind> ----------------------> service   (bus)
//	caller  <- OK:STREAM:<host>:<port>:<token>:<codec> - service   (bus)
//	caller  ===== direct connection, token first =====> service   (TLS)
//	caller  -- STOP:STREAM:<token> ---------------------> service   (bus)
//
// The token is single use and short lived: it proves the caller is the one
// who was invited, and is worthless once used.
package stream

import (
	"context"
	"crypto/rand"
	"crypto/tls"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"strconv"
	"sync"
	"time"

	"github.com/MrZloHex/monolink"
)

// NounStream is the noun of the negotiation.
const NounStream = "STREAM"

var (
	ErrRefused = errors.New("stream: token refused")
	ErrOffer   = errors.New("stream: not a stream offer")
)

// Offer is how a service answers NEW:STREAM: where to connect, and the
// token to present on arrival.
type Offer struct {
	Host  string
	Port  int
	Token string
	Codec string
}

// Args renders the offer as the arguments of the OK:STREAM reply.
func (o Offer) Args() []string {
	return []string{o.Host, strconv.Itoa(o.Port), o.Token, o.Codec}
}

// ParseOffer reads an OK:STREAM reply.
func ParseOffer(m monolink.Message) (Offer, error) {
	if m.Verb != monolink.VerbOK || m.Noun != NounStream || len(m.Args) != 4 {
		return Offer{}, ErrOffer
	}
	port, err := strconv.Atoi(m.Args[1])
	if err != nil || port < 1 || port > 65535 || !validToken(m.Args[2]) {
		return Offer{}, ErrOffer
	}
	return Offer{Host: m.Args[0], Port: port, Token: m.Args[2], Codec: m.Args[3]}, nil
}

// Conn is an accepted stream: the connection, and what it was offered for.
type Conn struct {
	net.Conn
	Token string
	Kind  string
	Codec string
}

type invite struct {
	kind, codec string
	expires     time.Time
}

// Listener accepts stream connections for the tokens it has issued, and
// nothing else.
type Listener struct {
	ln   net.Listener
	host string // what callers are told to dial
	port int

	mu      sync.Mutex
	invites map[string]invite
}

// Listen opens a stream listener on addr and advertises it as host in
// offers. tlsCfg must require client certificates from the bubble's CA; nil
// is plain TCP, for tests only.
func Listen(addr, host string, tlsCfg *tls.Config) (*Listener, error) {
	ln, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, err
	}
	if tlsCfg != nil {
		ln = tls.NewListener(ln, tlsCfg)
	}
	return &Listener{ln: ln, host: host, port: ln.Addr().(*net.TCPAddr).Port,
		invites: map[string]invite{}}, nil
}

// Offer issues a single-use token, valid for ttl, and returns the reply to
// send: req.Reply(monolink.VerbOK, stream.NounStream, offer.Args()...).
func (l *Listener) Offer(kind, codec string, ttl time.Duration) (Offer, error) {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		return Offer{}, err
	}
	tok := hex.EncodeToString(b[:])
	l.mu.Lock()
	l.invites[tok] = invite{kind: kind, codec: codec, expires: time.Now().Add(ttl)}
	l.mu.Unlock()
	return Offer{Host: l.host, Port: l.port, Token: tok, Codec: codec}, nil
}

// Revoke withdraws a token that has not been used — STOP:STREAM before
// anyone arrived.
func (l *Listener) Revoke(token string) {
	l.mu.Lock()
	delete(l.invites, token)
	l.mu.Unlock()
}

// Accept returns the next connection that presents a valid, unexpired,
// unused token. Anything else is told no and closed.
func (l *Listener) Accept() (*Conn, error) {
	for {
		raw, err := l.ln.Accept()
		if err != nil {
			return nil, err
		}
		raw.SetDeadline(time.Now().Add(5 * time.Second))
		tok, err := readLine(raw)
		if err != nil {
			raw.Close()
			continue
		}
		l.mu.Lock()
		inv, ok := l.invites[tok]
		if ok {
			delete(l.invites, tok) // single use, whether or not it had expired
		}
		l.mu.Unlock()
		if !ok || time.Now().After(inv.expires) {
			raw.Write([]byte("NO\n"))
			raw.Close()
			continue
		}
		if _, err := raw.Write([]byte("OK\n")); err != nil {
			raw.Close()
			continue
		}
		raw.SetDeadline(time.Time{})
		return &Conn{Conn: raw, Token: tok, Kind: inv.kind, Codec: inv.codec}, nil
	}
}

// Addr is where the listener is bound.
func (l *Listener) Addr() net.Addr { return l.ln.Addr() }

// Close stops accepting.
func (l *Listener) Close() error { return l.ln.Close() }

// Dial connects to an offer and presents its token. tlsCfg carries the
// caller's bubble certificate; nil is plain TCP, for tests only.
func Dial(ctx context.Context, o Offer, tlsCfg *tls.Config) (net.Conn, error) {
	addr := net.JoinHostPort(o.Host, strconv.Itoa(o.Port))
	var c net.Conn
	var err error
	if tlsCfg != nil {
		c, err = (&tls.Dialer{Config: tlsCfg}).DialContext(ctx, "tcp", addr)
	} else {
		c, err = (&net.Dialer{}).DialContext(ctx, "tcp", addr)
	}
	if err != nil {
		return nil, err
	}
	if dl, ok := ctx.Deadline(); ok {
		c.SetDeadline(dl)
	}
	if _, err := c.Write([]byte(o.Token + "\n")); err != nil {
		c.Close()
		return nil, err
	}
	ans, err := readLine(c)
	if err != nil {
		c.Close()
		return nil, err
	}
	if ans != "OK" {
		c.Close()
		return nil, ErrRefused
	}
	c.SetDeadline(time.Time{})
	return c, nil
}

// readLine reads up to a newline one byte at a time, so nothing after the
// handshake is consumed from the stream.
func readLine(c net.Conn) (string, error) {
	var buf [80]byte
	for n := 0; n < len(buf); n++ {
		if _, err := c.Read(buf[n : n+1]); err != nil {
			return "", err
		}
		if buf[n] == '\n' {
			return string(buf[:n]), nil
		}
	}
	return "", fmt.Errorf("stream: handshake line too long")
}

func validToken(s string) bool {
	if len(s) != 32 {
		return false
	}
	_, err := hex.DecodeString(s)
	return err == nil
}
