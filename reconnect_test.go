package monolink

import (
	"io"
	"log"
	"net/http"
	"net/http/httptest"
	"slices"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

// A hub that closes cleanly is dialled again, and one that stops reading or
// answering holds nobody for long (marshal's second review, W03).

func waitFor(t *testing.T, what string, ok func() bool) {
	t.Helper()
	deadline := time.Now().Add(3 * time.Second)
	for !ok() {
		if time.Now().After(deadline) {
			t.Fatalf("never: %s", what)
		}
		time.Sleep(5 * time.Millisecond)
	}
}

func TestACleanCloseIsDialledAgain(t *testing.T) {
	b := newTestBus(t)
	c := b.join(t, "ACHTUNG", WithReconnect(20*time.Millisecond))
	b.waitClients(t, 1)
	b.closeAll()
	waitFor(t, "a second connection", func() bool { return b.conns() >= 2 })
	waitFor(t, "a frame through it", func() bool {
		c.Send("ALL", "PING", "PING") // until the new connection is up
		return slices.ContainsFunc(b.relayed(), func(f string) bool { return strings.Contains(f, ":ALL:PING:") })
	})
}

func TestACleanCloseWithoutReconnectIsNotConnected(t *testing.T) {
	b := newTestBus(t)
	c := b.join(t, "ACHTUNG")
	b.waitClients(t, 1)
	b.closeAll()
	waitFor(t, "not connected", func() bool { return !c.Connected() })
	if err := c.Send("ALL", "PING", "PING"); err == nil {
		t.Fatal("sent on a closed connection")
	}
}

// silentHub takes connections, then neither reads nor answers: a hub hung,
// or a path that stopped carrying anything.
func silentHub(t *testing.T) (string, *atomic.Int32) {
	t.Helper()
	var conns atomic.Int32
	stop := make(chan struct{})
	up := websocket.Upgrader{}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		conns.Add(1)
		<-stop
		c.Close()
	}))
	t.Cleanup(srv.Close)
	t.Cleanup(func() { close(stop) }) // first: srv.Close waits for the handlers
	return "ws" + strings.TrimPrefix(srv.URL, "http"), &conns
}

func silentClient(t *testing.T, url string, set func(*Client), opts ...Option) *Client {
	t.Helper()
	c := New("ACHTUNG", url, append([]Option{WithReconnect(0), WithLogger(log.New(io.Discard, "", 0))}, opts...)...)
	set(c)
	if err := c.Connect(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c
}

func TestAHubThatStopsAnsweringIsLeft(t *testing.T) {
	url, conns := silentHub(t)
	silentClient(t, url, func(c *Client) { c.pingEvery, c.readWait = 20*time.Millisecond, 150*time.Millisecond },
		WithReconnect(20*time.Millisecond))
	waitFor(t, "the silent connection given up and dialled again", func() bool { return conns.Load() >= 2 })
}

func TestAWriteToAHubThatStopsReadingGivesUp(t *testing.T) {
	url, _ := silentHub(t)
	c := silentClient(t, url, func(c *Client) { c.writeWait = 200 * time.Millisecond })
	frame := strings.Repeat("x", MaxFrame)
	start := time.Now()
	for {
		t0 := time.Now()
		if err := c.SendRaw(frame); err != nil {
			if d := time.Since(t0); d > 2*time.Second {
				t.Fatalf("a write held on for %v", d)
			}
			break
		}
		if time.Since(start) > 30*time.Second {
			t.Fatal("the connection's buffers never filled")
		}
	}
	if c.Connected() {
		t.Fatal("still connected after a write failed")
	}
}
