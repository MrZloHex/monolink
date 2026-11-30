//go:build cgo

package monolink

import (
	"errors"
	"math"
	"runtime"
	"strconv"
	"sync"
	"time"
	"unicode/utf8"
)

// Class identifies a node capability tier (SPEC §7).
type Class int

const (
	ClassLeaf    Class = 0 // control only, small frames, behind a bridge
	ClassNode    Class = 1 // full control plane
	ClassService Class = 2 // also serves bulk or stream connections
	ClassPanel   Class = 3 // acts for a person
)

// NodeInfo contains REG:NODE metadata.
type NodeInfo struct {
	Class    Class
	Product  string // lower case, e.g. "achtung"
	Version  string
	MaxFrame int // 0 means the default for the class
}

// Fail selects an ERR code; other callback errors produce ERR:INTERNAL.
func Fail(code, detail string) error { return &ReplyError{Code: code, Detail: detail} }

// Property is a named, typed value a node owns.
type Property struct {
	n        *Node
	name     string
	desc     string
	typ      Type
	writable bool
	confirm  bool
	onSet    func(v string) error
	compute  func() string // for values read at the moment they are asked for
	announce bool          // a computed value also published on connect and roll call (SPEC §37)

	setMu sync.Mutex // serialises store+publish, so the last stored is the last published
	mu    sync.Mutex
	value string
}

// Action describes an executable node command.
type Action struct {
	name string
	desc string
	arg  Type
	run  func(req *Request, arg string) ([]string, error)
}

// Node is the object model on top of a Client.
type Node struct {
	c       *Client
	info    NodeInfo
	started time.Time

	mu       sync.Mutex
	props    map[string]*Property
	order    []string
	acts     map[string]*Action
	actOrder []string

	faultMu    sync.Mutex // faults, when the count was last published, the trailing publish
	faults     int64
	faultSent  time.Time
	faultTimer *time.Timer
	faultPub   sync.Mutex // serialises compute+publish, so the last count read is the last published
}

// faultEvery is the least time between publishes of ERRORS: a node in a
// failing loop counts every fault but does not flood the bus with them.
var faultEvery = 5 * time.Second

// NewNode attaches the object model and registers UPTIME and VERSION.
// Call it before Connect to announce on the first connection.
func NewNode(c *Client, info NodeInfo) *Node {
	if info.MaxFrame == 0 {
		info.MaxFrame = MaxFrame
		if info.Class == ClassLeaf {
			info.MaxFrame = MaxFrameLeaf
		}
	}
	c.setMaxFrame(info.MaxFrame)
	n := &Node{c: c, info: info, started: time.Now(),
		props: map[string]*Property{}, acts: map[string]*Action{}}

	n.Computed("UPTIME", Dur(), "time since this node started", func() string {
		return time.Since(n.started).Truncate(time.Second).String()
	})
	n.Prop("VERSION", Str(0), "software version").Set(info.Version)
	// SPEC §37. Go has no fixed heap, so "free" is what the runtime holds
	// idle and has not given back to the system: memory the node can use
	// again without asking for more. Read when asked, and at each announce.
	n.Computed("HEAP.FREE", Int(0, math.MaxInt64), "bytes of heap idle and kept by the runtime", func() string {
		var m runtime.MemStats
		runtime.ReadMemStats(&m)
		return strconv.FormatUint(m.HeapIdle-m.HeapReleased, 10)
	}).announce = true
	n.Computed("ERRORS", Int(0, math.MaxInt64), "faults this node has counted since it started (Node.Fault)", func() string {
		n.faultMu.Lock()
		defer n.faultMu.Unlock()
		return strconv.FormatInt(n.faults, 10)
	}).announce = true

	for _, verb := range []string{VerbPing, VerbGet, VerbSet, VerbDo} {
		c.Handle(verb, n.handle)
	}
	c.OnConnect(func(*Client) { n.Announce() })
	return n
}

// Prop registers a read-only property.
func (n *Node) Prop(name string, t Type, desc string) *Property {
	return n.add(&Property{name: name, desc: desc, typ: t})
}

// WritableProp registers a writable property. onSet receives a canonical value;
// only success updates stored state. Return Fail to select an ERR code.
func (n *Node) WritableProp(name string, t Type, desc string, onSet func(v string) error) *Property {
	return n.add(&Property{name: name, desc: desc, typ: t, writable: true, onSet: onSet})
}

// Computed registers a read-only getter; its value is not published on change.
func (n *Node) Computed(name string, t Type, desc string, get func() string) *Property {
	return n.add(&Property{name: name, desc: desc, typ: t, compute: get})
}

func (n *Node) add(p *Property) *Property {
	p.n = n
	n.mu.Lock()
	if _, dup := n.props[p.name]; !dup {
		n.order = append(n.order, p.name)
	}
	n.props[p.name] = p
	n.mu.Unlock()
	return p
}

// Action registers a command callback that runs in a handler goroutine.
func (n *Node) Action(name string, arg Type, desc string, run func(req *Request, arg string) ([]string, error)) {
	n.mu.Lock()
	if _, dup := n.acts[name]; !dup {
		n.actOrder = append(n.actOrder, name)
	}
	n.acts[name] = &Action{name: name, desc: desc, arg: arg, run: run}
	n.mu.Unlock()
}

// NeedsConfirm requires panel confirmation for spoken changes.
func (p *Property) NeedsConfirm() *Property { p.confirm = true; return p }

// Get returns the current value.
func (p *Property) Get() string {
	if p.compute != nil {
		return p.compute()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.value
}

// Set stores and publishes a changed value without calling onSet.
// An empty value clears the property; remote SET still requires type validation.
func (p *Property) Set(v string) error {
	if v != "" {
		var err error
		if v, err = p.typ.Check(v); err != nil {
			return err
		}
	}
	p.setMu.Lock()
	defer p.setMu.Unlock()
	p.mu.Lock()
	changed := p.value != v
	p.value = v
	p.mu.Unlock()
	if changed {
		p.n.publish(p.name, v)
	}
	return nil
}

// Fault counts one fault — a failed save, a refused request, a lost link —
// and publishes ERRORS, at most once every few seconds: the count is always
// current, and a burst is followed by one publish of its end. Safe for
// concurrent use.
func (n *Node) Fault() {
	n.faultMu.Lock()
	n.faults++
	since := time.Since(n.faultSent)
	now := since >= faultEvery
	if now {
		n.faultSent = time.Now()
	} else if n.faultTimer == nil {
		n.faultTimer = time.AfterFunc(faultEvery-since, func() {
			n.faultMu.Lock()
			n.faultTimer = nil
			n.faultSent = time.Now()
			n.faultMu.Unlock()
			n.publishFaults()
		})
	}
	n.faultMu.Unlock()
	if now {
		n.publishFaults()
	}
}

func (n *Node) publishFaults() {
	n.faultPub.Lock()
	defer n.faultPub.Unlock()
	n.publish("ERRORS", n.prop("ERRORS").Get())
}

func (n *Node) publish(name, v string) {
	if !n.c.Connected() {
		return // announced on connect instead
	}
	err := n.c.SendMessage(Message{Version: V2, ID: n.c.NewID(), From: n.c.Address(),
		To: All, Verb: VerbPub, Noun: name, Args: []string{v}})
	if errors.Is(err, ErrFrame) {
		// never the value: only that this one could not be carried
		n.c.log.Printf("[%s] PUB %s not sent: %v", n.c.nodeID, name, err)
	}
}

// reply answers req; a reply that cannot be framed is answered ERR:MEM
// (too big for a frame, or a stream) or ERR:INTERNAL instead, so an asker is
// never left waiting. Delivery errors are the caller's to ignore, as with
// Request.Reply.
func (n *Node) reply(req *Request, verb, noun string, args ...string) {
	n.answer(req, req.Reply(verb, noun, args...))
}

// replyOK answers OK with args, as a stream when they do not fit one frame.
func (n *Node) replyOK(req *Request, noun string, args ...string) {
	n.answer(req, req.ReplyStream(noun, args...))
}

func (n *Node) answer(req *Request, err error) {
	if err == nil {
		return
	}
	if tooBig(err) || StatusOf(err) == "E_TOO_LONG" {
		n.c.log.Printf("[%s] %s %s reply too big: %v", n.c.nodeID, req.Msg.Verb, req.Msg.Noun, err)
		req.Reply(VerbErr, CodeMem)
		return
	}
	if errors.Is(err, ErrFrame) {
		n.c.log.Printf("[%s] %s %s reply not sent: %v", n.c.nodeID, req.Msg.Verb, req.Msg.Noun, err)
		req.Reply(VerbErr, CodeInternal)
	}
}

// Announce registers the node, properties, and actions, then publishes values.
// It runs on connect and GET:REG.
func (n *Node) Announce() error {
	send := func(noun string, args ...string) error {
		return n.c.SendMessage(Message{Version: V2, ID: n.c.NewID(), From: n.c.Address(),
			To: All, Verb: VerbReg, Noun: noun, Args: args})
	}
	if err := send("NODE", strconv.Itoa(int(n.info.Class)), n.info.Product,
		n.info.Version, strconv.Itoa(n.info.MaxFrame)); err != nil {
		return err
	}
	n.mu.Lock()
	props := make([]*Property, 0, len(n.order))
	for _, name := range n.order {
		props = append(props, n.props[name])
	}
	acts := make([]*Action, 0, len(n.actOrder))
	for _, name := range n.actOrder {
		acts = append(acts, n.acts[name])
	}
	n.mu.Unlock()

	for _, p := range props {
		access := "r"
		if p.writable {
			access = "rw"
		}
		if p.confirm {
			access += "c"
		}
		if err := send("PROP", p.name, p.typ.Kind, p.typ.Params(), access, p.desc); err != nil {
			return err
		}
	}
	for _, a := range acts {
		if err := send("ACT", a.name, a.arg.Kind, a.arg.Params(), a.desc); err != nil {
			return err
		}
	}
	for _, p := range props {
		if p.compute == nil || p.announce {
			n.publish(p.name, p.Get())
		}
	}
	return nil
}

// handle serves owned v2 commands; others reach the catch-all handler.
func (n *Node) handle(req *Request) {
	m := req.Msg
	mine := nodeOf(m.To) == n.c.nodeID || m.To == All
	if !mine || !n.serve(req) {
		if fn := n.c.catchAll(); fn != nil {
			fn(req)
		}
	}
}

// serve answers req if this node owns what it asks about.
func (n *Node) serve(req *Request) bool {
	m := req.Msg
	switch m.Verb {
	case VerbPing:
		if m.To == All {
			return false
		}
		n.reply(req, VerbOK, VerbPing) // v2 answers OK, so it correlates like any request
		return true

	case VerbGet:
		if m.Noun == VerbReg {
			n.Announce() // the roll call is answered by announcing, not by OK
			return true
		}
		p := n.prop(m.Noun)
		if p == nil || m.To == All {
			return false
		}
		n.reply(req, VerbOK, p.name, p.Get())
		return true

	case VerbSet:
		p := n.prop(m.Noun)
		if p == nil || m.To == All {
			return false
		}
		if !p.writable {
			n.reply(req, VerbErr, CodeState, p.name+" is read-only")
			return true
		}
		if len(m.Args) != 1 {
			n.reply(req, VerbErr, CodeArgc, "SET takes one value")
			return true
		}
		v, err := p.typ.Check(m.Args[0])
		if err != nil {
			n.reply(req, VerbErr, CodeArg, detail(err.Error()))
			return true
		}
		// the answer must fit a frame before anything is applied
		if _, err := (Message{Version: V2, ID: m.ID, From: n.c.nodeID, To: m.From,
			Verb: VerbOK, Noun: p.name, Args: []string{v}}).MarshalWith(ParseOptions{MaxFrame: n.c.limitFor(m.From)}); err != nil {
			n.reply(req, VerbErr, CodeArg, "value too large to answer")
			return true
		}
		if p.onSet != nil {
			if err := p.onSet(v); err != nil {
				replyErr(req, err)
				return true
			}
		}
		p.Set(v)
		n.reply(req, VerbOK, p.name, v)
		return true

	case VerbDo:
		n.mu.Lock()
		a := n.acts[m.Noun]
		n.mu.Unlock()
		if a == nil || m.To == All {
			return false
		}
		arg := ""
		if a.arg.Kind != KindNone {
			if len(m.Args) != 1 {
				n.reply(req, VerbErr, CodeArgc, a.name+" takes one argument")
				return true
			}
			v, err := a.arg.Check(m.Args[0])
			if err != nil {
				n.reply(req, VerbErr, CodeArg, detail(err.Error()))
				return true
			}
			arg = v
		} else if len(m.Args) != 0 {
			n.reply(req, VerbErr, CodeArgc, a.name+" takes no argument")
			return true
		}
		out, err := a.run(req, arg)
		if err != nil {
			replyErr(req, err)
			return true
		}
		n.replyOK(req, a.name, out...)
		return true
	}
	return false
}

func (n *Node) prop(name string) *Property {
	n.mu.Lock()
	defer n.mu.Unlock()
	return n.props[name]
}

func replyErr(req *Request, err error) {
	var re *ReplyError
	if errors.As(err, &re) {
		req.Reply(VerbErr, re.Code, detail(re.Detail))
		return
	}
	// Keep internal error details out of replies.
	req.client.log.Printf("[%s] %s %s failed: %v", req.client.nodeID, req.Msg.Verb, req.Msg.Noun, err)
	req.Reply(VerbErr, CodeInternal)
}

// maxDetail is the longest ERR detail this node writes: free text for a log,
// short enough that every escape of it fits any frame.
const maxDetail = 85

// detail truncates at a UTF-8 boundary.
func detail(s string) string {
	const max = maxDetail
	if len(s) <= max {
		return s
	}
	cut := max
	for cut > 0 && !utf8.RuneStart(s[cut]) {
		cut--
	}
	return s[:cut]
}
