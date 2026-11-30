package monolink

import (
	"io"
	"log"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"
)

func lamp(t *testing.T, bus *testBus, onSet func(string) error) (*Client, *Node) {
	t.Helper()
	c := New("VERTEX", bus.URL, WithDialect(V2), WithReconnect(0), WithLogger(log.New(io.Discard, "", 0)))
	n := NewNode(c, NodeInfo{Class: ClassNode, Product: "vertex", Version: "2.1.1"})
	n.WritableProp("LAMP.STATE", Bool(), "the desk lamp", nil)
	n.WritableProp("LED.BRIGHT", Int(0, 255), "brightness", onSet)
	n.Action("BUZZ.BEEP", Int(0, 5000), "how long", func(r *Request, arg string) ([]string, error) {
		if arg == "13" {
			return nil, Fail(CodeBusy, "already beeping")
		}
		return []string{"beeped", arg}, nil
	})
	if err := c.Connect(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c, n
}

func count(b *testBus, sub string) int {
	n := 0
	for _, f := range b.relayed() {
		if strings.Contains(f, sub) {
			n++
		}
	}
	return n
}

func TestNodeAnnouncesOnConnect(t *testing.T) {
	bus := newTestBus(t)
	lamp(t, bus, nil)
	for _, want := range []string{
		":VERTEX:ALL:REG:NODE:1:vertex:2.1.1:4096",
		":VERTEX:ALL:REG:PROP:UPTIME:dur::r:",
		":VERTEX:ALL:REG:PROP:LAMP.STATE:bool::rw:the desk lamp",
		":VERTEX:ALL:REG:PROP:LED.BRIGHT:int:0|255:rw:brightness",
		":VERTEX:ALL:REG:ACT:BUZZ.BEEP:int:0|5000:how long",
		":VERTEX:ALL:PUB:VERSION:2.1.1",
	} {
		waitFrame(t, bus, func(f string) bool {
			return strings.HasPrefix(f, "2:") && strings.HasSuffix(f, want[strings.Index(want, ":VERTEX"):]) || strings.Contains(f, want)
		})
	}
}

func TestNodeGetSet(t *testing.T) {
	bus := newTestBus(t)
	var mu sync.Mutex
	var applied []string
	_, n := lamp(t, bus, func(v string) error {
		mu.Lock()
		applied = append(applied, v)
		mu.Unlock()
		return nil
	})
	_ = n
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)
	ctx := t.Context()

	r, err := panel.Request(ctx, "VERTEX", VerbSet, "LED.BRIGHT", "007")
	if err != nil || r.Arg(0) != "7" {
		t.Fatalf("SET answered %+v, %v; want the canonical 7", r, err)
	}
	mu.Lock()
	if len(applied) != 1 || applied[0] != "7" {
		t.Fatalf("setter saw %q", applied)
	}
	mu.Unlock()
	waitFrame(t, bus, func(f string) bool { return strings.HasSuffix(f, ":VERTEX:ALL:PUB:LED.BRIGHT:7") })

	if r, err := panel.Request(ctx, "VERTEX", VerbGet, "LED.BRIGHT"); err != nil || r.Arg(0) != "7" {
		t.Fatalf("GET answered %+v, %v", r, err)
	}
	for _, c := range []struct{ noun, val, code string }{
		{"LED.BRIGHT", "999", CodeArg},
		{"LAMP.STATE", "maybe", CodeArg},
		{"VERSION", "3", CodeState},
	} {
		_, err := panel.Request(ctx, "VERTEX", VerbSet, c.noun, c.val)
		if re, ok := err.(*ReplyError); !ok || re.Code != c.code {
			t.Errorf("SET %s %s: %v, want ERR %s", c.noun, c.val, err, c.code)
		}
	}
}

func TestNodeSetterCanRefuse(t *testing.T) {
	bus := newTestBus(t)
	_, n := lamp(t, bus, func(v string) error { return Fail(CodeState, "strip unplugged") })
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	_, err := panel.Request(t.Context(), "VERTEX", VerbSet, "LED.BRIGHT", "10")
	if re, ok := err.(*ReplyError); !ok || re.Code != CodeState || re.Detail != "strip unplugged" {
		t.Fatalf("got %v", err)
	}
	if v := n.prop("LED.BRIGHT").Get(); v != "" {
		t.Fatalf("a refused SET changed the value to %q", v)
	}
}

func TestNodeActions(t *testing.T) {
	bus := newTestBus(t)
	lamp(t, bus, nil)
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)
	ctx := t.Context()

	if r, err := panel.Request(ctx, "VERTEX", VerbDo, "BUZZ.BEEP", "300"); err != nil || r.Arg(0) != "beeped" || r.Arg(1) != "300" {
		t.Fatalf("DO answered %+v, %v", r, err)
	}
	for _, c := range []struct {
		args []string
		code string
	}{
		{nil, CodeArgc},
		{[]string{"99999"}, CodeArg},
		{[]string{"13"}, CodeBusy},
	} {
		_, err := panel.Request(ctx, "VERTEX", VerbDo, "BUZZ.BEEP", c.args...)
		if re, ok := err.(*ReplyError); !ok || re.Code != c.code {
			t.Errorf("DO %v: %v, want ERR %s", c.args, err, c.code)
		}
	}
}

func TestNodeBuiltins(t *testing.T) {
	bus := newTestBus(t)
	lamp(t, bus, nil)
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	if r, err := panel.Request(t.Context(), "VERTEX", VerbPing, VerbPing); err != nil || r.Verb != VerbOK {
		t.Fatalf("PING answered %+v, %v", r, err)
	}
	r, err := panel.Request(t.Context(), "VERTEX", VerbGet, "UPTIME")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := time.ParseDuration(r.Arg(0)); err != nil {
		t.Fatalf("UPTIME %q is not a duration", r.Arg(0))
	}
}

func TestRollCall(t *testing.T) {
	bus := newTestBus(t)
	lamp(t, bus, nil)
	panel := bus.join(t, "MONOWEB", WithDialect(V2))
	bus.waitClients(t, 2)
	waitFrame(t, bus, func(f string) bool { return strings.Contains(f, ":VERTEX:ALL:REG:NODE:") })

	panel.Send(All, VerbGet, VerbReg) // a panel joining late asks everyone to say it again
	deadline := time.Now().Add(2 * time.Second)
	for count(bus, ":VERTEX:ALL:REG:NODE:") < 2 {
		if time.Now().After(deadline) {
			t.Fatal("vertex did not answer the roll call")
		}
		time.Sleep(5 * time.Millisecond)
	}
}

func TestNodeFallsThroughToLegacyHandlers(t *testing.T) {
	bus := newTestBus(t)
	c, _ := lamp(t, bus, nil)
	legacy := make(chan string, 4)
	c.Handle("*", func(r *Request) { legacy <- r.Msg.Noun })
	v1 := bus.join(t, "LUCH")
	v2 := bus.join(t, "GOVERNOR", WithDialect(V2))
	bus.waitClients(t, 3)

	v1.Send("VERTEX", VerbGet, "LAMP")   // not a property
	v2.Send("VERTEX", VerbGet, "AGENDA") // not a property either
	got := map[string]bool{}
	for range 2 {
		select {
		case n := <-legacy:
			got[n] = true
		case <-time.After(2 * time.Second):
			t.Fatalf("legacy handler saw only %v", got)
		}
	}
	if !got["LAMP"] || !got["AGENDA"] {
		t.Fatalf("legacy handler saw %v", got)
	}
}

func TestPublishOnlyOnChange(t *testing.T) {
	bus := newTestBus(t)
	_, n := lamp(t, bus, nil)
	p := n.prop("LAMP.STATE")
	p.Set("on")
	p.Set("ON") // same canonical value
	p.Set("OFF")
	waitFrame(t, bus, func(f string) bool { return strings.HasSuffix(f, ":VERTEX:ALL:PUB:LAMP.STATE:OFF") })
	if c := count(bus, ":PUB:LAMP.STATE:ON"); c != 1 {
		t.Fatalf("ON published %d times, want once", c)
	}
}

func TestTypes(t *testing.T) {
	ok := []struct {
		t       Type
		in, out string
	}{
		{Bool(), "on", "ON"},
		{Int(0, 255), "007", "7"},
		{Int(-5, 5), "-5", "-5"},
		{Enum("SOLID", "FADE", "BLINK"), "fade", "FADE"},
		{Dur(), "90m", "1h30m0s"},
		{Time(), "2026-09-10T07:00:00+03:00", "2026-09-10T07:00:00+03:00"},
		{Str(5), "abcde", "abcde"},
		{Blob(), "sha256." + strings.Repeat("ab", 32), "sha256." + strings.Repeat("ab", 32)},
		{None(), "", ""},
	}
	for _, c := range ok {
		if got, err := c.t.Check(c.in); err != nil || got != c.out {
			t.Errorf("%s.Check(%q) = %q, %v; want %q", c.t.Kind, c.in, got, err, c.out)
		}
	}
	bad := []struct {
		t  Type
		in string
	}{
		{Bool(), "yes"}, {Int(0, 255), "256"}, {Int(0, 9), "x"}, {Enum("A"), "B"},
		{Dur(), "soon"}, {Str(3), "abcd"}, {Blob(), "sha256.XYZ"}, {None(), "x"},
	}
	for _, c := range bad {
		if got, err := c.t.Check(c.in); err == nil {
			t.Errorf("%s.Check(%q) = %q, want an error", c.t.Kind, c.in, got)
		}
	}
	for _, want := range []Type{Int(0, 255), Enum("SOLID", "A|B"), Str(64), Bool(), Blob()} {
		got, err := ParseType(want.Kind, want.Params())
		if err != nil || got.Kind != want.Kind || got.Min != want.Min || got.Max != want.Max ||
			got.MaxLen != want.MaxLen || strings.Join(got.Values, ",") != strings.Join(want.Values, ",") {
			t.Errorf("ParseType(%q, %q) = %+v, %v; want %+v", want.Kind, want.Params(), got, err, want)
		}
	}
}

func TestAStrIsNotLimitedTo256(t *testing.T) {
	// the per-field limit is gone: the frame is the limit, and Str does not apply 256
	if _, err := Str(0).Check(strings.Repeat(":", 100)); err != nil {
		t.Fatalf("300 escaped bytes refused: %v", err)
	}
	if _, err := Str(0).Check(strings.Repeat("x", 4000)); err != nil {
		t.Fatalf("4000 bytes refused: %v", err)
	}
	if _, err := Str(10).Check(strings.Repeat("x", 11)); err == nil {
		t.Fatal("a declared maximum was not applied")
	}
}

func TestEscapedSetIsAnswered(t *testing.T) {
	bus := newTestBus(t)
	c := New("VERTEX", bus.URL, WithDialect(V2), WithReconnect(0), WithLogger(log.New(io.Discard, "", 0)))
	n := NewNode(c, NodeInfo{Class: ClassNode, Product: "vertex", Version: "1"})
	n.WritableProp("NOTE", Str(0), "a note", nil)
	if err := c.Connect(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)
	v := strings.Repeat(":", 300) // 900 bytes escaped, past the old 256
	r, err := panel.Request(t.Context(), "VERTEX", VerbSet, "NOTE", v)
	if err != nil || r.Arg(0) != v {
		t.Fatalf("SET answered %+v, %v", r, err)
	}
	waitFrame(t, bus, func(f string) bool { return strings.HasSuffix(f, ":PUB:NOTE:"+Escape(v)) })
}

func TestUnframeableGetAnswersErr(t *testing.T) {
	bus := newTestBus(t)
	c := New("VERTEX", bus.URL, WithDialect(V2), WithReconnect(0), WithLogger(log.New(io.Discard, "", 0)))
	n := NewNode(c, NodeInfo{Class: ClassNode, Product: "vertex", Version: "1"})
	n.Computed("BIG", Str(0), "too big", func() string { return strings.Repeat(":", 2000) }) // 6000 escaped
	if err := c.Connect(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)
	_, err := panel.Request(t.Context(), "VERTEX", VerbGet, "BIG")
	if re, ok := err.(*ReplyError); !ok || re.Code != CodeMem {
		t.Fatalf("got %v, want ERR:MEM", err)
	}
}

func TestConcurrentSetsPublishInStoreOrder(t *testing.T) {
	bus := newTestBus(t)
	_, n := lamp(t, bus, nil)
	p := n.prop("LED.BRIGHT")
	var wg sync.WaitGroup
	for i := 1; i <= 50; i++ {
		wg.Add(1)
		go func(i int) { defer wg.Done(); p.Set(strconv.Itoa(i)) }(i)
	}
	wg.Wait()
	final := p.Get()
	waitFrame(t, bus, func(f string) bool { return strings.HasSuffix(f, ":PUB:LED.BRIGHT:"+final) })
	time.Sleep(100 * time.Millisecond)
	var last string
	for _, f := range bus.relayed() {
		if i := strings.Index(f, ":PUB:LED.BRIGHT:"); i >= 0 {
			last = f[i+len(":PUB:LED.BRIGHT:"):]
		}
	}
	if last != final {
		t.Fatalf("last published %s, last stored %s", last, final)
	}
}

func TestNodeRegistersHealth(t *testing.T) {
	bus := newTestBus(t)
	lamp(t, bus, nil)
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)
	for _, want := range []string{
		":VERTEX:ALL:REG:PROP:HEAP.FREE:int:",
		":VERTEX:ALL:REG:PROP:ERRORS:int:",
		":VERTEX:ALL:PUB:ERRORS:0",
	} {
		waitFrame(t, bus, func(f string) bool { return strings.Contains(f, want) })
	}
	waitFrame(t, bus, func(f string) bool { return strings.Contains(f, ":VERTEX:ALL:PUB:HEAP.FREE:") })
	r, err := panel.Request(t.Context(), "VERTEX", VerbGet, "HEAP.FREE")
	if err != nil {
		t.Fatal(err)
	}
	if v, err := strconv.ParseUint(r.Arg(0), 10, 64); err != nil || v == 0 {
		t.Fatalf("HEAP.FREE %q is not a byte count", r.Arg(0))
	}
}

func TestFaultsAreCountedAndPublishedAtMostOnceInAWhile(t *testing.T) {
	old := faultEvery
	faultEvery = 300 * time.Millisecond
	t.Cleanup(func() { faultEvery = old })
	bus := newTestBus(t)
	_, n := lamp(t, bus, nil)
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	var wg sync.WaitGroup
	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 10; i++ {
				n.Fault()
			}
		}()
	}
	wg.Wait()
	r, err := panel.Request(t.Context(), "VERTEX", VerbGet, "ERRORS")
	if err != nil || r.Arg(0) != "40" {
		t.Fatalf("ERRORS is %v, %v; want 40", r.Args, err)
	}
	// A burst is one publish now (the first fault) and one for its end, later.
	if got := count(bus, ":VERTEX:ALL:PUB:ERRORS:") - 1; got > 1 { // minus the one made on connect
		t.Fatalf("%d publishes in the burst", got)
	}
	waitFrame(t, bus, func(f string) bool { return strings.HasSuffix(f, ":VERTEX:ALL:PUB:ERRORS:40") })
	if got := count(bus, ":VERTEX:ALL:PUB:ERRORS:"); got > 3 {
		t.Fatalf("%d publishes of ERRORS for one burst", got)
	}
}
