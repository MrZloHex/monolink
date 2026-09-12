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

type testBus struct {
	URL string

	mu      sync.Mutex
	clients map[*websocket.Conn]bool
	frames  []string // everything relayed, for assertions
	dialled int      // connections ever accepted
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
		b.dialled++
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

func (b *testBus) conns() int {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.dialled
}

// closeAll ends every connection as a hub going down cleanly does: a close
// frame, which the client answers, and nothing more.
func (b *testBus) closeAll() {
	b.mu.Lock()
	defer b.mu.Unlock()
	for c := range b.clients {
		c.WriteControl(websocket.CloseMessage, websocket.FormatCloseMessage(websocket.CloseGoingAway, "restarting"), time.Now().Add(time.Second))
	}
}

func (b *testBus) relayed() []string {
	b.mu.Lock()
	defer b.mu.Unlock()
	return append([]string(nil), b.frames...)
}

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
