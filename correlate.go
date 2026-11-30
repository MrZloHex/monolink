//go:build cgo

package monolink

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"strconv"
	"strings"
	"time"
)

// Requests are matched to their answers by id and sender in the core's
// request table (reqtab.go): many may be in flight, an answer may be a stream,
// and everything that follows a request given up on is dropped.

// ReplyError is an ERR answer to a Request.
type ReplyError struct {
	Code   string // the ERR noun: CodeBusy, CodeNAC, ...
	Detail string // free text for a person; never parse it
	Reply  Message
}

func (e *ReplyError) Error() string {
	s := "monolink: "
	if e.Reply.From != "" { // an answer; otherwise made here (Fail's, or the window's refusal)
		s += e.Reply.From + " answered "
	}
	s += "ERR " + e.Code
	if e.Detail != "" {
		s += ": " + e.Detail
	}
	return s
}

// Is makes errors.Is(err, ErrWindowFull) true for a Request refused locally
// with ERR:BUSY.
func (e *ReplyError) Is(target error) bool {
	return target == ErrWindowFull && e.Code == CodeBusy && e.Reply.From == ""
}

// NewID returns a v2 ID of 1..8 lower-case base-36 characters, for
// announcements and replies to nothing. A request's id is the request table's.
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

func entropy() uint64 {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return uint64(time.Now().UnixNano()) // not secret: ids only need not repeat
	}
	return binary.LittleEndian.Uint64(b[:])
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
//
// A streamed answer (MORE...END, SPEC section 12) is assembled: the returned
// Message has Verb OK, the Noun, ID and addresses of the stream, Args holding
// the arguments of every MORE in order (the seq numbers left out), and Parts
// the number of MORE frames. A stream that breaks a rule is an error
// (*StreamError, wrapping ErrStream) and no Message: a short answer is never
// returned. For the parts as they arrive, see RequestStream.
//
// The wait ends with ctx. Within it, the answer must keep coming: a client
// waits at most the client's request timeout (WithRequestTimeout, 60 s), or
// until ctx's deadline when that is nearer, for the first frame, and again
// for each further MORE. At most the window (WithWindow, 16) of requests are
// in flight: one more fails at once with an error that is ErrWindowFull and a
// *ReplyError of code BUSY, and is not queued.
func (c *Client) Request(ctx context.Context, to, verb, noun string, args ...string) (Message, error) {
	return c.request(ctx, c.Address(), to, verb, noun, args...)
}

// RequestDialect is Request.
//
// Deprecated: there is one dialect. V2 is accepted and ignored; V1 is refused.
func (c *Client) RequestDialect(ctx context.Context, dialect int, to, verb, noun string, args ...string) (Message, error) {
	if dialect != V2 && dialect != 0 {
		return Message{}, ErrV1Removed
	}
	return c.Request(ctx, to, verb, noun, args...)
}

// RequestAsNode sends without an actor, for calls before ticket presentation.
func (c *Client) RequestAsNode(ctx context.Context, to, verb, noun string, args ...string) (Message, error) {
	return c.request(ctx, c.nodeID, to, verb, noun, args...)
}

func (c *Client) request(ctx context.Context, from, to, verb, noun string, args ...string) (Message, error) {
	rs, err := c.requestStream(ctx, from, to, verb, noun, args...)
	if err != nil {
		return Message{}, err
	}
	defer rs.Close()
	var all []string
	for {
		part, err := rs.Next(ctx)
		if err == io.EOF {
			break
		}
		if err != nil {
			var re *ReplyError
			if errors.As(err, &re) {
				return re.Reply, err
			}
			return Message{}, err
		}
		all = append(all, part...)
	}
	if rs.parts == 0 { // one frame: as it came
		return rs.final, nil
	}
	m := rs.final
	m.Verb, m.Args, m.Parts, m.Raw = VerbOK, all, rs.parts, ""
	return m, nil
}

// RequestStream is Request for an answer taken part by part. Next returns the
// arguments of each MORE as it arrives, and io.EOF after END; a single OK is
// one part. The same rules apply: a void stream, an ERR, or a silence is an
// error from Next. Close it unless Next has returned an error or io.EOF: until
// then the request holds one place in the window (and is let go after its
// timeout in any case).
func (c *Client) RequestStream(ctx context.Context, to, verb, noun string, args ...string) (*Replies, error) {
	return c.requestStream(ctx, c.Address(), to, verb, noun, args...)
}

// Replies is the answer to RequestStream.
type Replies struct {
	c        *Client
	w        *waiter
	timeout  time.Duration
	parts    int     // MORE frames received
	final    Message // the OK, or the END, as received
	done     bool    // terminal: nothing more will come
	err      error   // sticky terminal error
	eofAfter bool    // a single OK was returned; io.EOF is next
}

func (c *Client) requestStream(ctx context.Context, from, to, verb, noun string, args ...string) (*Replies, error) {
	if c.initErr != nil {
		return nil, c.initErr
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	timeout := c.requestTimeout
	if dl, ok := ctx.Deadline(); ok {
		timeout = time.Until(dl)
		if timeout <= 0 {
			return nil, context.DeadlineExceeded
		}
	}
	c.startJanitor()
	w, err := c.tab.open(to, timeout, entropy())
	if err != nil {
		if errors.Is(err, ErrWindowFull) {
			return nil, &ReplyError{Code: CodeBusy, Detail: "request window full"}
		}
		return nil, err
	}
	if n, grew := c.tab.evictedGrew(); grew {
		c.log.Printf("[%s] the request table has pushed out %d remembered requests early: a late answer to one may now be seen", c.nodeID, n)
	}
	if err := c.SendMessage(Message{Version: V2, ID: w.id, From: from, To: to, Verb: verb, Noun: noun, Args: args}); err != nil {
		c.tab.cancel(w)
		return nil, err
	}
	return &Replies{c: c, w: w, timeout: timeout}, nil
}

// Next returns the arguments of the next part of the answer.
func (r *Replies) Next(ctx context.Context) ([]string, error) {
	if r.eofAfter {
		r.eofAfter = false
		r.done, r.err = true, io.EOF
		return nil, io.EOF
	}
	if r.done {
		return nil, r.err
	}
	select {
	case e := <-r.w.ev:
		return r.take(e)
	case <-ctx.Done():
		r.stop(ctx.Err())
		return nil, ctx.Err()
	case <-r.c.done:
		r.stop(errTableClosed)
		return nil, errTableClosed
	}
}

func (r *Replies) stop(err error) {
	if !r.done {
		r.c.tab.cancel(r.w)
	}
	r.done, r.err = true, err
}

func (r *Replies) take(e replyEvent) ([]string, error) {
	switch e.kind {
	case evPart:
		r.parts++
		if len(e.msg.Args) == 0 { // the core guarantees a seq
			return nil, nil
		}
		return e.msg.Args[1:], nil
	case evSingle:
		r.final = e.msg
		r.done, r.err = true, io.EOF
		r.eofAfter = true
		return e.msg.Args, nil
	case evEnd:
		r.final = e.msg
		r.final.Args = nil
		r.done, r.err = true, io.EOF
		return nil, io.EOF
	case evErr:
		r.done = true
		r.err = &ReplyError{Code: e.msg.Noun, Detail: strings.Join(e.msg.Args, " "), Reply: e.msg}
		return nil, r.err
	case evVoid:
		r.done = true
		r.err = &StreamError{Violation: e.vio, From: e.msg.From}
		return nil, r.err
	default: // evTimeout
		r.done = true
		r.err = fmt.Errorf("monolink: no answer from %s within %v: %w", r.w.to, r.timeout, context.DeadlineExceeded)
		return nil, r.err
	}
}

// Close gives the request up if its answer is not complete: its id is
// remembered, and the rest of the answer dropped. It is safe to call twice,
// and after the answer is complete.
func (r *Replies) Close() {
	if !r.done {
		r.stop(errors.New("monolink: request closed"))
	}
}
