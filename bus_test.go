package monolink

import (
	"io"
	"log"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

// testBus is an in-process concentrator: it relays every frame to every
// other client and understands none of them, exactly like the real one.
type testBus struct {
	URL string

	mu      sync.Mutex
	clients map[*websocket.Conn]bool
	frames  []string // everything relayed, for assertions
}

func newTestBus(t *testing.T) *testBus {
	t.Helper()
	b := &testBus{clients: map[*websocket.Conn]bool{}}
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		b.mu.Lock()
		b.clients[c] = true
		b.mu.Unlock()
		defer func() {
			b.mu.Lock()
			delete(b.clients, c)
			b.mu.Unlock()
			c.Close()
		}()
		for {
			mt, data, err := c.ReadMessage()
			if err != nil {
				return
			}
			b.mu.Lock()
			b.frames = append(b.frames, string(data))
			for o := range b.clients {
				if o != c {
					o.WriteMessage(mt, data)
				}
			}
			b.mu.Unlock()
		}
	}))
	t.Cleanup(srv.Close)
	b.URL = "ws" + strings.TrimPrefix(srv.URL, "http")
	return b
}

// waitClients blocks until n clients are attached, so a test does not send
// before its peer is listening.
func (b *testBus) waitClients(t *testing.T, n int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		b.mu.Lock()
		got := len(b.clients)
		b.mu.Unlock()
		if got >= n {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("bus has fewer than %d clients", n)
}

func (b *testBus) relayed() []string {
	b.mu.Lock()
	defer b.mu.Unlock()
	return append([]string(nil), b.frames...)
}

// join connects a node to the bus and closes it when the test ends.
func (b *testBus) join(t *testing.T, node string, opts ...Option) *Client {
	t.Helper()
	opts = append([]Option{
		WithReconnect(0),
		WithLogger(log.New(io.Discard, "", 0)),
	}, opts...)
	c := New(node, b.URL, opts...)
	if err := c.Connect(t.Context()); err != nil {
		t.Fatalf("%s: %v", node, err)
	}
	t.Cleanup(func() { c.Close() })
	return c
}
