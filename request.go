//go:build cgo

package monolink

import "errors"

// Request pairs an incoming message with its client.
type Request struct {
	Msg    Message
	client *Client
}

// Reply answers the request in one frame: same id, from this node, to the asker.
func (r *Request) Reply(verb, noun string, args ...string) error {
	return r.client.SendMessage(Message{
		Version: V2,
		ID:      r.Msg.ID,
		From:    r.client.nodeID,
		To:      r.Msg.From,
		Verb:    verb,
		Noun:    noun,
		Args:    args,
	})
}

// ReplyStream answers OK with the arguments: in one frame when they fit one
// (the asker's declared limit counts), and otherwise as a stream, MORE...END
// (SPEC section 12), planned whole before any frame goes out. Arguments are
// never split, so a single argument bigger than a frame, or an answer needing
// more than MaxMore parts, is not sent at all and the error is ErrTooBig:
// answer ERR:MEM then. Frames of a stream are sent one after another and may
// be interleaved with other frames; if the connection fails midway the error
// is returned and the asker's request times out.
func (r *Request) ReplyStream(noun string, args ...string) error {
	return r.client.ReplyStream(r.Msg, noun, args...)
}

// RequestOf is the Request for a message taken from Inbox: a service that
// reads its frames in order, from one goroutine, answers through it exactly
// as a handler does.
func (c *Client) RequestOf(m Message) *Request { return &Request{Msg: m, client: c} }

// Reply answers the request message m in one frame: same id, from this node,
// to the asker. It is Request.Reply for a message read from Inbox.
func (c *Client) Reply(m Message, verb, noun string, args ...string) error {
	return c.RequestOf(m).Reply(verb, noun, args...)
}

// ReplyStream is Request.ReplyStream for a message read from Inbox: OK with
// the arguments, one frame or a stream MORE...END held to the asker's
// declared limit, ErrTooBig when it cannot be sent at all.
func (c *Client) ReplyStream(m Message, noun string, args ...string) error {
	one := Message{Version: V2, ID: m.ID, From: c.nodeID, To: m.From, Verb: VerbOK, Noun: noun, Args: args}
	if len(args) == 0 {
		return c.SendMessage(one)
	}
	limit := c.limitFor(m.From)
	wire, err := one.MarshalWith(ParseOptions{MaxFrame: limit})
	if err == nil {
		return c.writeRaw(wire)
	}
	if s := StatusOf(err); s != "E_TOO_LONG" && s != "E_ARGS" {
		return err
	}
	frames, err := planStream(limit, m.ID, c.nodeID, m.From, noun, args)
	if err != nil {
		return err
	}
	for _, f := range frames {
		if err := c.writeRaw(f); err != nil {
			return err
		}
	}
	return nil
}

// tooBig reports whether err means an answer cannot be sent at all.
func tooBig(err error) bool { return errors.Is(err, ErrTooBig) }
