package monolink

import (
	"fmt"
	"io"
	"log"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

// fakeNode is a hand-driven peer on the test bus: it reads what others send and
// writes whatever frames a test wants, valid or not.
type fakeNode struct {
	t    *testing.T
	conn *websocket.Conn
	in   chan string
}

func (b *testBus) fake(t *testing.T) *fakeNode {
	t.Helper()
	conn, _, err := websocket.DefaultDialer.Dial(b.URL, nil)
	if err != nil {
		t.Fatal(err)
	}
	f := &fakeNode{t: t, conn: conn, in: make(chan string, 1024)}
	go func() {
		for {
			_, data, err := conn.ReadMessage()
			if err != nil {
				close(f.in)
				return
			}
			f.in <- string(data)
		}
	}()
	t.Cleanup(func() { conn.Close() })
	return f
}

func (f *fakeNode) send(frames ...string) {
	f.t.Helper()
	for _, fr := range frames {
		if err := f.conn.WriteMessage(websocket.TextMessage, []byte(fr)); err != nil {
			f.t.Fatal(err)
		}
	}
}

// next waits for a frame addressed to `to` (any if empty), skipping the rest.
func (f *fakeNode) next(to string) Message {
	f.t.Helper()
	deadline := time.After(3 * time.Second)
	for {
		select {
		case fr, ok := <-f.in:
			if !ok {
				f.t.Fatal("fake node connection closed")
			}
			m, err := Parse(fr)
			if err != nil {
				continue
			}
			if to == "" || nodeOf(m.To) == to {
				return m
			}
		case <-deadline:
			f.t.Fatalf("fake node saw no frame to %q", to)
		}
	}
}

// wire builds a v2 frame text: reply(id, "SRV", "ME", "MORE", "X", "1", "a").
func wire(id, from, to, verb, noun string, args ...string) string {
	f := []string{"2", id, from, to, verb, noun}
	for _, a := range args {
		f = append(f, Escape(a))
	}
	return strings.Join(f, ":")
}

func quiet() Option { return WithLogger(log.New(io.Discard, "", 0)) }

// drainInbox returns what reached the inbox within d.
func drainInbox(c *Client, d time.Duration) []Message {
	var got []Message
	end := time.After(d)
	for {
		select {
		case m := <-c.Inbox():
			got = append(got, m)
		case <-end:
			return got
		}
	}
}

func mustf(t *testing.T, err error, format string, a ...any) {
	t.Helper()
	if err != nil {
		t.Fatalf("%s: %v", fmt.Sprintf(format, a...), err)
	}
}
