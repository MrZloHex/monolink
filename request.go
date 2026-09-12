package monolink

// Request pairs an incoming message with its client.
type Request struct {
	Msg    Message
	client *Client
}

// Reply echoes the request dialect and ID. V1 joins fields without escaping.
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
