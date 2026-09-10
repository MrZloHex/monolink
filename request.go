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
func (r *Request) Reply(verb, noun string, args ...string) error {
	v := r.Msg.Version
	if v == 0 {
		v = V1
	}
	return r.client.SendMessage(Message{
		Version: v,
		ID:      r.Msg.ID,
		From:    r.client.nodeID,
		To:      r.Msg.From,
		Verb:    verb,
		Noun:    noun,
		Args:    args,
	})
}
