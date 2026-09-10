package monolink

// Request wraps an incoming message and the client that received it, so a
// handler can answer through the hub.
type Request struct {
	Msg    Message
	client *Client
}

// Reply answers the sender, in the dialect the request arrived in, echoing
// its id. A v1 request gets a v1 reply, so a node can migrate without its
// correspondents noticing.
//
//	req.Reply("OK", "LAMP")           v1: SENDER:OK:LAMP:US
//	req.Reply("OK", "TIMER", "qwe")   v2: 2:<id>:US:SENDER:OK:TIMER:qwe
//
// A v1 reply is joined as monolink v0.1 joined it, colons and all, as Send
// does. v1 has no escaping, so an argument like "write x: disk full" reaches
// the asker split in two — but it reaches them. Refusing it would turn a
// garbled ERR into no answer at all.
func (r *Request) Reply(verb, noun string, args ...string) error {
	if r.Msg.Version != V2 {
		return r.client.writeRaw(Encode(r.Msg.From, verb, noun, r.client.nodeID, args...))
	}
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
