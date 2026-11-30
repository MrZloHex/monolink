//go:build cgo

package monolink

import "sync"

// What peers have declared as their frame limit in REG:NODE (SPEC section 15):
// a sender holds to it, and a frame over it is an error here, not silence
// there. Learned from the announcements this client hears; the table is
// bounded, and an entry is the node's own, never an actor's.

const maxPeers = 256

type peerLimits struct {
	mu sync.RWMutex
	m  map[string]int
}

// SetPeerMaxFrame records the frame limit of a node (MinFrameDecl..MaxFrame),
// for senders that know it from somewhere other than REG.
func (c *Client) SetPeerMaxFrame(node string, n int) {
	if n < MinFrameDecl || n > MaxFrame {
		return
	}
	c.peers.mu.Lock()
	defer c.peers.mu.Unlock()
	if c.peers.m == nil {
		c.peers.m = map[string]int{}
	}
	if _, known := c.peers.m[node]; !known && len(c.peers.m) >= maxPeers {
		return
	}
	c.peers.m[node] = n
}

// limitFor is the frame limit in force towards the addressee.
func (c *Client) limitFor(to string) int {
	c.peers.mu.RLock()
	defer c.peers.mu.RUnlock()
	if n, ok := c.peers.m[nodeOf(to)]; ok {
		return n
	}
	return MaxFrame
}

// learnLimit reads the limit out of a REG:NODE frame the core accepts.
func (c *Client) learnLimit(msg Message, data []byte) {
	from := nodeOf(msg.From)
	if from == c.nodeID || from == All {
		return
	}
	if r, err := parseRegBytes(data); err == nil && r.Kind == RegNode {
		c.SetPeerMaxFrame(from, r.MaxFrame)
	}
}
