//go:build cgo

package monolink

// Handlers. A sender's frames are handled in the order they arrived, one at a
// time; different senders' concurrently. The two bounds are maxHandlers (a
// sender with work holds one place) and maxQueued (frames of one sender
// waiting). A frame that finds either full is not queued: the caller answers
// ERR:BUSY at once, or drops what is not a request.

type job struct {
	msg Message
	fn  HandlerFunc
}

type senderQueue struct {
	jobs []job // waiting; the running one is not in it
}

// enqueue schedules fn(msg) behind the sender's earlier frames. It reports
// false when there is no room.
func (c *Client) enqueue(msg Message, fn HandlerFunc) bool {
	c.queuesMu.Lock()
	q := c.queues[msg.From]
	if q != nil {
		if len(q.jobs) >= maxQueued {
			c.queuesMu.Unlock()
			return false
		}
		q.jobs = append(q.jobs, job{msg, fn})
		c.queuesMu.Unlock()
		return true
	}
	if len(c.queues) >= maxHandlers {
		c.queuesMu.Unlock()
		return false
	}
	q = &senderQueue{}
	c.queues[msg.From] = q
	c.queuesMu.Unlock()
	go c.drain(msg.From, q, job{msg, fn})
	return true
}

// drain runs the sender's jobs in order, then lets the sender go.
func (c *Client) drain(from string, q *senderQueue, j job) {
	for {
		j.fn(&Request{Msg: j.msg, client: c})
		c.queuesMu.Lock()
		if len(q.jobs) == 0 {
			delete(c.queues, from)
			c.queuesMu.Unlock()
			return
		}
		j = q.jobs[0]
		q.jobs[0] = job{} // do not hold the frame
		q.jobs = q.jobs[1:]
		c.queuesMu.Unlock()
	}
}
