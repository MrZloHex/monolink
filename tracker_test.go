package monolink

import (
	"strconv"
	"sync"
	"testing"
	"time"
)

// t0 is the tests' now, a moment after the tracker under test was made (a
// tracker counts from its birth); newT sets it.
var t0 time.Time

func newT(t *testing.T, capacity int) *Tracker {
	t.Helper()
	t0 = time.Now().Add(time.Second)
	tr, err := NewTracker(capacity)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(tr.Close)
	return tr
}

func route(tr *Tracker, frame string, at time.Time) Verdict { return tr.Route([]byte(frame), at) }

func TestTrackerAnswersOneFrameRequests(t *testing.T) {
	tr := newT(t, 4)
	if err := tr.Open("a1", "SRV", t0, time.Minute); err != nil {
		t.Fatal(err)
	}
	if v := route(tr, "2:a1:SRV:ME:OK:X:1", t0); v.Kind != Done || v.ID != "a1" {
		t.Fatalf("%+v", v)
	}
	if tr.Pending() != 0 {
		t.Fatal("a finished request is still awaited")
	}
	// Nothing is remembered: the same frame again is unasked, and the id is free.
	if v := route(tr, "2:a1:SRV:ME:OK:X:1", t0); v.Kind != Unasked {
		t.Fatalf("%+v", v)
	}
	if err := tr.Open("a1", "SRV", t0, time.Minute); err != nil {
		t.Fatalf("an id finished is free again: %v", err)
	}
	if v := route(tr, "2:a1:SRV:ME:ERR:NAC", t0); v.Kind != Done {
		t.Fatalf("%+v", v)
	}
}

func TestTrackerRulesAStreamLikeTheCore(t *testing.T) {
	tr := newT(t, 4)
	tr.Open("s1", "SRV", t0, time.Minute)
	for i, f := range []string{"2:s1:SRV:ME:MORE:L:1:a", "2:s1:SRV:ME:MORE:L:2:b:c"} {
		if v := route(tr, f, t0); v.Kind != Part || v.Seq != i+1 {
			t.Fatalf("part %d: %+v", i+1, v)
		}
	}
	if v := route(tr, "2:s1:SRV:ME:END:L:2", t0); v.Kind != Done || v.Seq != 2 {
		t.Fatalf("%+v", v)
	}
	if v := route(tr, "2:s1:SRV:ME:MORE:L:3", t0); v.Kind != Unasked {
		t.Fatalf("a part after END: %+v", v)
	}
}

func TestTrackerVoidsWhatBreaksTheRules(t *testing.T) {
	cases := []struct {
		name, violation string
		frames          []string
	}{
		{"gap", "GAP", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:MORE:L:3"}},
		{"duplicate", "DUPLICATE", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:MORE:L:1"}},
		{"first not 1", "GAP", []string{"2:v:SRV:ME:MORE:L:2"}},
		{"seq zero", "SEQ_ZERO", []string{"2:v:SRV:ME:MORE:L:0"}},
		{"noun changed", "NOUN_CHANGED", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:MORE:M:2"}},
		{"count mismatch", "COUNT_MISMATCH", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:END:L:2"}},
		{"END first", "END_FIRST", []string{"2:v:SRV:ME:END:L:1"}},
		{"END with extra", "BAD_END", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:END:L:1:x"}},
		{"OK inside a stream", "MIXED", []string{"2:v:SRV:ME:MORE:L:1", "2:v:SRV:ME:OK:L"}},
		{"seq not a number", "BAD_SEQ", []string{"2:v:SRV:ME:MORE:L:x"}},
		{"leading zero", "BAD_SEQ", []string{"2:v:SRV:ME:MORE:L:01"}},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			tr := newT(t, 4)
			tr.Open("v", "SRV", t0, time.Minute)
			var v Verdict
			for i, f := range c.frames {
				v = route(tr, f, t0)
				if i < len(c.frames)-1 && v.Kind != Part {
					t.Fatalf("frame %d: %+v", i+1, v)
				}
			}
			if v.Kind != Void || v.Violation != c.violation || v.ID != "v" {
				t.Fatalf("%+v, want Void %s", v, c.violation)
			}
			if tr.Pending() != 0 {
				t.Fatal("a voided request is still awaited")
			}
			// Everything further under the id is unasked: the asker was told once.
			for _, f := range []string{"2:v:SRV:ME:MORE:L:9", "2:v:SRV:ME:END:L:1", "2:v:SRV:ME:ERR:INTERNAL", "2:v:SRV:ME:OK:L"} {
				if v := route(tr, f, t0); v.Kind != Unasked {
					t.Fatalf("after the void, %q: %+v", f, v)
				}
			}
		})
	}
}

func TestTrackerAllowsSixtyFourPartsAndNoMore(t *testing.T) {
	tr := newT(t, 2)
	tr.Open("m", "SRV", t0, time.Minute)
	for i := 1; i <= MaxMore; i++ {
		if v := route(tr, "2:m:SRV:ME:MORE:L:"+strconv.Itoa(i), t0); v.Kind != Part {
			t.Fatalf("part %d: %+v", i, v)
		}
	}
	if v := route(tr, "2:m:SRV:ME:MORE:L:65", t0); v.Kind != Void || v.Violation != "SEQ_CAP" {
		t.Fatalf("the 65th part: %+v", v)
	}
	tr.Open("m", "SRV", t0, time.Minute)
	for i := 1; i <= MaxMore; i++ {
		route(tr, "2:m:SRV:ME:MORE:L:"+strconv.Itoa(i), t0)
	}
	if v := route(tr, "2:m:SRV:ME:END:L:64", t0); v.Kind != Done || v.Seq != 64 {
		t.Fatalf("END of 64: %+v", v)
	}
}

func TestTrackerAnswersOnlyFromTheNodeAsked(t *testing.T) {
	tr := newT(t, 4)
	tr.Open("x", "SRV", t0, time.Minute)
	if v := route(tr, "2:x:OTHER:ME:OK:L", t0); v.Kind != Stray {
		t.Fatalf("%+v", v)
	}
	if v := route(tr, "2:x:OTHER:ME:MORE:L:1", t0); v.Kind != Stray {
		t.Fatalf("%+v", v)
	}
	if tr.Pending() != 1 {
		t.Fatal("a stray spent the request")
	}
	// The real answer still comes, and the stream state was not touched.
	if v := route(tr, "2:x:SRV:ME:MORE:L:1", t0); v.Kind != Part {
		t.Fatalf("%+v", v)
	}
	// An actor on the sender changes nothing: the node answers for all its actors.
	if v := route(tr, "2:x:SRV.dasha:ME:END:L:1", t0); v.Kind != Done {
		t.Fatalf("%+v", v)
	}
}

func TestTrackerIgnoresWhatIsNotAReply(t *testing.T) {
	tr := newT(t, 4)
	tr.Open("r", "SRV", t0, time.Minute)
	for _, f := range []string{"2:r:SRV:ME:GET:X", "2:r:SRV:ME:PUB:X", "2:r:SRV:ME:PONG:PING", "", "garbage", "2:r:SRV", "1:r:SRV:ME:OK:X"} {
		if v := route(tr, f, t0); v.Kind != Unasked {
			t.Fatalf("%q: %+v", f, v)
		}
	}
	if tr.Pending() != 1 {
		t.Fatal("something that is no reply spent the request")
	}
}

func TestTrackerHoldsItsCapacity(t *testing.T) {
	tr := newT(t, 3)
	for i := 0; i < 3; i++ {
		if err := tr.Open("i"+strconv.Itoa(i), "SRV", t0, time.Minute); err != nil {
			t.Fatal(err)
		}
	}
	if err := tr.Open("i9", "SRV", t0, time.Minute); err != ErrWindowFull {
		t.Fatalf("a fourth request: %v", err)
	}
	if err := tr.Open("i0", "OTHER", t0, time.Minute); err != ErrIDInUse {
		t.Fatalf("an id awaited, put to another node: %v", err)
	}
	route(tr, "2:i1:SRV:ME:OK:X", t0)
	if err := tr.Open("i9", "SRV", t0, time.Minute); err != nil {
		t.Fatalf("a place freed: %v", err)
	}
	if err := tr.Open("TOOLONGID", "SRV", t0, time.Minute); err == nil {
		t.Fatal("an id the core refuses was taken")
	}
	if err := tr.Open("ok", "ALL", t0, time.Minute); err == nil {
		t.Fatal("a request to ALL was taken")
	}
}

func TestTrackerRetryStartsOver(t *testing.T) {
	tr := newT(t, 2)
	tr.Open("t", "SRV", t0, time.Minute)
	route(tr, "2:t:SRV:ME:MORE:L:1", t0)
	if !tr.Retry("t", t0, time.Minute) {
		t.Fatal("retry of an awaited id")
	}
	if v := route(tr, "2:t:SRV:ME:MORE:L:1", t0); v.Kind != Part {
		t.Fatalf("after a retry the stream starts again: %+v", v)
	}
	if tr.Retry("nobody", t0, time.Minute) {
		t.Fatal("retry of an id not awaited")
	}
}

func TestTrackerTimesOutAndEachPartRestartsTheWait(t *testing.T) {
	tr := newT(t, 4)
	tr.Open("a", "SRV", t0, 10*time.Second)
	tr.Open("b", "SRV", t0, 10*time.Second)
	// b is a stream: each part restarts its wait.
	route(tr, "2:b:SRV:ME:MORE:L:1", t0.Add(8*time.Second))
	got := tr.Expire(t0.Add(11 * time.Second))
	if len(got) != 1 || got[0] != "a" {
		t.Fatalf("expired %v, want a alone", got)
	}
	if tr.Pending() != 1 {
		t.Fatal("expired requests are still awaited")
	}
	// And what comes late is unasked, in whole.
	if v := route(tr, "2:a:SRV:ME:OK:X", t0.Add(12*time.Second)); v.Kind != Unasked {
		t.Fatalf("%+v", v)
	}
	if got := tr.Expire(t0.Add(19 * time.Second)); len(got) != 1 || got[0] != "b" {
		t.Fatalf("expired %v, want b", got)
	}
}

func TestTrackerCancel(t *testing.T) {
	tr := newT(t, 2)
	tr.Open("c", "SRV", t0, time.Minute)
	if !tr.Cancel("c", t0) || tr.Cancel("c", t0) {
		t.Fatal("cancel reports whether the id was awaited")
	}
	if v := route(tr, "2:c:SRV:ME:OK:X", t0); v.Kind != Unasked {
		t.Fatalf("%+v", v)
	}
}

func TestTrackerClosed(t *testing.T) {
	tr := newT(t, 2)
	tr.Open("c", "SRV", t0, time.Minute)
	tr.Close()
	tr.Close()
	if err := tr.Open("d", "SRV", t0, time.Minute); err != ErrTrackerClosed {
		t.Fatal(err)
	}
	if v := route(tr, "2:c:SRV:ME:OK:X", t0); v.Kind != Unasked {
		t.Fatalf("%+v", v)
	}
	if tr.Pending() != 0 || len(tr.Expire(t0)) != 0 || tr.Cancel("c", t0) || tr.Retry("c", t0, time.Second) {
		t.Fatal("a closed tracker holds something")
	}
}

func TestTrackerSurvivesAClockThatGoesBack(t *testing.T) {
	tr := newT(t, 2)
	tr.Open("k", "SRV", t0, time.Minute)
	if v := route(tr, "2:k:SRV:ME:MORE:L:1", t0.Add(-time.Hour)); v.Kind != Part {
		t.Fatalf("%+v", v)
	}
	if len(tr.Expire(t0.Add(-time.Hour))) != 0 {
		t.Fatal("expired early")
	}
}

func TestTrackerIsRaceFree(t *testing.T) {
	tr := newT(t, 64)
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for i := 0; i < 300; i++ {
				id := "g" + strconv.Itoa(g) + "x" + strconv.Itoa(i%7)
				now := t0.Add(time.Duration(i) * time.Millisecond)
				tr.Open(id, "SRV", now, time.Second)
				route(tr, "2:"+id+":SRV:ME:MORE:L:1", now)
				route(tr, "2:"+id+":SRV:ME:END:L:1", now)
				tr.Expire(now)
				tr.Pending()
				if i%50 == 49 && g == 0 {
					tr.Retry(id, now, time.Second)
					tr.Cancel(id, now)
				}
			}
		}(g)
	}
	wg.Wait()
	if tr.Pending() < 0 || tr.Pending() > 64 {
		t.Fatal(tr.Pending())
	}
}

// FuzzTracker: whatever frames arrive, the tracker holds its capacity, never
// finishes a request twice, and never reports a Part after a Done or Void.
func FuzzTracker(f *testing.F) {
	f.Add([]byte("2:a:SRV:ME:MORE:L:1\n2:a:SRV:ME:END:L:1\n2:b:SRV:ME:OK:X"))
	f.Add([]byte("2:a:SRV:ME:MORE:L:2\n2:a:SRV:ME:ERR:NAC\n2:a:SRV:ME:MORE:L:1"))
	f.Fuzz(func(t *testing.T, data []byte) {
		tr, err := NewTracker(4)
		if err != nil {
			t.Fatal(err)
		}
		defer tr.Close()
		for _, id := range []string{"a", "b", "c"} {
			tr.Open(id, "SRV", t0, time.Minute)
		}
		done := map[string]bool{}
		start := 0
		for i := 0; i <= len(data); i++ {
			if i < len(data) && data[i] != '\n' {
				continue
			}
			v := tr.Route(data[start:i], t0)
			start = i + 1
			switch v.Kind {
			case Part, Done, Void:
				if done[v.ID] {
					t.Fatalf("%q ruled on after it was finished", v.ID)
				}
				if v.Kind != Part {
					done[v.ID] = true
				}
			}
			if tr.Pending() > 4 || tr.Pending() < 0 {
				t.Fatal(tr.Pending())
			}
		}
	})
}
