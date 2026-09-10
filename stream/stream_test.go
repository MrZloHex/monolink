package stream

import (
	"context"
	"errors"
	"io"
	"testing"
	"time"

	"github.com/MrZloHex/monolink"
)

func listen(t *testing.T) *Listener {
	t.Helper()
	l, err := Listen("127.0.0.1:0", "127.0.0.1", nil)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })
	return l
}

// echo accepts connections and echoes them, reporting each accepted Conn.
func echo(l *Listener) <-chan *Conn {
	got := make(chan *Conn, 4)
	go func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			got <- c
			go io.Copy(c, c)
		}
	}()
	return got
}

func TestOfferDialAccept(t *testing.T) {
	l := listen(t)
	accepted := echo(l)
	o, err := l.Offer("AUDIO", "opus", time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	c, err := Dial(ctx, o, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	c.Write([]byte("ding dong"))
	buf := make([]byte, 9)
	if _, err := io.ReadFull(c, buf); err != nil || string(buf) != "ding dong" {
		t.Fatalf("read %q, %v", buf, err)
	}
	if s := <-accepted; s.Kind != "AUDIO" || s.Codec != "opus" || s.Token != o.Token {
		t.Fatalf("accepted %+v", s)
	}
}

func TestTokenIsSingleUse(t *testing.T) {
	l := listen(t)
	echo(l)
	o, _ := l.Offer("AUDIO", "opus", time.Minute)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	c, err := Dial(ctx, o, nil)
	if err != nil {
		t.Fatal(err)
	}
	c.Close()
	if _, err := Dial(ctx, o, nil); !errors.Is(err, ErrRefused) {
		t.Fatalf("a used token was accepted again: %v", err)
	}
}

func TestExpiredAndRevokedTokensAreRefused(t *testing.T) {
	l := listen(t)
	echo(l)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()

	old, _ := l.Offer("VIDEO", "h264", 10*time.Millisecond)
	time.Sleep(30 * time.Millisecond)
	if _, err := Dial(ctx, old, nil); !errors.Is(err, ErrRefused) {
		t.Fatalf("expired token: %v", err)
	}

	gone, _ := l.Offer("VIDEO", "h264", time.Minute)
	l.Revoke(gone.Token)
	if _, err := Dial(ctx, gone, nil); !errors.Is(err, ErrRefused) {
		t.Fatalf("revoked token: %v", err)
	}

	forged := gone
	forged.Token = "00000000000000000000000000000000"
	if _, err := Dial(ctx, forged, nil); !errors.Is(err, ErrRefused) {
		t.Fatalf("forged token: %v", err)
	}
}

// The offer crosses the control plane as an ordinary OK:STREAM reply.
func TestOfferCrossesTheBus(t *testing.T) {
	l := listen(t)
	o, _ := l.Offer("AUDIO", "opus", time.Minute)
	wire, err := monolink.Message{Version: monolink.V2, ID: "s1", From: "DOMOFON", To: "MONOWEB.dasha",
		Verb: monolink.VerbOK, Noun: NounStream, Args: o.Args()}.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	m, err := monolink.Parse(wire)
	if err != nil {
		t.Fatal(err)
	}
	back, err := ParseOffer(m)
	if err != nil || back != o {
		t.Fatalf("offer %+v came back as %+v, %v", o, back, err)
	}
	if _, err := ParseOffer(monolink.Message{Verb: monolink.VerbOK, Noun: NounStream, Args: []string{"h", "0", "t", "c"}}); err == nil {
		t.Fatal("accepted a malformed offer")
	}
}
