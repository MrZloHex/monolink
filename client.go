package monolink

import (
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"log"
	"net"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gorilla/websocket"
)

// HandlerFunc processes an incoming message. Use req.Reply to respond via the hub.
type HandlerFunc func(req *Request)

// maxHandlers bounds concurrent request execution.
const maxHandlers = 64

type Option func(*Client)

func WithReconnect(interval time.Duration) Option {
	return func(c *Client) { c.reconnectInterval = interval }
}

func WithLogger(l *log.Logger) Option {
	return func(c *Client) { c.log = l }
}

func WithDialTimeout(d time.Duration) Option {
	return func(c *Client) { c.dialTimeout = d }
}

// WithTLS sets the wss:// TLS config, cloned on each dial.
func WithTLS(cfg *tls.Config) Option {
	return func(c *Client) { c.tlsConfig = cfg }
}

// WithOnConnect runs after each connection on a separate goroutine; requests are safe.
func WithOnConnect(fn func(*Client)) Option {
	return func(c *Client) { c.onConnect = fn }
}

// WithDialect selects outgoing V1 (default) or V2; replies echo the request dialect.
func WithDialect(v int) Option {
	return func(c *Client) { c.dialect = v }
}

// WithInbox enables a buffered inbox; full buffers drop incoming messages.
func WithInbox(size int) Option {
	return func(c *Client) { c.inbox = make(chan Message, size) }
}

// Client manages the hub WebSocket, reconnection, and message dispatch.
type Client struct {
	nodeID string
	url    string

	tlsConfig *tls.Config

	reconnectInterval time.Duration
	dialTimeout       time.Duration
	pingEvery         time.Duration // how often the hub is pinged
	readWait          time.Duration // how long the hub may be silent, pongs included
	writeWait         time.Duration // how long one frame may take to go out
	log               *log.Logger
	onConnect         func(*Client)

	conn   *websocket.Conn
	connMu sync.Mutex

	handlers  map[string]HandlerFunc
	handlerMu sync.RWMutex
	slots     chan struct{} // one per handler running; when full, a request is told BUSY

	inbox chan Message

	dialect int
	actor   string // the person signed in at this panel, if any
	actorMu sync.RWMutex

	hooks   []func(*Client) // run after every connect, after onConnect
	hooksMu sync.Mutex

	pending   map[string]*waiter   // outstanding Requests, by id
	late      map[string]time.Time // Requests given up on, by id: when
	pendingMu sync.Mutex
	idSeq     atomic.Uint64

	done      chan struct{}
	wg        sync.WaitGroup
	closeOnce sync.Once
	closeErr  error
}

// New creates a hub client. nodeID is uppercased and used as the wire FROM field.
func New(nodeID, url string, opts ...Option) *Client {
	c := &Client{
		nodeID:            strings.ToUpper(nodeID),
		url:               url,
		reconnectInterval: 3 * time.Second,
		dialTimeout:       5 * time.Second,
		pingEvery:         30 * time.Second,
		readWait:          75 * time.Second,
		writeWait:         10 * time.Second,
		log:               log.Default(),
		handlers:          make(map[string]HandlerFunc),
		slots:             make(chan struct{}, maxHandlers),
		done:              make(chan struct{}),
		dialect:           V1,
		pending:           make(map[string]*waiter),
		late:              make(map[string]time.Time),
	}
	c.idSeq.Store(seedID())
	for _, o := range opts {
		o(c)
	}
	return c
}

func (c *Client) NodeID() string { return c.nodeID }

func (c *Client) Connected() bool {
	c.connMu.Lock()
	ok := c.conn != nil
	c.connMu.Unlock()
	return ok
}

func (c *Client) Inbox() <-chan Message { return c.inbox }

// Handle registers a handler for incoming VERB. Use "*" for catch-all.
func (c *Client) Handle(verb string, fn HandlerFunc) {
	c.handlerMu.Lock()
	c.handlers[strings.ToUpper(verb)] = fn
	c.handlerMu.Unlock()
}

// Connect dials the hub and starts the read loop. Returns after the first successful handshake or ctx cancel.
func (c *Client) Connect(ctx context.Context) error {
	if err := c.dial(ctx); err != nil {
		return fmt.Errorf("initial connection: %w", err)
	}
	c.wg.Add(1)
	go c.readLoop()
	go c.connected()
	return nil
}

// Close stops the connection and read loop, then closes the inbox. It is idempotent.
func (c *Client) Close() error {
	c.closeOnce.Do(func() {
		close(c.done)
		c.connMu.Lock()
		if c.conn != nil {
			c.closeErr = c.conn.Close()
			c.conn = nil
		}
		c.connMu.Unlock()
		c.wg.Wait()
		if c.inbox != nil {
			close(c.inbox)
		}
	})
	return c.closeErr
}

// Send uses the configured dialect: raw field joining in V1, escaping in V2.
func (c *Client) Send(to, verb, noun string, args ...string) error {
	if c.dialect != V2 {
		return c.writeRaw(Encode(to, verb, noun, c.nodeID, args...))
	}
	return c.SendMessage(Message{Version: V2, ID: c.NewID(), From: c.Address(),
		To: to, Verb: verb, Noun: noun, Args: args})
}

// SendMessage validates and sends m in its dialect; From defaults to this node.
func (c *Client) SendMessage(m Message) error {
	if m.From == "" {
		m.From = c.nodeID
	}
	wire, err := m.Marshal()
	if err != nil {
		return err
	}
	return c.writeRaw(wire)
}

// SendRaw writes a pre-encoded wire string.
func (c *Client) SendRaw(wire string) error {
	return c.writeRaw(wire)
}

// writeRaw sends one frame, and gives up after writeWait: a hub that stops
// reading must not hold the sender, nor everyone waiting behind it on
// connMu, nor Close.
func (c *Client) writeRaw(wire string) error {
	c.connMu.Lock()
	defer c.connMu.Unlock()
	if c.conn == nil {
		return fmt.Errorf("not connected")
	}
	c.conn.SetWriteDeadline(time.Now().Add(c.writeWait))
	if err := c.conn.WriteMessage(websocket.TextMessage, []byte(wire)); err != nil {
		// A connection that failed a write takes no more: part of a frame
		// may have gone. Closing it has the read loop dial again.
		c.conn.Close()
		c.conn = nil
		return err
	}
	return nil
}

func (c *Client) dial(ctx context.Context) error {
	dialer := websocket.Dialer{HandshakeTimeout: c.dialTimeout}
	if c.tlsConfig != nil {
		dialer.TLSClientConfig = c.tlsConfig.Clone()
	}
	conn, _, err := dialer.DialContext(ctx, c.url, nil)
	if err != nil {
		return err
	}
	// Bound incoming allocation even if the peer ignores protocol limits.
	conn.SetReadLimit(MaxFrame + 64)
	// A hub that has gone quiet — not even answering pings — is gone: every
	// frame, ping and pong moves the read deadline on.
	alive := func() { conn.SetReadDeadline(time.Now().Add(c.readWait)) }
	conn.SetPongHandler(func(string) error { alive(); return nil })
	conn.SetPingHandler(func(data string) error {
		alive()
		err := conn.WriteControl(websocket.PongMessage, []byte(data), time.Now().Add(c.writeWait))
		var ne net.Error
		if errors.Is(err, websocket.ErrCloseSent) || errors.As(err, &ne) {
			return nil // as gorilla's own handler: the read loop sees what broke
		}
		return err
	})

	// Do not retain a connection after Close.
	c.connMu.Lock()
	select {
	case <-c.done:
		c.connMu.Unlock()
		conn.Close()
		return fmt.Errorf("monolink: client closed")
	default:
	}
	c.conn = conn
	c.connMu.Unlock()
	go c.pinger(conn)
	return nil
}

// pinger pings the hub on conn until it closes, so that a hub gone silent is
// told from one with nothing to say.
func (c *Client) pinger(conn *websocket.Conn) {
	t := time.NewTicker(c.pingEvery)
	defer t.Stop()
	for {
		select {
		case <-c.done:
			return
		case <-t.C:
			if conn.WriteControl(websocket.PingMessage, nil, time.Now().Add(c.writeWait)) != nil {
				return
			}
		}
	}
}

// drop forgets conn, if it is still the connection, and closes it.
func (c *Client) drop(conn *websocket.Conn) {
	c.connMu.Lock()
	if c.conn == conn {
		c.conn = nil
	}
	c.connMu.Unlock()
	conn.Close()
}

// connected runs hooks in order while the read loop handles their replies.
func (c *Client) connected() {
	if c.onConnect != nil {
		c.onConnect(c)
	}
	c.hooksMu.Lock()
	hooks := make([]func(*Client), len(c.hooks))
	copy(hooks, c.hooks)
	c.hooksMu.Unlock()
	for _, h := range hooks {
		h(c)
	}
}

// OnConnect adds a hook for each connection; register it before Connect to avoid missing one.
func (c *Client) OnConnect(fn func(*Client)) {
	c.hooksMu.Lock()
	c.hooks = append(c.hooks, fn)
	c.hooksMu.Unlock()
}

// catchAll is the handler registered for "*", if any.
func (c *Client) catchAll() HandlerFunc {
	c.handlerMu.RLock()
	defer c.handlerMu.RUnlock()
	return c.handlers["*"]
}

func (c *Client) readLoop() {
	defer c.wg.Done()

	for {
		select {
		case <-c.done:
			return
		default:
		}

		c.connMu.Lock()
		conn := c.conn
		c.connMu.Unlock()
		if conn == nil {
			if !c.tryReconnect() {
				return
			}
			continue
		}

		conn.SetReadDeadline(time.Now().Add(c.readWait))
		_, data, err := conn.ReadMessage()
		if err != nil {
			select {
			case <-c.done:
				return
			default:
			}
			// A hub that closes cleanly — restarting, or a proxy going away —
			// is dialled again as one that broke: the client is not done.
			if websocket.IsCloseError(err, websocket.CloseNormalClosure, websocket.CloseGoingAway) {
				c.log.Printf("[%s] connection closed by the hub", c.nodeID)
			} else {
				c.log.Printf("[%s] read error: %v", c.nodeID, err)
			}
			c.drop(conn)
			if !c.tryReconnect() {
				return
			}
			continue
		}

		raw := strings.TrimSpace(string(data))
		if raw == "" {
			continue
		}

		msg, err := Parse(raw)
		if err != nil {
			c.log.Printf("[%s] %v", c.nodeID, err)
			continue
		}

		c.dispatch(msg)
	}
}

func (c *Client) tryReconnect() bool {
	if c.reconnectInterval <= 0 {
		return false
	}

	for {
		select {
		case <-c.done:
			return false
		case <-time.After(c.reconnectInterval):
		}

		c.log.Printf("[%s] reconnecting to %s ...", c.nodeID, c.url)
		ctx, cancel := context.WithTimeout(context.Background(), c.dialTimeout)
		err := c.dial(ctx)
		cancel()
		if err == nil {
			c.log.Printf("[%s] reconnected", c.nodeID)
			go c.connected()
			return true
		}
		c.log.Printf("[%s] reconnect failed: %v", c.nodeID, err)
	}
}

func (c *Client) dispatch(msg Message) {
	// Deliver pending replies before inbox or handler dispatch.
	if c.deliverReply(msg) {
		return
	}
	if c.inbox != nil {
		select {
		case c.inbox <- msg:
		default:
			// Do not log frame arguments: they may contain credentials or private data.
			c.log.Printf("[%s] inbox full, dropping %s %s from %s", c.nodeID, msg.Verb, msg.Noun, msg.From)
		}
	}

	verb := strings.ToUpper(msg.Verb)

	c.handlerMu.RLock()
	fn, ok := c.handlers[verb]
	if !ok {
		fn, ok = c.handlers["*"]
	}
	c.handlerMu.RUnlock()

	if !ok {
		return
	}
	select {
	case c.slots <- struct{}{}:
		go func() {
			defer func() { <-c.slots }()
			fn(&Request{Msg: msg, client: c})
		}()
	default:
		c.overloaded(msg)
	}
}

// overloaded replies BUSY to requests and drops other messages.
func (c *Client) overloaded(msg Message) {
	switch msg.Verb {
	case VerbOK, VerbErr, VerbPong, VerbPub, VerbReg, VerbFire:
	default:
		if msg.Version == V2 && nodeOf(msg.To) == c.nodeID {
			(&Request{Msg: msg, client: c}).Reply(VerbErr, CodeBusy, "too many requests at once")
			return
		}
	}
	c.log.Printf("[%s] every handler busy, dropping %s %s from %s", c.nodeID, msg.Verb, msg.Noun, msg.From)
}
