package monolink

import (
	"context"
	"errors"
	"fmt"
	"io"
	"slices"
	"strconv"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

type result struct {
	m   Message
	err error
}

// ask makes ME's request to SRV and returns the id the request carried and a
// channel for its outcome.
func ask(t *testing.T, me *Client, srv *fakeNode, ctx context.Context, args ...string) (string, <-chan result) {
	t.Helper()
	out := make(chan result, 1)
	go func() {
		m, err := me.Request(ctx, "SRV", VerbGet, "DATA", args...)
		out <- result{m, err}
	}()
	req := srv.next("SRV")
	return req.ID, out
}

func await(t *testing.T, ch <-chan result) result {
	t.Helper()
	select {
	case r := <-ch:
		return r
	case <-time.After(5 * time.Second):
		t.Fatal("the request never ended")
		return result{}
	}
}

func TestAStreamIsAssembledIntoOneAnswer(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithInbox(16))
	srv := bus.fake(t)
	bus.waitClients(t, 2)

	id, out := ask(t, me, srv, t.Context())
	srv.send(
		wire(id, "SRV", "ME", "MORE", "X", "1", "a", "b"),
		wire(id, "SRV", "ME", "MORE", "X", "2", "c:d"),
		wire(id, "SRV", "ME", "MORE", "X", "3"),
		wire(id, "SRV", "ME", "END", "X", "3"),
	)
	r := await(t, out)
	if r.err != nil {
		t.Fatal(r.err)
	}
	if r.m.Verb != VerbOK || r.m.Noun != "X" || r.m.ID != id || r.m.From != "SRV" || r.m.Parts != 3 ||
		!slices.Equal(r.m.Args, []string{"a", "b", "c:d"}) {
		t.Fatalf("assembled %#v", r.m)
	}
	if got := drainInbox(me, 100*time.Millisecond); len(got) != 0 {
		t.Fatalf("stream frames reached the inbox: %v", got)
	}
	if st := me.RequestStats(); st.Pending != 0 {
		t.Fatalf("%d requests still pending", st.Pending)
	}
}

func TestASingleOKStaysSingle(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME")
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	id, out := ask(t, me, srv, t.Context())
	srv.send(wire(id, "SRV", "ME", "OK", "X", "only"))
	r := await(t, out)
	if r.err != nil || r.m.Parts != 0 || !slices.Equal(r.m.Args, []string{"only"}) || r.m.Raw == "" {
		t.Fatalf("%#v %v", r.m, r.err)
	}
}

func TestEveryBrokenStreamIsAnErrorNeverAShortAnswer(t *testing.T) {
	more := func(id string, seq int, args ...string) string {
		return wire(id, "SRV", "ME", "MORE", "X", append([]string{strconv.Itoa(seq)}, args...)...)
	}
	end := func(id string, n string, extra ...string) string {
		return wire(id, "SRV", "ME", "END", "X", append([]string{n}, extra...)...)
	}
	cases := []struct {
		name   string
		frames func(id string) []string
		vio    string
	}{
		{"gap", func(id string) []string { return []string{more(id, 1, "a"), more(id, 3, "b"), end(id, "2")} }, "GAP"},
		{"duplicate", func(id string) []string { return []string{more(id, 1, "a"), more(id, 1, "a"), end(id, "1")} }, "DUPLICATE"},
		{"reordered", func(id string) []string { return []string{more(id, 2, "b"), more(id, 1, "a"), end(id, "2")} }, "GAP"},
		{"zero", func(id string) []string { return []string{more(id, 0, "a"), end(id, "1")} }, "SEQ_ZERO"},
		{"noun changes", func(id string) []string {
			return []string{more(id, 1, "a"), wire(id, "SRV", "ME", "MORE", "Y", "2", "b"), end(id, "2")}
		}, "NOUN_CHANGED"},
		{"count mismatch", func(id string) []string { return []string{more(id, 1, "a"), more(id, 2, "b"), end(id, "3")} }, "COUNT_MISMATCH"},
		{"count too small", func(id string) []string { return []string{more(id, 1, "a"), more(id, 2, "b"), end(id, "1")} }, "COUNT_MISMATCH"},
		{"END first", func(id string) []string { return []string{end(id, "1")} }, "END_FIRST"},
		{"END with more", func(id string) []string { return []string{more(id, 1, "a"), end(id, "1", "extra")} }, "BAD_END"},
		{"END without a count", func(id string) []string {
			return []string{more(id, 1, "a"), wire(id, "SRV", "ME", "END", "X")}
		}, "BAD_END"},
		{"OK after MORE", func(id string) []string {
			return []string{more(id, 1, "a"), wire(id, "SRV", "ME", "OK", "X", "late")}
		}, "MIXED"},
		{"seq not a number", func(id string) []string {
			return []string{wire(id, "SRV", "ME", "MORE", "X", "one", "a")}
		}, "BAD_SEQ"},
		{"seq with a sign", func(id string) []string {
			return []string{wire(id, "SRV", "ME", "MORE", "X", "+1", "a")}
		}, "BAD_SEQ"},
		{"no seq", func(id string) []string { return []string{wire(id, "SRV", "ME", "MORE", "X")} }, "BAD_SEQ"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			bus := newTestBus(t)
			me := bus.join(t, "ME", WithInbox(64))
			srv := bus.fake(t)
			bus.waitClients(t, 2)
			id, out := ask(t, me, srv, t.Context())
			frames := c.frames(id)
			srv.send(frames...)
			r := await(t, out)
			var se *StreamError
			if !errors.As(r.err, &se) || !errors.Is(r.err, ErrStream) || se.Violation != c.vio {
				t.Fatalf("got %#v, %v; want a void stream (%s)", r.m, r.err, c.vio)
			}
			if r.m.Args != nil || r.m.Verb != "" || r.m.Parts != 0 {
				t.Fatalf("a short answer came back with the error: %#v", r.m)
			}
			// the rest of what the sender had to say is dropped, never delivered
			srv.send(more(id, 9, "more"), end(id, "9"), wire(id, "SRV", "ME", "OK", "X", "z"))
			if got := drainInbox(me, 150*time.Millisecond); len(got) != 0 {
				t.Fatalf("frames of a void stream reached the inbox: %d", len(got))
			}
			if st := me.RequestStats(); st.Voided != 1 {
				t.Fatalf("voided = %d", st.Voided)
			}
		})
	}
}

func TestAnERRMidStreamEndsItAsAnError(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithInbox(16))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	id, out := ask(t, me, srv, t.Context())
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "1", "a"), wire(id, "SRV", "ME", "ERR", "INTERNAL", "boom"))
	r := await(t, out)
	var re *ReplyError
	if !errors.As(r.err, &re) || re.Code != CodeInternal {
		t.Fatalf("%v", r.err)
	}
	srv.send(wire(id, "SRV", "ME", "END", "X", "1"))
	if got := drainInbox(me, 100*time.Millisecond); len(got) != 0 {
		t.Fatal("a frame after ERR got through")
	}
}

func TestSixtyFourPartsAreTheCap(t *testing.T) {
	for _, parts := range []int{64, 65} {
		t.Run(strconv.Itoa(parts), func(t *testing.T) {
			bus := newTestBus(t)
			me := bus.join(t, "ME", WithInbox(8))
			srv := bus.fake(t)
			bus.waitClients(t, 2)
			id, out := ask(t, me, srv, t.Context())
			var frames []string
			for i := 1; i <= parts; i++ {
				frames = append(frames, wire(id, "SRV", "ME", "MORE", "X", strconv.Itoa(i), "p"+strconv.Itoa(i)))
			}
			frames = append(frames, wire(id, "SRV", "ME", "END", "X", strconv.Itoa(parts)))
			srv.send(frames...)
			r := await(t, out)
			if parts == 64 {
				if r.err != nil || r.m.Parts != 64 || len(r.m.Args) != 64 || r.m.Args[63] != "p64" {
					t.Fatalf("63 parts: %v, parts %d, %d args", r.err, r.m.Parts, len(r.m.Args))
				}
				return
			}
			var se *StreamError
			if !errors.As(r.err, &se) || se.Violation != "SEQ_CAP" {
				t.Fatalf("part 65 was not refused: %v", r.err)
			}
		})
	}
}

func TestTheTimeoutRestartsOnEachPart(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithRequestTimeout(400*time.Millisecond))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	id, out := ask(t, me, srv, context.Background())
	start := time.Now()
	for i := 1; i <= 4; i++ { // 4 x 250 ms = 1 s, over the 400 ms bound, but never silent for 400 ms
		time.Sleep(250 * time.Millisecond)
		srv.send(wire(id, "SRV", "ME", "MORE", "X", strconv.Itoa(i), strconv.Itoa(i)))
	}
	srv.send(wire(id, "SRV", "ME", "END", "X", "4"))
	r := await(t, out)
	if r.err != nil || len(r.m.Args) != 4 {
		t.Fatalf("%v %v", r.m, r.err)
	}
	if time.Since(start) < 900*time.Millisecond {
		t.Fatal("test did not outlast the timeout")
	}
}

func TestSilenceAfterAPartTimesOutAndTheRestIsDropped(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithRequestTimeout(200*time.Millisecond), WithInbox(8))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	id, out := ask(t, me, srv, context.Background())
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "1", "a"))
	r := await(t, out)
	if !errors.Is(r.err, context.DeadlineExceeded) || r.m.Args != nil {
		t.Fatalf("%v %v", r.m, r.err)
	}
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "2", "b"), wire(id, "SRV", "ME", "END", "X", "2"))
	if got := drainInbox(me, 150*time.Millisecond); len(got) != 0 {
		t.Fatalf("the rest of a timed-out stream reached the inbox: %d frames", len(got))
	}
	if st := me.RequestStats(); st.Pending != 0 || st.Markers == 0 {
		t.Fatalf("%+v", st)
	}
}

func TestAWholeLateStreamIsDropped(t *testing.T) {
	bus := newTestBus(t)
	var handled atomic.Int32
	me := bus.join(t, "ME", WithInbox(16))
	me.Handle("*", func(*Request) { handled.Add(1) })
	srv := bus.fake(t)
	bus.waitClients(t, 2)

	ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
	defer cancel()
	id, out := ask(t, me, srv, ctx)
	if r := await(t, out); !errors.Is(r.err, context.DeadlineExceeded) {
		t.Fatalf("%v", r.err)
	}
	// now the answer comes, all of it
	srv.send(
		wire(id, "SRV", "ME", "MORE", "X", "1", "secret-token"),
		wire(id, "SRV", "ME", "MORE", "X", "2", "more"),
		wire(id, "SRV", "ME", "END", "X", "2"),
		wire(id, "SRV", "ME", "OK", "X", "again"),
		wire(id, "SRV", "ME", "ERR", "BUSY"),
	)
	if got := drainInbox(me, 200*time.Millisecond); len(got) != 0 || handled.Load() != 0 {
		t.Fatalf("a late stream leaked: %d to the inbox, %d to handlers", len(got), handled.Load())
	}
}

func TestACancelledStreamingRequestDropsWhatFollows(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithInbox(16))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	ctx, cancel := context.WithCancel(t.Context())
	id, out := ask(t, me, srv, ctx)
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "1", "a"))
	time.Sleep(50 * time.Millisecond)
	cancel()
	if r := await(t, out); !errors.Is(r.err, context.Canceled) {
		t.Fatalf("%v", r.err)
	}
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "2", "b"), wire(id, "SRV", "ME", "END", "X", "2"))
	if got := drainInbox(me, 150*time.Millisecond); len(got) != 0 {
		t.Fatal("the rest of a cancelled stream leaked")
	}
}

func TestOnlyTheNodeAskedMayAnswer(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithInbox(16))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	id, out := ask(t, me, srv, t.Context())
	// another node answers under the request's id: not accepted, not consumed
	srv.send(wire(id, "EVIL", "ME", "OK", "X", "forged"), wire(id, "EVIL", "ME", "MORE", "X", "1", "forged"))
	select {
	case r := <-out:
		t.Fatalf("a forged answer was accepted: %v", r)
	case <-time.After(150 * time.Millisecond):
	}
	if got := drainInbox(me, 100*time.Millisecond); len(got) != 0 {
		t.Fatalf("a stray answer went on to the inbox: %v", got)
	}
	srv.send(wire(id, "SRV", "ME", "OK", "X", "real"))
	if r := await(t, out); r.err != nil || r.m.Arg(0) != "real" {
		t.Fatalf("%v %v", r.m, r.err)
	}
}

func TestARequestStreamGivesPartsAsTheyArrive(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME")
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	type rs struct {
		r   *Replies
		err error
	}
	ch := make(chan rs, 1)
	go func() {
		r, err := me.RequestStream(t.Context(), "SRV", VerbGet, "DATA")
		ch <- rs{r, err}
	}()
	id := srv.next("SRV").ID
	got := <-ch
	if got.err != nil {
		t.Fatal(got.err)
	}
	defer got.r.Close()
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "1", "a", "b"))
	part, err := got.r.Next(t.Context())
	if err != nil || !slices.Equal(part, []string{"a", "b"}) {
		t.Fatalf("%q %v", part, err)
	}
	srv.send(wire(id, "SRV", "ME", "MORE", "X", "2", "c"), wire(id, "SRV", "ME", "END", "X", "2"))
	if part, err = got.r.Next(t.Context()); err != nil || !slices.Equal(part, []string{"c"}) {
		t.Fatalf("%q %v", part, err)
	}
	if _, err = got.r.Next(t.Context()); err != io.EOF {
		t.Fatalf("%v, want EOF", err)
	}
	if _, err = got.r.Next(t.Context()); err != io.EOF {
		t.Fatalf("%v, want EOF again", err)
	}
}

func TestAClosedReplyStreamFreesItsPlace(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithWindow(1), WithInbox(4))
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	r, err := me.RequestStream(t.Context(), "SRV", VerbGet, "DATA")
	if err != nil {
		t.Fatal(err)
	}
	id := srv.next("SRV").ID
	if _, err := me.RequestStream(t.Context(), "SRV", VerbGet, "DATA"); !errors.Is(err, ErrWindowFull) {
		t.Fatalf("a second request in a window of one: %v", err)
	}
	r.Close()
	r.Close()
	r2, err := me.RequestStream(t.Context(), "SRV", VerbGet, "DATA")
	if err != nil {
		t.Fatalf("the place was not freed: %v", err)
	}
	r2.Close()
	srv.send(wire(id, "SRV", "ME", "OK", "X", "late"))
	if got := drainInbox(me, 100*time.Millisecond); len(got) != 0 {
		t.Fatal("the answer to a closed request leaked")
	}
}

// --- sending streams ---

func TestAnswerTooBigForAFrameGoesAsAStreamTheAskerAssembles(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	var want []string
	for i := 0; i < 40; i++ { // 40 arguments: over the frame's 16, and over 4096 bytes in all
		want = append(want, strings.Repeat(string(rune('a'+i%26)), 300)+":%|")
	}
	srv.Handle(VerbGet, func(r *Request) {
		if err := r.ReplyStream("BIG", want...); err != nil {
			r.Reply(VerbErr, CodeMem)
		}
	})
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "BIG")
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(m.Args, want) || m.Parts < 2 || m.Verb != VerbOK {
		t.Fatalf("%d args, %d parts", len(m.Args), m.Parts)
	}
	var more, end int
	for _, f := range bus.relayed() {
		if len(f) > MaxFrame {
			t.Fatalf("a frame of %d bytes", len(f))
		}
		switch {
		case strings.Contains(f, ":SRV:ME:MORE:BIG:"):
			more++
		case strings.Contains(f, ":SRV:ME:END:BIG:"):
			end++
		}
	}
	if more != m.Parts || end != 1 {
		t.Fatalf("%d MORE and %d END on the wire for %d parts", more, end, m.Parts)
	}
}

func TestAShortAnswerStaysOneFrame(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) { r.ReplyStream("X", "a", "b") })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "X")
	if err != nil || m.Parts != 0 || !slices.Equal(m.Args, []string{"a", "b"}) {
		t.Fatalf("%v %v", m, err)
	}
	if count(bus, ":MORE:") != 0 {
		t.Fatal("a short answer was streamed")
	}
}

func TestStreamsHonourTheReceiversDeclaredLimit(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	var args []string
	for i := 0; i < 20; i++ {
		args = append(args, strings.Repeat("v", 100)) // 2 KB in all: one frame at 4096, many at 512
	}
	srv.Handle(VerbGet, func(r *Request) { r.ReplyStream("X", args...) })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	srv.SetPeerMaxFrame("ME", 512)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "X")
	if err != nil || !slices.Equal(m.Args, args) || m.Parts < 4 {
		t.Fatalf("%d args, %d parts, %v", len(m.Args), m.Parts, err)
	}
	for _, f := range bus.relayed() {
		if strings.Contains(f, ":SRV:ME:") && len(f) > 512 {
			t.Fatalf("a frame of %d bytes to a receiver that declared 512", len(f))
		}
	}
}

func TestAnAnswerThatCannotBeStreamedIsNeverStarted(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	errs := make(chan error, 4)
	srv.Handle(VerbGet, func(r *Request) {
		var args []string
		switch r.Msg.Noun {
		case "ONEBIG": // one argument that fills more than a frame
			args = []string{strings.Repeat("x", MaxFrame)}
		case "TOOMANY": // 65 parts: one argument each, too big to share a frame
			for i := 0; i < 65; i++ {
				args = append(args, strings.Repeat("x", 3000))
			}
		}
		err := r.ReplyStream("X", args...)
		errs <- err
		if err != nil {
			r.Reply(VerbErr, CodeMem)
		}
	})
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	for _, noun := range []string{"ONEBIG", "TOOMANY"} {
		before := count(bus, ":SRV:ME:")
		_, err := me.Request(t.Context(), "SRV", VerbGet, noun)
		var re *ReplyError
		if !errors.As(err, &re) || re.Code != CodeMem {
			t.Fatalf("%s: %v, want ERR:MEM", noun, err)
		}
		if e := <-errs; !errors.Is(e, ErrTooBig) {
			t.Fatalf("%s: ReplyStream said %v", noun, e)
		}
		if got := count(bus, ":SRV:ME:") - before; got != 1 || count(bus, ":MORE:") != 0 {
			t.Fatalf("%s: %d frames went out for an answer that cannot be sent", noun, got)
		}
	}
}

func TestANodeActionAnswersLargeResultsAsAStream(t *testing.T) {
	bus := newTestBus(t)
	c := New("LISTER", bus.URL, WithReconnect(0), quiet())
	n := NewNode(c, NodeInfo{Class: ClassNode, Product: "lister", Version: "1"})
	var rows []string
	for i := 0; i < 100; i++ {
		rows = append(rows, fmt.Sprintf("ROW|%d|%s", i, strings.Repeat("r", 80)))
	}
	n.Action("LIST", None(), "every row", func(*Request, string) ([]string, error) { return rows, nil })
	n.Action("HUGE", None(), "more than can be sent", func(*Request, string) ([]string, error) {
		return []string{strings.Repeat("x", MaxFrame)}, nil
	})
	mustf(t, c.Connect(t.Context()), "connect")
	t.Cleanup(func() { c.Close() })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "LISTER", VerbDo, "LIST")
	if err != nil || !slices.Equal(m.Args, rows) || m.Parts == 0 {
		t.Fatalf("%d rows, %d parts, %v", len(m.Args), m.Parts, err)
	}
	var re *ReplyError
	if _, err := me.Request(t.Context(), "LISTER", VerbDo, "HUGE"); !errors.As(err, &re) || re.Code != CodeMem {
		t.Fatalf("an unsendable result: %v", err)
	}
}

// --- answering from the inbox ---

// An inbox-driven service reads requests one at a time, and answers a long
// list as a stream through Client.ReplyStream.
func TestAnInboxServiceStreamsALongList(t *testing.T) {
	bus := newTestBus(t)
	srv := New("SRV", bus.URL, WithReconnect(0), WithInbox(16), quiet())
	mustf(t, srv.Connect(t.Context()), "connect")
	t.Cleanup(func() { srv.Close() })
	var rows []string
	for i := 0; i < 60; i++ {
		rows = append(rows, fmt.Sprintf("ROW|%d|%s", i, strings.Repeat("r", 200)))
	}
	go func() {
		for m := range srv.Inbox() {
			if m.Verb != VerbGet {
				continue
			}
			var err error
			switch m.Noun {
			case "LIST":
				err = srv.ReplyStream(m, "LIST", rows...)
			case "SHORT":
				err = srv.ReplyStream(m, "SHORT", "a", "b")
			case "BAD":
				err = srv.Reply(m, VerbErr, CodeArg, "no")
			}
			if err != nil {
				srv.Reply(m, VerbErr, CodeMem)
			}
		}
	}()
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "LIST")
	if err != nil || !slices.Equal(m.Args, rows) || m.Parts < 2 {
		t.Fatalf("%d args, %d parts, %v", len(m.Args), m.Parts, err)
	}
	m, err = me.Request(t.Context(), "SRV", VerbGet, "SHORT")
	if err != nil || m.Parts != 0 || !slices.Equal(m.Args, []string{"a", "b"}) {
		t.Fatalf("%v %v", m, err)
	}
	_, err = me.Request(t.Context(), "SRV", VerbGet, "BAD")
	var re *ReplyError
	if !errors.As(err, &re) || re.Code != CodeArg {
		t.Fatalf("%v", err)
	}
}

func TestInboxReplyStreamKeepsTheSixtyFourPartCap(t *testing.T) {
	bus := newTestBus(t)
	srv := New("SRV", bus.URL, WithReconnect(0), WithInbox(16), quiet())
	mustf(t, srv.Connect(t.Context()), "connect")
	t.Cleanup(func() { srv.Close() })
	errs := make(chan error, 4)
	go func() {
		for m := range srv.Inbox() {
			var args []string
			n := 63
			if m.Noun == "TOOMANY" {
				n = 65
			}
			for i := 0; i < n; i++ {
				args = append(args, strings.Repeat("x", 3000)) // one to a frame
			}
			err := srv.ReplyStream(m, "X", args...)
			errs <- err
			if err != nil {
				srv.Reply(m, VerbErr, CodeMem)
			}
		}
	}()
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "FULL")
	if err != nil || len(m.Args) != 63 || m.Parts != MaxMore-1 || <-errs != nil {
		t.Fatalf("63 parts: %d args, %d parts, %v", len(m.Args), m.Parts, err)
	}
	before := count(bus, ":SRV:ME:")
	_, err = me.Request(t.Context(), "SRV", VerbGet, "TOOMANY")
	var re *ReplyError
	if !errors.As(err, &re) || re.Code != CodeMem || !errors.Is(<-errs, ErrTooBig) {
		t.Fatalf("65 parts: %v", err)
	}
	if got := count(bus, ":SRV:ME:") - before; got != 1 {
		t.Fatalf("%d frames for an answer that cannot be sent", got)
	}
}

func TestInboxReplyStreamHonoursTheAskersLimit(t *testing.T) {
	bus := newTestBus(t)
	srv := New("SRV", bus.URL, WithReconnect(0), WithInbox(16), quiet())
	mustf(t, srv.Connect(t.Context()), "connect")
	t.Cleanup(func() { srv.Close() })
	var args []string
	for i := 0; i < 20; i++ {
		args = append(args, strings.Repeat("v", 100))
	}
	go func() {
		for m := range srv.Inbox() {
			srv.ReplyStream(m, "X", args...)
		}
	}()
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	srv.SetPeerMaxFrame("ME", 512)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "X")
	if err != nil || !slices.Equal(m.Args, args) || m.Parts < 4 {
		t.Fatalf("%d args, %d parts, %v", len(m.Args), m.Parts, err)
	}
	for _, f := range bus.relayed() {
		if strings.Contains(f, ":SRV:ME:") && len(f) > 512 {
			t.Fatalf("a frame of %d bytes", len(f))
		}
	}
}

// A reply of exactly MaxMore parts is MaxMore+1 frames (the END) and goes out;
// one part more is ErrTooBig, which callers answer ERR:MEM (second review, Low 1).
func TestPlanStreamAtTheSixtyFourPartCap(t *testing.T) {
	big := strings.Repeat("x", 3000) // one argument to a frame
	for _, parts := range []int{63, 64, 65} {
		args := make([]string, parts)
		for i := range args {
			args[i] = big
		}
		frames, err := planStream(4096, "1", "SRV", "ME", "X", args)
		if parts == 65 {
			if !errors.Is(err, ErrTooBig) {
				t.Fatalf("65 parts: %v, want ErrTooBig", err)
			}
			continue
		}
		if err != nil || len(frames) != parts+1 {
			t.Fatalf("%d parts: %d frames, %v", parts, len(frames), err)
		}
	}
}

func TestReplyStreamOfSixtyFourPartsIsAssembledByTheAsker(t *testing.T) {
	bus := newTestBus(t)
	srv := New("SRV", bus.URL, WithReconnect(0), WithInbox(16), quiet())
	mustf(t, srv.Connect(t.Context()), "connect")
	t.Cleanup(func() { srv.Close() })
	errs := make(chan error, 1)
	go func() {
		for m := range srv.Inbox() {
			args := make([]string, 64)
			for i := range args {
				args[i] = strings.Repeat("x", 3000)
			}
			errs <- srv.ReplyStream(m, "X", args...)
		}
	}()
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	m, err := me.Request(t.Context(), "SRV", VerbGet, "FULL")
	if err != nil || len(m.Args) != 64 || m.Parts != MaxMore || <-errs != nil {
		t.Fatalf("64 parts: %d args, %d parts, %v", len(m.Args), m.Parts, err)
	}
}
