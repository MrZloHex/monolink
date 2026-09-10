package monolink

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"fmt"
	"strconv"
	"strings"
)

// Request/reply correlation. SPEC.txt §12.
//
// v2 matches a reply to its request by id. v1 has no ids, so a v1 reply
// goes to the oldest outstanding request addressed to its sender — best
// effort, and the reason ukaz once had to put two unrelated queries behind
// one mutex. Migrating to v2 is what removes the guesswork.

// ReplyError is an ERR answer to a Request.
type ReplyError struct {
	Code   string // the ERR noun: CodeBusy, CodeNAC, ...
	Detail string // free text for a person; never parse it
	Reply  Message
}

func (e *ReplyError) Error() string {
	if e.Detail == "" {
		return "monolink: " + e.Reply.From + " answered ERR " + e.Code
	}
	return "monolink: " + e.Reply.From + " answered ERR " + e.Code + ": " + e.Detail
}

type waiter struct {
	ch      chan Message
	node    string // the node addressed, without bubble or actor
	version int
	seq     uint64 // for v1 oldest-first matching
}

// NewID returns a fresh v2 id: 1..8 of [0-9a-z], distinct from any other
// this client has issued recently.
func (c *Client) NewID() string {
	id := strconv.FormatUint(c.idSeq.Add(1), 36)
	if len(id) > MaxID {
		id = id[len(id)-MaxID:]
	}
	return id
}

// seedID starts the id counter somewhere random, so a node that restarts
// does not reuse the ids of requests still being answered from before.
func seedID() uint64 {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return 0
	}
	return binary.LittleEndian.Uint64(b[:]) % 1_000_000_000
}

// Address is this client on the wire: its node, qualified by the person
// signed in, if any — MONOVIEW.mzh.
func (c *Client) Address() string {
	c.actorMu.RLock()
	defer c.actorMu.RUnlock()
	if c.actor == "" {
		return c.nodeID
	}
	return c.nodeID + "." + c.actor
}

// SetActor records who is signed in at this panel; empty signs them out.
// Only panels act for people. SPEC.txt §23.
func (c *Client) SetActor(actor string) error {
	if actor != "" {
		if _, err := ParseAddress(c.nodeID + "." + actor); err != nil {
			return fmt.Errorf("actor %q: %w", actor, err)
		}
	}
	c.actorMu.Lock()
	c.actor = actor
	c.actorMu.Unlock()
	return nil
}

// Actor is the person signed in at this panel, or "".
func (c *Client) Actor() string {
	c.actorMu.RLock()
	defer c.actorMu.RUnlock()
	return c.actor
}

// Request sends a message and waits for its answer. An ERR answer is
// returned as both the reply and a *ReplyError.
func (c *Client) Request(ctx context.Context, to, verb, noun string, args ...string) (Message, error) {
	return c.RequestDialect(ctx, c.dialect, to, verb, noun, args...)
}

// RequestDialect is Request in a chosen dialect, for a peer that reads only
// one: MARSHAL takes v2 whatever the panel asking otherwise speaks.
func (c *Client) RequestDialect(ctx context.Context, dialect int, to, verb, noun string, args ...string) (Message, error) {
	id := c.NewID()
	w := &waiter{ch: make(chan Message, 1), node: nodeOf(to), version: dialect, seq: c.idSeq.Load()}

	c.pendingMu.Lock()
	c.pending[id] = w
	c.pendingMu.Unlock()
	defer func() {
		c.pendingMu.Lock()
		delete(c.pending, id)
		c.pendingMu.Unlock()
	}()

	var err error
	if dialect == V2 {
		err = c.SendMessage(Message{Version: V2, ID: id, From: c.Address(),
			To: to, Verb: verb, Noun: noun, Args: args})
	} else {
		err = c.writeRaw(Encode(to, verb, noun, c.nodeID, args...))
	}
	if err != nil {
		return Message{}, err
	}

	select {
	case r := <-w.ch:
		if r.Verb == VerbErr {
			return r, &ReplyError{Code: r.Noun, Detail: strings.Join(r.Args, " "), Reply: r}
		}
		return r, nil
	case <-ctx.Done():
		return Message{}, ctx.Err()
	case <-c.done:
		return Message{}, fmt.Errorf("monolink: client closed")
	}
}

// deliverReply hands msg to the Request waiting for it. Reports whether
// it did; an unclaimed message is dispatched as usual.
func (c *Client) deliverReply(msg Message) bool {
	if msg.Verb != VerbOK && msg.Verb != VerbErr {
		return false
	}
	if nodeOf(msg.To) != c.nodeID {
		return false
	}
	from := nodeOf(msg.From)

	c.pendingMu.Lock()
	var w *waiter
	if msg.Version == V2 && msg.ID != "" {
		if cand, ok := c.pending[msg.ID]; ok && cand.node == from {
			w = cand
		}
	} else {
		for _, cand := range c.pending {
			if cand.version != V2 && cand.node == from && (w == nil || cand.seq < w.seq) {
				w = cand
			}
		}
	}
	c.pendingMu.Unlock()

	if w == nil {
		return false
	}
	select {
	case w.ch <- msg:
		return true
	default:
		return false // already answered; let it through as an ordinary message
	}
}

// nodeOf strips bubble and actor from an address: dom/MONOVIEW.mzh -> MONOVIEW.
func nodeOf(addr string) string {
	if i := strings.IndexByte(addr, '/'); i >= 0 {
		addr = addr[i+1:]
	}
	if i := strings.IndexByte(addr, '.'); i >= 0 {
		addr = addr[:i]
	}
	return addr
}
