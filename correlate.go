package monolink

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"fmt"
	"strconv"
	"strings"
	"time"
)

// V2 correlates replies by ID; V1 matches the oldest request to the sender.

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

// NewID returns a v2 ID of 1..8 lower-case base-36 characters.
func (c *Client) NewID() string {
	id := strconv.FormatUint(c.idSeq.Add(1), 36)
	if len(id) > MaxID {
		id = id[len(id)-MaxID:]
	}
	return id
}

// Randomize IDs to reduce collisions with replies surviving a restart.
func seedID() uint64 {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return 0
	}
	return binary.LittleEndian.Uint64(b[:]) % 1_000_000_000
}

// Address returns the node address qualified by its current actor.
func (c *Client) Address() string {
	c.actorMu.RLock()
	defer c.actorMu.RUnlock()
	if c.actor == "" {
		return c.nodeID
	}
	return c.nodeID + "." + c.actor
}

// SetActor sets the wire actor; empty clears it. It does not end the session.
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

// RequestDialect sends a request using the chosen wire dialect.
func (c *Client) RequestDialect(ctx context.Context, dialect int, to, verb, noun string, args ...string) (Message, error) {
	return c.request(ctx, dialect, c.Address(), to, verb, noun, args...)
}

// RequestAsNode sends v2 without an actor, for calls before ticket presentation.
func (c *Client) RequestAsNode(ctx context.Context, to, verb, noun string, args ...string) (Message, error) {
	return c.request(ctx, V2, c.nodeID, to, verb, noun, args...)
}

func (c *Client) request(ctx context.Context, dialect int, from, to, verb, noun string, args ...string) (Message, error) {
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
		err = c.SendMessage(Message{Version: V2, ID: id, From: from,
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
		if dialect == V2 {
			c.abandon(id)
		}
		return Message{}, ctx.Err()
	case <-c.done:
		return Message{}, fmt.Errorf("monolink: client closed")
	}
}

// deliverReply routes matching replies to waiters and suppresses known late replies.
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
		} else if _, ok := c.late[msg.ID]; ok {
			delete(c.late, msg.ID)
			c.pendingMu.Unlock()
			return true // the answer to a request given up on: nobody's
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

// lateFor is how long the id of a request given up on is remembered.
const lateFor = 5 * time.Minute

// abandon suppresses late replies that might expose credentials through the inbox.
func (c *Client) abandon(id string) {
	now := time.Now()
	c.pendingMu.Lock()
	defer c.pendingMu.Unlock()
	for k, at := range c.late {
		if now.Sub(at) > lateFor {
			delete(c.late, k)
		}
	}
	c.late[id] = now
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
