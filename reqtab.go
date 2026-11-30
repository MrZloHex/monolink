package monolink

/*
#include <stdlib.h>
#include "bridge.h"
*/
import "C"

import (
	"errors"
	"fmt"
	"strconv"
	"sync"
	"sync/atomic"
	"time"
)

// liveTables counts the C tables (clients' and trackers') allocated and not yet
// freed, for tests: they are C memory, which neither the collector nor the
// Go heap statistics show.
var liveTables atomic.Int64

// The request table is the core's (ml_reqtab): ids, the window, timeouts,
// late-reply suppression and stream rules all happen in C. It has no lock, so
// reqTable holds one mutex around every call, and it lives in C memory
// (mlgo_tab_new) because C keeps pointers into it between calls. This file is
// the only place that touches it.

// lateMemory is how many given-up or answered requests are remembered beyond
// the window, to drop their late frames. A marker is evicted, oldest first,
// only when more than this many have been made inside five minutes.
const lateMemory = 512

var (
	errTableClosed = errors.New("monolink: client closed")

	// ErrWindowFull is what a request gets when the client already has its
	// window of requests in flight (WithWindow, 16 by default): the same
	// answer SPEC section 12 gives, at once, and nothing is queued.
	ErrWindowFull = errors.New("monolink: request window full")
)

// ErrStream is the sentinel of a streamed reply that broke its rules: a
// *StreamError unwraps to it. The asker gets this, never a short answer.
var ErrStream = errors.New("monolink: streamed reply void")

// StreamError says which rule a streamed reply broke.
type StreamError struct {
	Violation string // "GAP", "DUPLICATE", "COUNT_MISMATCH", ...
	From      string
}

func (e *StreamError) Error() string {
	return "monolink: streamed reply from " + e.From + " void: " + e.Violation
}

func (e *StreamError) Unwrap() error { return ErrStream }

var violationName = [...]string{"NONE", "BAD_SEQ", "SEQ_ZERO", "SEQ_CAP", "GAP", "DUPLICATE",
	"NOUN_CHANGED", "COUNT_MISMATCH", "BAD_END", "END_FIRST", "AFTER_END", "MIXED", "NOT_A_REPLY"}

func violationOf(v uint32) string {
	if int(v) < len(violationName) {
		return violationName[v]
	}
	return "?"
}

type eventKind int

const (
	evPart    eventKind = iota // a MORE: msg.Args[0] is the seq, the rest the payload
	evSingle                   // an OK in one frame
	evEnd                      // END: the stream is complete
	evErr                      // an ERR
	evVoid                     // the stream broke a rule
	evTimeout                  // nothing arrived in time
)

type replyEvent struct {
	kind eventKind
	msg  Message
	vio  string
}

// waiterBuf holds every event a request can get: at most MaxMore parts, then
// one terminal event.
const waiterBuf = MaxMore + 4

type waiter struct {
	tag uint32
	id  string
	to  string
	ev  chan replyEvent
}

type reqTable struct {
	mu      sync.Mutex
	self    string
	ncap    uint32
	tab     *C.mlgo_tab // nil until the first request, and once closed
	closed  bool
	quit    chan struct{} // closed with the table: stops the janitor
	waiters map[uint32]*waiter
	byID    map[string]*waiter
	nextTag uint32
	window  int
	epoch   time.Time
	wake    chan struct{} // the janitor: a deadline may be nearer
	evicted uint64        // as last logged
}

// newReqTable makes the Go side of the table. The C side (about 98 KB) is not
// allocated here: a Client that never makes a request, or never connects,
// costs no C memory, and one that is dropped without Close cannot leak it
// (see New for the backstop). Only the node's name is checked now.
func newReqTable(self string, window int) (*reqTable, error) {
	if window < 1 {
		window = DefaultWindow
	}
	var st C.ml_status
	probe := C.mlgo_tab_new(sptr(self), C.size_t(len(self)), 1, &st)
	if probe == nil {
		return nil, coreErr(ErrAddress, st, "this node's name is not a node address")
	}
	C.mlgo_tab_free(probe)
	return &reqTable{
		self:    self,
		ncap:    uint32(window + lateMemory),
		waiters: map[uint32]*waiter{},
		byID:    map[string]*waiter{},
		window:  window,
		epoch:   time.Now(),
		wake:    make(chan struct{}, 1),
		quit:    make(chan struct{}),
	}, nil
}

// ensure allocates the C table on first use; the caller holds mu. It is false
// once the table is closed.
func (t *reqTable) ensure() bool {
	if t.closed {
		return false
	}
	if t.tab == nil {
		var st C.ml_status
		tab := C.mlgo_tab_new(sptr(t.self), C.size_t(len(t.self)), C.uint32_t(t.ncap), &st)
		if tab == nil {
			return false
		}
		t.tab = tab
		liveTables.Add(1)
	}
	return true
}

// now is milliseconds on the monotonic clock since the table was made.
func (t *reqTable) now() C.uint64_t {
	return C.uint64_t(time.Since(t.epoch) / time.Millisecond)
}

// close frees the table; every later call finds it closed.
func (t *reqTable) close() {
	t.mu.Lock()
	if t.tab != nil {
		C.mlgo_tab_free(t.tab)
		t.tab = nil
		liveTables.Add(-1)
	}
	if !t.closed {
		t.closed = true
		close(t.quit)
	}
	t.mu.Unlock()
}

// open registers a request to `to` under a fresh id and returns its waiter.
func (t *reqTable) open(to string, timeout time.Duration, entropy uint64) (*waiter, error) {
	return t.openID("", to, timeout, entropy)
}

// openID is open under a chosen id (tests; "" chooses one from the entropy).
func (t *reqTable) openID(want, to string, timeout time.Duration, entropy uint64) (*waiter, error) {
	ms := C.uint64_t(timeout / time.Millisecond)
	if ms == 0 {
		ms = 1
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if !t.ensure() {
		return nil, errTableClosed
	}
	var pending, markers C.uint32_t
	var evicted, voided C.uint64_t
	C.mlgo_tab_counts(t.tab, &pending, &markers, &evicted, &voided)
	if int(pending) >= t.window {
		return nil, ErrWindowFull
	}
	var id [MaxID + 1]byte
	idLen := MaxID
	if want == "" {
		if st := C.mlgo_tab_new_id(t.tab, C.uint64_t(entropy), bptr(id[:])); st != C.ML_OK {
			return nil, coreErr(ErrFrame, st, "no free request id")
		}
	} else {
		idLen = copy(id[:], want)
	}
	t.nextTag++
	w := &waiter{tag: t.nextTag, id: string(id[:idLen]), to: to, ev: make(chan replyEvent, waiterBuf)}
	if st := C.mlgo_tab_open(t.tab, bptr(id[:]), C.size_t(idLen), sptr(to), C.size_t(len(to)),
		C.uint32_t(w.tag), t.now(), ms); st != C.ML_OK {
		switch st {
		case C.ML_E_FULL:
			return nil, ErrWindowFull
		case C.ML_E_ADDRESS:
			return nil, coreErr(ErrAddress, st, "a request goes to one node, not "+quote(to))
		}
		return nil, coreErr(ErrFrame, st, "")
	}
	t.waiters[w.tag] = w
	t.byID[w.id] = w
	select {
	case t.wake <- struct{}{}:
	default:
	}
	return w, nil
}

// forget drops a waiter; the caller holds mu.
func (t *reqTable) forget(w *waiter) {
	delete(t.waiters, w.tag)
	delete(t.byID, w.id)
}

// cancel ends a request the asker gives up on: its id is remembered, and every
// later frame under it dropped.
func (t *reqTable) cancel(w *waiter) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return
	}
	idb := []byte(w.id)
	C.mlgo_tab_cancel(t.tab, bptr(idb), C.size_t(len(idb)), t.now()) // NOTFOUND: already finished
	t.forget(w)
}

type matchKind uint32

const (
	matchNone     = matchKind(C.ML_M_NONE)
	matchStray    = matchKind(C.ML_M_STRAY)
	matchSuppress = matchKind(C.ML_M_SUPPRESS)
	matchProgress = matchKind(C.ML_M_PROGRESS)
	matchDone     = matchKind(C.ML_M_DONE)
	matchVoid     = matchKind(C.ML_M_VOID)
)

// stream events of a finished match (ml_stream_event)
const (
	seEnd   = uint32(C.ML_SE_END)
	seError = uint32(C.ML_SE_ERROR)
)

type feedResult struct {
	kind  matchKind
	event uint32 // ml_stream_event, for progress and done
	seq   uint32
	vio   string
	w     *waiter // who asked, for progress, done and void
}

// feed routes one frame that is a reply. It returns what the core made of it
// and, for progress, completion and void, the waiter that asked.
func (t *reqTable) feed(raw []byte) feedResult {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return feedResult{}
	}
	var m C.ml_match
	if st := C.mlgo_tab_feed(t.tab, bptr(raw), C.size_t(len(raw)), t.now(), &m); st != C.ML_OK {
		return feedResult{}
	}
	r := feedResult{kind: matchKind(m.kind), event: uint32(m.event), seq: uint32(m.seq)}
	switch r.kind {
	case matchProgress, matchDone, matchVoid:
		r.w = t.waiters[uint32(m.tag)]
		if r.kind != matchProgress && r.w != nil {
			t.forget(r.w)
		}
	}
	if r.kind == matchVoid {
		r.vio = violationOf(uint32(m.violation))
	}
	return r
}

// expire reports the requests whose deadline has passed.
func (t *reqTable) expire() []*waiter {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return nil
	}
	var out []*waiter
	var exp [16]C.ml_expired
	for {
		var n C.size_t
		if st := C.mlgo_tab_expire(t.tab, t.now(), &exp[0], C.size_t(len(exp)), &n); st != C.ML_OK {
			return out
		}
		for i := 0; i < int(n); i++ {
			if w := t.waiters[uint32(exp[i].tag)]; w != nil {
				t.forget(w)
				out = append(out, w)
			}
		}
		if int(n) < len(exp) {
			return out
		}
	}
}

// untilNext is how long until the nearest deadline; ok is false when nothing waits.
func (t *reqTable) untilNext() (d time.Duration, ok bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return 0, false
	}
	next := uint64(C.mlgo_tab_next_deadline(t.tab))
	if next == ^uint64(0) {
		return 0, false
	}
	now := uint64(t.now())
	if next <= now {
		return 0, true
	}
	return time.Duration(next-now) * time.Millisecond, true
}

// RequestStats counts what the request table has done.
type RequestStats struct {
	Pending int // requests awaiting an answer
	Markers int // given-up and answered requests remembered, to drop what follows
	// Evicted counts markers pushed out early to make room. After one, a late
	// frame of that request is no longer recognised; it is why lateMemory is
	// generous.
	Evicted uint64
	Voided  uint64 // streamed replies that broke the rules
}

func (t *reqTable) stats() RequestStats {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.tab == nil {
		return RequestStats{}
	}
	var p, m C.uint32_t
	var e, v C.uint64_t
	C.mlgo_tab_counts(t.tab, &p, &m, &e, &v)
	return RequestStats{Pending: int(p), Markers: int(m), Evicted: uint64(e), Voided: uint64(v)}
}

// evictedGrew reports, once per growth, that a marker was evicted.
func (t *reqTable) evictedGrew() (uint64, bool) {
	s := t.stats()
	t.mu.Lock()
	defer t.mu.Unlock()
	if s.Evicted > t.evicted {
		t.evicted = s.Evicted
		return s.Evicted, true
	}
	return 0, false
}

func (w *waiter) deliver(e replyEvent) {
	select {
	case w.ev <- e:
	default: // unreachable: the buffer holds every event the core can produce
	}
}

func (w *waiter) String() string { return fmt.Sprintf("request to %s", w.to) }

// streamState is one streamed reply's reassembly state, for tests and fuzzing
// the core's stream rules directly. (The client's own streams go through the
// request table, which runs the same code per request.)
type streamState struct{ s C.ml_stream }

func newStreamState() *streamState {
	st := &streamState{}
	C.ml_stream_init(&st.s)
	return st
}

// feed gives the stream one frame and names what it did, in the conformance
// table's words: SINGLE, PART:n, END:n, ERROR, VIOLATION:NAME.
func (st *streamState) feed(raw []byte) (string, error) {
	var ev, seq C.uint32_t
	if s := C.mlgo_stream_feed(&st.s, bptr(raw), C.size_t(len(raw)), &ev, &seq); s != C.ML_OK {
		return "", coreErr(ErrFrame, s, "")
	}
	switch ev {
	case C.ML_SE_SINGLE:
		return "SINGLE", nil
	case C.ML_SE_PART:
		return "PART:" + strconv.Itoa(int(seq)), nil
	case C.ML_SE_END:
		return "END:" + strconv.Itoa(int(seq)), nil
	case C.ML_SE_ERROR:
		return "ERROR", nil
	}
	return "VIOLATION:" + violationOf(uint32(st.s.violation)), nil
}
