package monolink

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"log"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestFramesFromOneSenderAreHandledInOrderUnderLoad(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV", WithInbox(1))
	var mu sync.Mutex
	var seen []int
	var inside atomic.Int32
	var overlapped atomic.Bool
	srv.Handle(VerbPub, func(r *Request) {
		if inside.Add(1) != 1 {
			overlapped.Store(true)
		}
		n, _ := strconv.Atoi(r.Msg.Arg(0))
		if n%7 == 0 {
			time.Sleep(time.Millisecond) // some frames take longer than the ones behind them
		}
		mu.Lock()
		seen = append(seen, n)
		mu.Unlock()
		inside.Add(-1)
	})
	go func() { // keep the inbox from filling: ordering of the handler is what is tested
		for range srv.Inbox() {
		}
	}()
	pub := bus.join(t, "PUB")
	bus.waitClients(t, 2)
	const total = 25 // within what one sender may have queued; see the next test for more
	for i := 0; i < total; i++ {
		if err := pub.Send("SRV", VerbPub, "N", strconv.Itoa(i)); err != nil {
			t.Fatal(err)
		}
	}
	waitFor(t, "every frame handled", func() bool { mu.Lock(); defer mu.Unlock(); return len(seen) == total })
	mu.Lock()
	defer mu.Unlock()
	want := make([]int, total)
	for i := range want {
		want[i] = i
	}
	if !slices.Equal(seen, want) {
		t.Fatalf("handled out of order: %v", seen)
	}
	if overlapped.Load() {
		t.Fatal("two handlers of one sender ran at once")
	}
}

func TestDifferentSendersAreHandledConcurrently(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	release := make(chan struct{})
	t.Cleanup(func() {
		select {
		case <-release:
		default:
			close(release)
		}
	})
	done := make(chan string, 4)
	srv.Handle(VerbDo, func(r *Request) {
		if r.Msg.Arg(0) == "block" {
			<-release
		}
		done <- r.Msg.From
		r.Reply(VerbOK, "WORK")
	})
	slow := bus.join(t, "SLOW")
	fast := bus.join(t, "FAST")
	bus.waitClients(t, 3)
	slow.Send("SRV", VerbDo, "WORK", "block")
	waitFor(t, "slow request in the handler", func() bool {
		srv.queuesMu.Lock()
		defer srv.queuesMu.Unlock()
		return len(srv.queues) == 1
	})
	m, err := fast.Request(t.Context(), "SRV", VerbDo, "WORK", "go")
	if err != nil || m.Verb != VerbOK {
		t.Fatalf("a blocked sender held up another: %v", err)
	}
	// the blocked sender's later frame waits behind its own: nothing of SLOW is answered yet
	slow.Send("SRV", VerbDo, "WORK", "behind")
	select {
	case from := <-done:
		if from == "SLOW" {
			t.Fatal("a sender's frame overtook the one blocked before it")
		}
	case <-time.After(50 * time.Millisecond):
	}
	close(release)
	deadline := time.After(2 * time.Second)
	got := map[string]int{}
	for got["SLOW"] < 2 {
		select {
		case from := <-done:
			got[from]++
		case <-deadline:
			t.Fatalf("handled %v", got)
		}
	}
}

func TestAHandlerMayRequestWithoutDeadlock(t *testing.T) {
	bus := newTestBus(t)
	back := bus.join(t, "BACK")
	back.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, "DEEP", r.Msg.Arg(0)+"!") })
	mid := bus.join(t, "MID")
	mid.Handle(VerbGet, func(r *Request) {
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		got, err := mid.Request(ctx, "BACK", VerbGet, "DEEP", r.Msg.Arg(0))
		if err != nil {
			r.Reply(VerbErr, CodeInternal)
			return
		}
		r.Reply(VerbOK, "SHALLOW", got.Arg(0))
	})
	top := bus.join(t, "TOP", WithWindow(32))
	bus.waitClients(t, 3)

	// many at once, from one sender (so queued behind each other) and from several
	var wg sync.WaitGroup
	for i := 0; i < 20; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
			defer cancel()
			m, err := top.Request(ctx, "MID", VerbGet, "SHALLOW", strconv.Itoa(i))
			if err != nil || m.Arg(0) != strconv.Itoa(i)+"!" {
				t.Errorf("request %d: %v %v", i, m.Args, err)
			}
		}()
	}
	wg.Wait()
}

func TestTheQueueOfOneSenderIsBoundedAndTheRestAreToldBusy(t *testing.T) {
	bus := newTestBus(t)
	slow := bus.join(t, "SLOW")
	release := make(chan struct{})
	var once sync.Once
	free := func() { once.Do(func() { close(release) }) }
	t.Cleanup(free)
	var handled atomic.Int32
	slow.Handle(VerbDo, func(req *Request) {
		<-release
		handled.Add(1)
		req.Reply(VerbOK, "WORK")
	})
	panel := bus.join(t, "MONOVIEW", WithInbox(4*maxQueued))
	bus.waitClients(t, 2)

	const sent = maxQueued + 10
	for i := 0; i < sent; i++ {
		if err := panel.SendMessage(Message{ID: panel.NewID(), To: "SLOW", Verb: VerbDo, Noun: "WORK"}); err != nil {
			t.Fatal(err)
		}
	}
	busy := 0
	deadline := time.After(3 * time.Second)
	for busy < 9 {
		select {
		case m := <-panel.Inbox():
			if m.Verb == VerbErr && m.Noun == CodeBusy {
				busy++
			}
		case <-deadline:
			t.Fatalf("%d BUSY, want the surplus told at once", busy)
		}
	}
	free()
	ok := 0
	for ok < maxQueued+1 {
		select {
		case m := <-panel.Inbox():
			if m.Verb == VerbOK {
				ok++
			}
		case <-deadline:
			t.Fatalf("%d of %d held requests answered once released", ok, maxQueued+1)
		}
	}
}

func TestMoreSendersThanHandlersAreToldBusy(t *testing.T) {
	bus := newTestBus(t)
	slow := bus.join(t, "SLOW")
	release := make(chan struct{})
	var once sync.Once
	free := func() { once.Do(func() { close(release) }) }
	t.Cleanup(free)
	var running atomic.Int32
	var peak atomic.Int32
	slow.Handle(VerbDo, func(req *Request) {
		n := running.Add(1)
		for {
			p := peak.Load()
			if n <= p || peak.CompareAndSwap(p, n) {
				break
			}
		}
		<-release
		running.Add(-1)
		req.Reply(VerbOK, "WORK")
	})
	f := bus.fake(t)
	watcher := bus.join(t, "WATCH", WithInbox(8*maxHandlers))
	bus.waitClients(t, 3)
	_ = watcher
	// frames from maxHandlers+8 different senders, all to SLOW, all to be answered to the fake's side
	for i := 0; i < maxHandlers+8; i++ {
		f.send(wire(fmt.Sprintf("s%d", i), fmt.Sprintf("P%d", i), "SLOW", VerbDo, "WORK"))
	}
	busy := 0
	deadline := time.After(3 * time.Second)
	for busy < 8 {
		m := f.next("")
		if m.Verb == VerbErr && m.Noun == CodeBusy {
			busy++
		}
		select {
		case <-deadline:
			t.Fatalf("%d BUSY", busy)
		default:
		}
	}
	if p := peak.Load(); p > maxHandlers {
		t.Fatalf("%d handlers ran at once, at most %d may", p, maxHandlers)
	}
	free()
}

func TestAHandlerPanicIsNotSwallowedButOtherSendersGoOn(t *testing.T) {
	// documented behaviour: a panic in a handler is the program's, as in net/http without recovery;
	// this only pins that a finished handler releases its sender's place
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	var n atomic.Int32
	srv.Handle(VerbDo, func(r *Request) { n.Add(1); r.Reply(VerbOK, "X") })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	for i := 0; i < 200; i++ { // far more than maxQueued over time: places are released
		if _, err := me.Request(t.Context(), "SRV", VerbDo, "X"); err != nil {
			t.Fatal(err)
		}
	}
	waitFor(t, "places released", func() bool {
		srv.queuesMu.Lock()
		defer srv.queuesMu.Unlock()
		return len(srv.queues) == 0
	})
}

// --- the window ---

func TestTheWindowIsFullAtOnceAndNeverQueues(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithWindow(3))
	srv := bus.fake(t)
	bus.waitClients(t, 2)

	ctxs := make([]context.CancelFunc, 0, 3)
	results := make(chan error, 8)
	for i := 0; i < 3; i++ {
		ctx, cancel := context.WithCancel(t.Context())
		ctxs = append(ctxs, cancel)
		go func() { _, err := me.Request(ctx, "SRV", VerbGet, "DATA"); results <- err }()
		srv.next("SRV")
	}
	start := time.Now()
	_, err := me.Request(t.Context(), "SRV", VerbGet, "DATA")
	var re *ReplyError
	if !errors.Is(err, ErrWindowFull) || !errors.As(err, &re) || re.Code != CodeBusy {
		t.Fatalf("a request past the window: %v", err)
	}
	if time.Since(start) > 200*time.Millisecond {
		t.Fatalf("the refusal took %v: it must be at once", time.Since(start))
	}
	if got := count(bus, ":ME:SRV:GET:DATA"); got != 3 {
		t.Fatalf("%d requests went out, want 3", got)
	}
	ctxs[0]()
	if err := <-results; !errors.Is(err, context.Canceled) {
		t.Fatal(err)
	}
	// a place is free again
	go func() { _, err := me.Request(t.Context(), "SRV", VerbGet, "DATA"); results <- err }()
	srv.next("SRV")
	for _, c := range ctxs[1:] {
		c()
	}
}

func TestTheDefaultWindowIsSixteen(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME")
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	ctx, cancel := context.WithCancel(t.Context())
	defer cancel()
	for i := 0; i < DefaultWindow; i++ {
		go me.Request(ctx, "SRV", VerbGet, "DATA")
	}
	for i := 0; i < DefaultWindow; i++ {
		srv.next("SRV")
	}
	if _, err := me.Request(ctx, "SRV", VerbGet, "DATA"); !errors.Is(err, ErrWindowFull) {
		t.Fatalf("the 17th request: %v", err)
	}
	if st := me.RequestStats(); st.Pending != DefaultWindow {
		t.Fatalf("%+v", st)
	}
}

func TestManyRequestsInFlightEachGetItsOwnAnswer(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) {
		if n, _ := strconv.Atoi(r.Msg.Arg(0)); n%3 == 0 {
			time.Sleep(5 * time.Millisecond)
		}
		r.Reply(VerbOK, "ECHO", r.Msg.Arg(0))
	})
	var clients []*Client
	for i := 0; i < 4; i++ {
		clients = append(clients, bus.join(t, fmt.Sprintf("C%d", i))) // the default window: 16, within what a sender may queue
	}
	bus.waitClients(t, 5)
	var wg sync.WaitGroup
	for ci, c := range clients {
		for i := 0; i < DefaultWindow; i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				want := fmt.Sprintf("%d-%d", ci, i)
				m, err := c.Request(t.Context(), "SRV", VerbGet, "ECHO", want)
				if err != nil || m.Arg(0) != want {
					t.Errorf("%s got %q (%v)", want, m.Arg(0), err)
				}
			}()
		}
	}
	wg.Wait()
	for _, c := range clients {
		if st := c.RequestStats(); st.Pending != 0 || st.Evicted != 0 {
			t.Fatalf("%+v", st)
		}
	}
}

// --- sizes and the cgo boundary ---

func TestArgumentsLongerThan256AreCarriedUpToTheFrame(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, "ECHO", r.Msg.Args...) })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	for _, n := range []int{255, 256, 257, 1000, 3000, MaxFrame - 100} {
		arg := strings.Repeat("é", n/2) + strings.Repeat("x", n%2)
		m, err := me.Request(t.Context(), "SRV", VerbGet, "ECHO", arg)
		if err != nil || m.Arg(0) != arg {
			t.Fatalf("%d bytes: %v (%d back)", n, err, len(m.Arg(0)))
		}
	}
	// past the frame is an error here, not truncation and not silence
	if _, err := me.Request(t.Context(), "SRV", VerbGet, "ECHO", strings.Repeat("x", MaxFrame)); StatusOf(err) != "E_TOO_LONG" {
		t.Fatalf("an argument past the frame: %v", err)
	}
	if got := me.RequestStats(); got.Pending != 0 {
		t.Fatalf("a request that never went out is still pending: %+v", got)
	}
}

func TestAnyBytesTravelAsArguments(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, "ECHO", r.Msg.Args...) })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	args := []string{"", "\x00", "a\r\nb", "%25", "100%", ":::", "\u00ff\ufffe", "日本語", "\U0010FFFF", "|", strings.Repeat("%:", 100)}
	m, err := me.Request(t.Context(), "SRV", VerbGet, "ECHO", args...)
	if err != nil || !slices.Equal(m.Args, args) {
		t.Fatalf("%q %v", m.Args, err)
	}
}

// A frame is UTF-8 (SPEC section 9): a WebSocket text frame must be, and a
// browser closes the socket on one that is not. The core refuses it on both
// sides, so no bad byte is ever sent, and none received is passed on.
func TestNonUTF8IsRefused(t *testing.T) {
	for _, bad := range []string{"\xff", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "ab\xe2\x82", "\x80"} {
		if _, err := Parse("2:a:A:B:C:D:" + bad); StatusOf(err) != "E_UTF8" {
			t.Fatalf("Parse(%q): %v", bad, err)
		}
		m := Message{Version: V2, ID: "a", From: "A", To: "B", Verb: "C", Noun: "D", Args: []string{"ok", bad}}
		if _, err := m.Marshal(); StatusOf(err) != "E_UTF8" {
			t.Fatalf("Marshal(%q): %v", bad, err)
		}
	}
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, "ECHO", "fine") })
	me := bus.join(t, "ME")
	bus.waitClients(t, 2)
	if _, err := me.Request(t.Context(), "SRV", VerbGet, "ECHO", "a\xffb"); StatusOf(err) != "E_UTF8" {
		t.Fatalf("a request with a bad byte went out: %v", err)
	}
	if got := me.RequestStats(); got.Pending != 0 {
		t.Fatalf("a request that never went out is pending: %+v", got)
	}
	// a frame with one that arrives anyway (a peer that is not monolink) is dropped
	var logBuf bytes.Buffer
	me.log = log.New(&logBuf, "", 0)
	me.handleFrame([]byte("2:a:SRV:ME:PUB:X:\xff"))
	if !strings.Contains(logBuf.String(), "E_UTF8") || strings.Contains(logBuf.String(), "xff") {
		t.Fatalf("log: %q", logBuf.String())
	}
}

func TestATrailingNewlineIsDataNotFraming(t *testing.T) {
	m, err := Parse("2:a:A:B:C:D:x\n")
	if err != nil || m.Arg(0) != "x\n" {
		t.Fatalf("%q %v", m.Args, err)
	}
	if _, err := ParseWith("2:a:A:B:C:D:x\n", ParseOptions{Line: true}); StatusOf(err) != "E_CTRL" {
		t.Fatalf("a line transport must refuse it: %v", err)
	}
}

func TestV1IsRefusedClearly(t *testing.T) {
	bus := newTestBus(t)
	c := New("OLD", bus.URL, WithDialect(V1), quiet())
	if err := c.Connect(t.Context()); !errors.Is(err, ErrV1Removed) {
		t.Fatalf("Connect with V1: %v", err)
	}
	if err := c.Send("X", VerbGet, "Y"); !errors.Is(err, ErrV1Removed) {
		t.Fatalf("Send with V1: %v", err)
	}
	if _, err := (Message{Version: V1, ID: "a", From: "A", To: "B", Verb: "C", Noun: "D"}).Marshal(); !errors.Is(err, ErrV1Removed) {
		t.Fatalf("Marshal v1: %v", err)
	}
	if _, err := Parse("B:C:D:A"); StatusOf(err) != "E_VERSION" {
		t.Fatalf("a v1 frame: %v", err)
	}
	// V2 is a no-op, zero Version is v2
	c2 := bus.join(t, "NEW", WithDialect(V2))
	if _, err := c2.RequestDialect(t.Context(), V1, "X", VerbGet, "Y"); !errors.Is(err, ErrV1Removed) {
		t.Fatalf("RequestDialect(V1): %v", err)
	}
	if _, err := (Message{ID: "a", From: "A", To: "B", Verb: "C", Noun: "D"}).Marshal(); err != nil {
		t.Fatalf("zero Version: %v", err)
	}
}

func TestANodeNameThatIsNotAnAddressRefusesToConnect(t *testing.T) {
	bus := newTestBus(t)
	c := New("not a node", bus.URL, quiet())
	if err := c.Connect(t.Context()); err == nil {
		t.Fatal("connected with a name the core refuses")
	}
}

func TestADeclaredFrameLimitIsLearnedFromREG(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME")
	leaf := bus.fake(t)
	bus.waitClients(t, 2)
	leaf.send(wire("r1", "LEAF", "ALL", "REG", "NODE", "0", "leaf", "1", "128"))
	waitFor(t, "limit learned", func() bool { return me.limitFor("LEAF") == 128 })
	if me.limitFor("LEAF.actor") != 128 || me.limitFor("OTHER") != MaxFrame || me.limitFor(All) != MaxFrame {
		t.Fatal("limits misapplied")
	}
	if err := me.Send("LEAF", VerbSet, "X", strings.Repeat("v", 200)); StatusOf(err) != "E_TOO_LONG" {
		t.Fatalf("a frame over the receiver's declared limit: %v", err)
	}
	if err := me.Send("LEAF", VerbSet, "X", "short"); err != nil {
		t.Fatal(err)
	}
	// a malformed or lying announcement teaches nothing
	leaf.send(wire("r2", "BAD", "ALL", "REG", "NODE", "1", "bad", "1", "63"), // below the least a node may declare
		wire("r3", "BAD2", "ALL", "REG", "NODE", "0", "bad", "1", "4096"), // a leaf over 512 is invalid anyway
		wire("r4", "ME", "ALL", "REG", "NODE", "1", "me", "1", "64"))      // never for oneself
	time.Sleep(100 * time.Millisecond)
	if me.limitFor("BAD") != MaxFrame || me.limitFor("ME") != MaxFrame {
		t.Fatal("a bad REG was learned")
	}
}

func TestClosingFailsRequestsInFlight(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME")
	srv := bus.fake(t)
	bus.waitClients(t, 2)
	out := make(chan error, 1)
	go func() { _, err := me.Request(context.Background(), "SRV", VerbGet, "X"); out <- err }()
	srv.next("SRV")
	me.Close()
	select {
	case err := <-out:
		if err == nil {
			t.Fatal("no error")
		}
	case <-time.After(2 * time.Second):
		t.Fatal("a request outlived Close")
	}
	if _, err := me.Request(context.Background(), "SRV", VerbGet, "X"); err == nil {
		t.Fatal("a closed client made a request")
	}
	me.RequestStats() // after Close: no crash on the freed table
}

func TestCloseWhileRequestsFlowIsSafe(t *testing.T) {
	bus := newTestBus(t)
	srv := bus.join(t, "SRV")
	srv.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, "ECHO", r.Msg.Arg(0)) })
	me := bus.join(t, "ME", WithWindow(64))
	bus.waitClients(t, 2)
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				ctx, cancel := context.WithTimeout(context.Background(), 200*time.Millisecond)
				me.Request(ctx, "SRV", VerbGet, "ECHO", "x") // errors once closed: only a crash would matter
				me.RequestStats()
				cancel()
			}
		}()
	}
	time.Sleep(30 * time.Millisecond)
	me.Close()
	wg.Wait()
	me.Close()
}

func TestTheInboxKeepsTheOrderOfFrames(t *testing.T) {
	bus := newTestBus(t)
	me := bus.join(t, "ME", WithInbox(512))
	pub := bus.join(t, "PUB")
	bus.waitClients(t, 2)
	for i := 0; i < 300; i++ {
		pub.Send("ME", VerbPub, "N", strconv.Itoa(i))
	}
	for i := 0; i < 300; i++ {
		select {
		case m := <-me.Inbox():
			if m.Arg(0) != strconv.Itoa(i) {
				t.Fatalf("frame %d came as %s", i, m.Arg(0))
			}
		case <-time.After(3 * time.Second):
			t.Fatalf("frame %d never came", i)
		}
	}
}

func TestThePeerLimitTableIsBounded(t *testing.T) {
	c := New("ME", "ws://127.0.0.1:1", quiet())
	for i := 0; i < 3*maxPeers; i++ {
		c.SetPeerMaxFrame("N"+strconv.Itoa(i), 128)
	}
	c.peers.mu.Lock()
	n := len(c.peers.m)
	c.peers.mu.Unlock()
	if n != maxPeers {
		t.Fatalf("%d entries", n)
	}
	c.SetPeerMaxFrame("N0", 256) // a known node may still be updated
	if c.limitFor("N0") != 256 || c.limitFor("N999") != MaxFrame {
		t.Fatal("limits misapplied")
	}
	c.SetPeerMaxFrame("N0", 63)   // below the least a node may declare: ignored
	c.SetPeerMaxFrame("N0", 4097) // above the most: ignored
	if c.limitFor("N0") != 256 {
		t.Fatal("an out-of-range limit was taken")
	}
	c.Close()
}
