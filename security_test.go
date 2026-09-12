package monolink

import (
	"context"
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestSecureTLSRefusesAnythingLess(t *testing.T) {
	for _, c := range []struct{ url, cert, key, ca string }{
		{"ws://127.0.0.1:8443", "c", "k", "ca"},
		{"https://127.0.0.1:8443", "c", "k", "ca"},
		{"wss://127.0.0.1:8443", "", "k", "ca"},
		{"wss://127.0.0.1:8443", "c", "", "ca"},
		{"wss://127.0.0.1:8443", "c", "k", ""},
	} {
		if _, err := SecureTLS(c.url, c.cert, c.key, c.ca); err == nil {
			t.Errorf("%+v accepted", c)
		}
	}
}

func TestALateAnswerIsNobodys(t *testing.T) {
	bus := newTestBus(t)
	slow := bus.join(t, "SLOW", WithDialect(V2))
	slow.Handle(VerbGet, func(req *Request) {
		time.Sleep(300 * time.Millisecond)
		req.Reply(VerbOK, "SESSION", "a-token")
	})
	panel := bus.join(t, "MONOVIEW", WithDialect(V2), WithInbox(8))
	bus.waitClients(t, 2)

	ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
	defer cancel()
	if _, err := panel.Request(ctx, "SLOW", VerbGet, "SESSION"); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("got %v", err)
	}
	deadline := time.After(time.Second)
	for {
		select {
		case m := <-panel.Inbox():
			if m.Verb == VerbOK {
				t.Fatalf("the late answer reached the inbox: %s %s", m.Verb, m.Noun)
			}
		case <-deadline:
			return
		}
	}
}

func TestHandlersAreBoundedAndTheRestAreToldBusy(t *testing.T) {
	bus := newTestBus(t)
	slow := bus.join(t, "SLOW", WithDialect(V2))
	release := make(chan struct{})
	var once sync.Once
	free := func() { once.Do(func() { close(release) }) }
	t.Cleanup(free)
	var running atomic.Int32
	slow.Handle(VerbDo, func(req *Request) {
		running.Add(1)
		<-release
		req.Reply(VerbOK, "WORK")
	})
	panel := bus.join(t, "MONOVIEW", WithDialect(V2), WithInbox(2*maxHandlers))
	bus.waitClients(t, 2)

	for range maxHandlers + 1 {
		if err := panel.SendMessage(Message{Version: V2, ID: panel.NewID(), To: "SLOW", Verb: VerbDo, Noun: "WORK"}); err != nil {
			t.Fatal(err)
		}
	}
	busy, ok := 0, 0
	deadline := time.After(3 * time.Second)
	for busy == 0 {
		select {
		case m := <-panel.Inbox():
			if m.Verb == VerbErr && m.Noun == CodeBusy {
				busy++
			}
		case <-deadline:
			t.Fatalf("no BUSY; %d handlers running", running.Load())
		}
	}
	if n := running.Load(); n > maxHandlers {
		t.Fatalf("%d handlers running, at most %d may", n, maxHandlers)
	}

	free()
	for ok < maxHandlers {
		select {
		case m := <-panel.Inbox():
			if m.Verb == VerbOK {
				ok++
			}
		case <-deadline:
			t.Fatalf("%d of %d held requests answered once released", ok, maxHandlers)
		}
	}
}

func TestCloseTwiceIsHarmless(t *testing.T) {
	bus := newTestBus(t)
	c := bus.join(t, "ACHTUNG", WithInbox(4))
	c.Close()
	c.Close()
}

func TestAStrCarriesNoControlCharacters(t *testing.T) {
	for _, v := range []string{"\x1b]52;c;aGk=\x07", "a\nb", "a\rb", "\x7f", "\x00"} {
		if _, err := Str(0).Check(v); err == nil {
			t.Errorf("%q accepted", v)
		}
	}
	if _, err := Str(0).Check("kitchen: 21°C | ok"); err != nil {
		t.Errorf("plain text refused: %v", err)
	}
}
