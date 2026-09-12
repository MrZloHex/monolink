package monolink

import (
	"errors"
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
}

// NewNode attaches the object model and registers UPTIME and VERSION.
// Call it before Connect to announce on the first connection.
func NewNode(c *Client, info NodeInfo) *Node {
	if info.MaxFrame == 0 {
		info.MaxFrame = MaxFrame
		if info.Class == ClassLeaf {
			info.MaxFrame = MaxFrameLeaf
		}
	}
	n := &Node{c: c, info: info, started: time.Now(),
		props: map[string]*Property{}, acts: map[string]*Action{}}

	n.Computed("UPTIME", Dur(), "time since this node started", func() string {
		return time.Since(n.started).Truncate(time.Second).String()
	})
	n.Prop("VERSION", Str(0), "software version").Set(info.Version)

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
	p.mu.Lock()
	changed := p.value != v
	p.value = v
	p.mu.Unlock()
	if changed {
		p.n.publish(p.name, v)
	}
	return nil
}

func (n *Node) publish(name, v string) {
	if !n.c.Connected() {
		return // announced on connect instead
	}
	n.c.SendMessage(Message{Version: V2, ID: n.c.NewID(), From: n.c.Address(),
		To: All, Verb: VerbPub, Noun: name, Args: []string{v}})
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
		if p.compute == nil {
			n.publish(p.name, p.Get())
		}
	}
	return nil
}

// handle serves owned v2 commands; others reach the catch-all handler.
func (n *Node) handle(req *Request) {
	m := req.Msg
	mine := m.Version == V2 && (nodeOf(m.To) == n.c.nodeID || m.To == All)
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
		req.Reply(VerbOK, VerbPing) // v2 answers OK, so it correlates like any request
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
		req.Reply(VerbOK, p.name, p.Get())
		return true

	case VerbSet:
		p := n.prop(m.Noun)
		if p == nil || m.To == All {
			return false
		}
		if !p.writable {
			req.Reply(VerbErr, CodeState, p.name+" is read-only")
			return true
		}
		if len(m.Args) != 1 {
			req.Reply(VerbErr, CodeArgc, "SET takes one value")
			return true
		}
		v, err := p.typ.Check(m.Args[0])
		if err != nil {
			req.Reply(VerbErr, CodeArg, detail(err.Error()))
			return true
		}
		if p.onSet != nil {
			if err := p.onSet(v); err != nil {
				replyErr(req, err)
				return true
			}
		}
		p.Set(v)
		req.Reply(VerbOK, p.name, v)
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
				req.Reply(VerbErr, CodeArgc, a.name+" takes one argument")
				return true
			}
			v, err := a.arg.Check(m.Args[0])
			if err != nil {
				req.Reply(VerbErr, CodeArg, detail(err.Error()))
				return true
			}
			arg = v
		} else if len(m.Args) != 0 {
			req.Reply(VerbErr, CodeArgc, a.name+" takes no argument")
			return true
		}
		out, err := a.run(req, arg)
		if err != nil {
			replyErr(req, err)
			return true
		}
		req.Reply(VerbOK, a.name, out...)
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

// detail truncates at a UTF-8 boundary, allowing for 3x escape expansion.
func detail(s string) string {
	const max = MaxField / 3
	if len(s) <= max {
		return s
	}
	cut := max
	for cut > 0 && !utf8.RuneStart(s[cut]) {
		cut--
	}
	return s[:cut]
}
