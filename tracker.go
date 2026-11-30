package monolink

/*
#include <stdlib.h>
#include "bridge.h"
*/
import "C"

import (
	"errors"
	"runtime"
	"sync"
	"time"
	"unsafe"
)

// A Tracker is a hub's account of the requests one asker has outstanding, and
// of how each answer is going: the core's request table (SPEC section 12) with
// nothing around it. The concentrator keeps one per connection, so what a
// connection may have in flight is the Tracker's capacity, and a stream's
// state (its noun, its next seq, its count) is the core's own, the same code
// that voids a stream for a Client.
//
// It keeps no memory of a finished request. When an answer completes, or a
// stream is voided, or a request lapses or is cancelled, the id is forgotten
// at once, and any later frame under it is Unasked. Deciding that such a
// frame is a late one, and what to do about it, is the caller's: the hub's
// answer is to drop it. A Tracker is therefore exactly as big as its capacity,
// whatever is thrown at it. It is safe for concurrent use.
type Tracker struct {
	mu    sync.Mutex
	tab   *C.mlgo_tab // nil once closed
	pend  map[string]string
	cap   int
	epoch time.Time
	box   *tabBox // the same table, for the cleanup that frees it if Close never comes
}

// tabBox lets a cleanup reach the table without referring to its Tracker.
type tabBox struct {
	mu  sync.Mutex
	tab *C.mlgo_tab
}

func (b *tabBox) free() {
	b.mu.Lock()
	if b.tab != nil {
		C.mlgo_tab_free(b.tab)
		b.tab = nil
		liveTables.Add(-1)
	}
	b.mu.Unlock()
}

var (
	// ErrIDInUse is what Open says of an id that is already awaited.
	ErrIDInUse = errors.New("monolink: request id already awaited")
	// ErrTrackerClosed is what a closed Tracker says to anything that would
	// change it.
	ErrTrackerClosed = errors.New("monolink: tracker closed")
)

// NewTracker is a Tracker that holds at most capacity requests at once.
func NewTracker(capacity int) (*Tracker, error) {
	if capacity < 1 || capacity > 1<<16 {
		return nil, localErr(ErrFrame, "E_BADARG", "tracker capacity")
	}
	var st C.ml_status
	tab := C.mlgo_tab_new(nil, 0, C.uint32_t(capacity), &st)
	if tab == nil {
		return nil, coreErr(ErrFrame, st, "tracker")
	}
	liveTables.Add(1)
	t := &Tracker{tab: tab, pend: map[string]string{}, cap: capacity, epoch: time.Now(), box: &tabBox{tab: tab}}
	// A Tracker that is dropped without Close is not leaked: its table is C
	// memory the collector cannot see.
	runtime.AddCleanup(t, (*tabBox).free, t.box)
	return t, nil
}

func (t *Tracker) ms(now time.Time) C.uint64_t {
	if d := now.Sub(t.epoch); d > 0 {
		return C.uint64_t(d / time.Millisecond)
	}
	return 0
}

func timeoutMS(ttl time.Duration) C.uint64_t {
	if ms := ttl / time.Millisecond; ms > 0 {
		return C.uint64_t(ms)
	}
	return 1
}

// Open records that a request with this id went to node peer (a bare node
// name: replies are matched to the node, never the actor). It fails with
// ErrWindowFull when capacity requests are already awaited, and ErrIDInUse
// when the id is, whoever it was put to; a request with an id the core does
// not accept is refused with its error. ttl is how long the answer is awaited,
// and restarts with each MORE.
func (t *Tracker) Open(id, peer string, now time.Time, ttl time.Duration) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return ErrTrackerClosed
	}
	if _, ok := t.pend[id]; ok {
		return ErrIDInUse
	}
	if len(t.pend) >= t.cap {
		return ErrWindowFull
	}
	if st := C.mlgo_tab_open(t.tab, sptr(id), C.size_t(len(id)), sptr(peer), C.size_t(len(peer)), 0,
		t.ms(now), timeoutMS(ttl)); st != C.ML_OK {
		switch st {
		case C.ML_E_FULL:
			return ErrWindowFull
		case C.ML_E_DUP:
			return ErrIDInUse
		case C.ML_E_ADDRESS:
			return coreErr(ErrAddress, st, "a request goes to one node")
		}
		return coreErr(ErrFrame, st, "request id")
	}
	t.pend[id] = peer
	return nil
}

// Retry is the same request sent again under the same id: its wait starts
// over and what a stream had made of it is forgotten. It reports whether the
// id was awaited.
func (t *Tracker) Retry(id string, now time.Time, ttl time.Duration) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return false
	}
	if _, ok := t.pend[id]; !ok {
		return false
	}
	return C.mlgo_tab_retry(t.tab, sptr(id), C.size_t(len(id)), t.ms(now), timeoutMS(ttl)) == C.ML_OK
}

// Cancel gives up on a request; it reports whether the id was awaited.
func (t *Tracker) Cancel(id string, now time.Time) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return false
	}
	if _, ok := t.pend[id]; !ok {
		return false
	}
	C.mlgo_tab_cancel(t.tab, sptr(id), C.size_t(len(id)), t.ms(now))
	t.finish(id)
	return true
}

// finish forgets id altogether; the caller holds mu.
func (t *Tracker) finish(id string) {
	C.mlgo_tab_forget(t.tab, sptr(id), C.size_t(len(id)))
	delete(t.pend, id)
}

// VerdictKind is what Route made of a frame.
type VerdictKind int

const (
	// Unasked: no request awaits this frame. Not a reply, an id not awaited
	// (never asked, finished, voided, lapsed, cancelled), or not a frame.
	Unasked VerdictKind = iota
	// Stray: the id is awaited, but of another node than the one that sent it.
	// Nothing changes.
	Stray
	// Part: a MORE, taken. The wait goes on.
	Part
	// Done: an OK, an END or an ERR, taken. The request is finished.
	Done
	// Void: the stream broke a rule (Violation). The frame is not to be passed
	// on; the request is finished, the asker is owed an error, and whatever
	// else comes under the id is Unasked.
	Void
)

// Verdict is the Tracker's ruling on one frame.
type Verdict struct {
	Kind VerdictKind
	ID   string // the request, for Part, Done and Void
	// Seq is the part number of a Part, and the count of an END.
	Seq int
	// Violation names the rule a Void frame broke: "GAP", "DUPLICATE",
	// "NOUN_CHANGED", "COUNT_MISMATCH", "MIXED", "SEQ_CAP", "AFTER_END", ...
	Violation string
}

// Route rules on one frame, which the caller has parsed as v2. Only a reply
// (OK, ERR, MORE, END) can be anything but Unasked, and a frame is to be
// passed on to the asker only when the ruling is Part or Done. The node it
// names as its sender must be the one the request went to (Stray otherwise).
// It parses at the full frame limit; a receiver's smaller one is the caller's
// to apply.
func (t *Tracker) Route(raw []byte, now time.Time) Verdict {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return Verdict{}
	}
	var m C.ml_match
	if st := C.mlgo_tab_feed(t.tab, bptr(raw), C.size_t(len(raw)), t.ms(now), &m); st != C.ML_OK {
		return Verdict{}
	}
	switch matchKind(m.kind) {
	case matchStray:
		return Verdict{Kind: Stray}
	case matchProgress, matchDone, matchVoid:
	default:
		return Verdict{} // none, or a marker (there are none kept)
	}
	// The core accepted the frame, so it is "2:<id>:..." with a valid id.
	id := string(raw[2:])
	for i := 0; i < len(id); i++ {
		if id[i] == ':' {
			id = id[:i]
			break
		}
	}
	v := Verdict{ID: id, Seq: int(m.seq)}
	switch matchKind(m.kind) {
	case matchProgress:
		v.Kind = Part
	case matchDone:
		v.Kind = Done
		t.finish(id)
	case matchVoid:
		v.Kind = Void
		v.Violation = violationOf(uint32(m.violation))
		t.finish(id)
	}
	return v
}

// Expire gives up on the requests whose time has run out, and returns their
// ids.
func (t *Tracker) Expire(now time.Time) []string {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return nil
	}
	var out []string
	var exp [16]C.ml_expired
	for {
		var n C.size_t
		if st := C.mlgo_tab_expire(t.tab, t.ms(now), &exp[0], C.size_t(len(exp)), &n); st != C.ML_OK {
			return out
		}
		for i := 0; i < int(n); i++ {
			id := string(C.GoBytes(unsafe.Pointer(&exp[i].id[0]), C.int(exp[i].id_len)))
			t.finish(id)
			out = append(out, id)
		}
		if int(n) < len(exp) {
			return out
		}
	}
}

// Pending is how many requests are awaited.
func (t *Tracker) Pending() int {
	t.mu.Lock()
	defer t.mu.Unlock()
	return len(t.pend)
}

// Close frees the Tracker; every request it held is forgotten. Closing twice
// is safe.
func (t *Tracker) Close() {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab != nil {
		t.box.free()
		t.tab = nil
	}
	t.pend = map[string]string{}
}
