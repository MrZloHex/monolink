//go:build cgo

package monolink

import (
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"log"
	"net"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gorilla/websocket"
)

// HandlerFunc processes an incoming message. Use req.Reply to respond via the hub.
type HandlerFunc func(req *Request)

const (
	// maxHandlers bounds the handlers running at once: one per sender with
	// work, since a sender's frames are handled in order.
	maxHandlers = 64
	// maxQueued is how many frames of one sender wait behind the one being
	// handled; past it a request is answered ERR:BUSY and the rest dropped.
	maxQueued = 32
)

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

// WithDialect is kept so that code written for the two dialects compiles.
//
// Deprecated: there is one dialect, v2. WithDialect(V2) does nothing;
// WithDialect(V1) makes the client refuse to Connect, with ErrV1Removed.
func WithDialect(v int) Option {
	return func(c *Client) {
		if v != V2 && v != 0 {
			c.optErr = ErrV1Removed
		}
	}
}

// WithWindow sets how many requests the client keeps in flight (default
// DefaultWindow, 16). One more is refused at once with ERR:BUSY (ErrWindowFull).
func WithWindow(n int) Option {
	return func(c *Client) { c.window = n }
}

// WithRequestTimeout sets how long a Request waits for each frame of an answer
// when its context has no earlier deadline (default one minute).
func WithRequestTimeout(d time.Duration) Option {
	return func(c *Client) { c.requestTimeout = d }
}

// WithMaxFrame sets the longest frame this client accepts, as declared in
// REG:NODE (MinFrameDecl..MaxFrame; default MaxFrame). NewNode sets it from NodeInfo.
func WithMaxFrame(n int) Option {
	return func(c *Client) { c.setMaxFrame(n) }
}

// WithInbox enables a buffered inbox; full buffers drop incoming messages.
func WithInbox(size int) Option {
	return func(c *Client) { c.inbox = make(chan Message, size) }
}

// Client manages the hub WebSocket, reconnection, and message dispatch.
//
// Incoming frames are handled in the order they arrive from each sender: a
// sender's frames go through one handler at a time, different senders'
// concurrently (at most maxHandlers at once). A handler that blocks holds
// that sender's later frames behind it, and two nodes whose handlers each
// Request the other wait out their timeouts. Answers to this client's own
// requests are matched on the read loop, never by a handler, so a handler may
// make Requests freely.
type Client struct {
	nodeID string
	url    string

	tlsConfig *tls.Config

	reconnectInterval time.Duration
	dialTimeout       time.Duration
	pingEvery         time.Duration // how often the hub is pinged
	readWait          time.Duration // how long the hub may be silent, pongs included
	writeWait         time.Duration // how long one frame may take to go out
	requestTimeout    time.Duration // how long a request waits for a frame of its answer
	window            int
	log               *log.Logger
	onConnect         func(*Client)

	optErr  error // an option that cannot be honoured, reported by Connect
	initErr error

	conn   *websocket.Conn
	connMu sync.Mutex

	handlers  map[string]HandlerFunc
	handlerMu sync.RWMutex

	queues   map[string]*senderQueue // senders with a handler running or waiting
	queuesMu sync.Mutex

	inbox chan Message

	maxFrame atomic.Int32 // the longest frame accepted
	peers    peerLimits

	actor   string // the person signed in at this panel, if any
	actorMu sync.RWMutex

	hooks   []func(*Client) // run after every connect, after onConnect
	hooksMu sync.Mutex

	tab         *reqTable
	janitorOnce sync.Once
	idSeq       atomic.Uint64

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
		requestTimeout:    time.Minute,
		window:            DefaultWindow,
		log:               log.Default(),
		handlers:          make(map[string]HandlerFunc),
		queues:            make(map[string]*senderQueue),
		done:              make(chan struct{}),
	}
	c.maxFrame.Store(MaxFrame)
	c.idSeq.Store(seedID())
	for _, o := range opts {
		o(c)
	}
	c.initErr = c.optErr
	if c.initErr == nil {
		if tab, err := newReqTable(c.nodeID, c.window); err != nil {
			c.initErr = fmt.Errorf("monolink: node %q: %w", c.nodeID, err)
		} else {
			c.tab = tab
			// Backstop: the table's C memory is freed when a Client that was
			// never Closed is collected. The table does not refer back to the
			// Client (the janitor holds the table alone), so this can happen.
			runtime.AddCleanup(c, (*reqTable).close, tab)
		}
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

// RequestStats counts the request table's work: requests in flight, what it
// remembers to drop, and what it had to forget early or void.
func (c *Client) RequestStats() RequestStats {
	if c.tab == nil {
		return RequestStats{}
	}
	return c.tab.stats()
}

func (c *Client) setMaxFrame(n int) {
	if n >= MinFrameDecl && n <= MaxFrame {
		c.maxFrame.Store(int32(n))
	}
}

// Handle registers a handler for incoming VERB. Use "*" for catch-all.
func (c *Client) Handle(verb string, fn HandlerFunc) {
	c.handlerMu.Lock()
	c.handlers[strings.ToUpper(verb)] = fn
	c.handlerMu.Unlock()
}

// Connect dials the hub and starts the read loop. Returns after the first successful handshake or ctx cancel.
func (c *Client) Connect(ctx context.Context) error {
	if c.initErr != nil {
		return c.initErr
	}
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
		if c.tab != nil {
			c.tab.close()
		}
	})
	return c.closeErr
}

// Send sends a message of this node (or its actor) to `to`, under a fresh id.
func (c *Client) Send(to, verb, noun string, args ...string) error {
	return c.SendMessage(Message{Version: V2, ID: c.NewID(), From: c.Address(),
		To: to, Verb: verb, Noun: noun, Args: args})
}

// SendMessage validates and sends m; From defaults to this node. A frame is
// held to the receiver's declared limit when it is known (see SetPeerMaxFrame),
// else to MaxFrame, and is never truncated: one over the limit is an error.
func (c *Client) SendMessage(m Message) error {
	if c.initErr != nil {
		return c.initErr
	}
	if m.From == "" {
		m.From = c.nodeID
	}
	wire, err := m.MarshalWith(ParseOptions{MaxFrame: c.limitFor(m.To)})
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
		c.handleFrame(data)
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

func isReplyVerb(v string) bool {
	return v == VerbOK || v == VerbErr || v == VerbMore || v == VerbEnd
}

// handleFrame takes one frame off the wire, on the read loop: parse it with
// the core, give a reply to the request waiting for it, or pass the rest on.
func (c *Client) handleFrame(data []byte) {
	if len(data) == 0 {
		return
	}
	msg, err := decodeBytes(data, ParseOptions{MaxFrame: int(c.maxFrame.Load())})
	if err != nil {
		// never the frame: it may hold credentials
		c.log.Printf("[%s] frame refused: %s", c.nodeID, StatusOf(err))
		return
	}
	if isReplyVerb(msg.Verb) && c.tab != nil {
		r := c.tab.feed(data)
		switch r.kind {
		case matchStray:
			c.log.Printf("[%s] %s from %s names a request sent to another node: dropped", c.nodeID, msg.Verb, msg.From)
			return
		case matchSuppress:
			return // the answer to a request given up on, or already answered: nobody's
		case matchProgress:
			if r.w != nil {
				r.w.deliver(replyEvent{kind: evPart, msg: msg})
			}
			return
		case matchDone:
			if r.w != nil {
				k := evSingle
				switch r.event {
				case seEnd:
					k = evEnd
				case seError:
					k = evErr
				}
				r.w.deliver(replyEvent{kind: k, msg: msg})
			}
			return
		case matchVoid:
			if r.w != nil {
				r.w.deliver(replyEvent{kind: evVoid, msg: msg, vio: r.vio})
			}
			return
		}
		// matchNone: a reply to nothing this client asked. It is not for the
		// table; a relay (portal) or an inbox consumer may own it.
	}
	if msg.Verb == VerbReg && msg.Noun == "NODE" {
		c.learnLimit(msg, data)
	}
	c.dispatch(msg)
}

// dispatch hands a message to the inbox and to its handler.
func (c *Client) dispatch(msg Message) {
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
	if !c.enqueue(msg, fn) {
		c.overloaded(msg)
	}
}

// overloaded replies BUSY to requests and drops other messages.
func (c *Client) overloaded(msg Message) {
	switch msg.Verb {
	case VerbOK, VerbErr, VerbMore, VerbEnd, VerbPong, VerbPub, VerbReg, VerbFire:
	default:
		if nodeOf(msg.To) == c.nodeID {
			(&Request{Msg: msg, client: c}).Reply(VerbErr, CodeBusy, "too many requests at once")
			return
		}
	}
	c.log.Printf("[%s] every handler busy, dropping %s %s from %s", c.nodeID, msg.Verb, msg.Noun, msg.From)
}

// startJanitor starts the one goroutine that times requests out. It runs from
// the first request until Close.
func (c *Client) startJanitor() {
	c.janitorOnce.Do(func() { go janitor(c.tab) })
}

// janitor holds the table alone, never the Client, so that an abandoned
// Client can be collected (and its table freed) while it runs; it ends when
// the table closes.
func janitor(tab *reqTable) {
	timer := time.NewTimer(time.Hour)
	defer timer.Stop()
	for {
		d, ok := tab.untilNext()
		if !ok {
			d = time.Hour // nothing waits: sleep until a request wakes us
		}
		timer.Reset(d)
		select {
		case <-tab.quit:
			return
		case <-tab.wake:
		case <-timer.C:
		}
		for _, w := range tab.expire() {
			w.deliver(replyEvent{kind: evTimeout})
		}
	}
}
