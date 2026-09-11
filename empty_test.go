package monolink

import (
	"context"
	"errors"
	"io"
	"log"
	"strings"
	"testing"
	"time"
)

// A node may empty a property it has no value for — achtung with no job
// armed has no NEXT — and panels see it emptied. A panel may not.
func TestPropertyCanBeEmptiedOnlyByItsNode(t *testing.T) {
	bus := newTestBus(t)
	c := New("ACHTUNG", bus.URL, WithDialect(V2), WithReconnect(0), WithLogger(log.New(io.Discard, "", 0)))
	n := NewNode(c, NodeInfo{Class: ClassNode, Product: "achtung", Version: "test"})
	next := n.Prop("NEXT", Time(), "when the next job fires")
	n.WritableProp("DUE", Time(), "a time a panel may set", nil)
	if err := c.Connect(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	emptied := func() int {
		k := 0
		for _, f := range bus.relayed() {
			if strings.HasSuffix(f, ":ACHTUNG:ALL:PUB:NEXT:") {
				k++
			}
		}
		return k
	}

	if err := next.Set("2026-09-11T07:00:00+03:00"); err != nil {
		t.Fatal(err)
	}
	waitFrame(t, bus, func(f string) bool { return strings.Contains(f, ":ACHTUNG:ALL:PUB:NEXT:2026") })
	before := emptied()
	if err := next.Set(""); err != nil {
		t.Fatalf("emptying: %v", err)
	}
	deadline := time.Now().Add(2 * time.Second)
	for emptied() == before && time.Now().Before(deadline) {
		time.Sleep(5 * time.Millisecond)
	}
	if emptied() == before {
		t.Fatal("emptying NEXT was not published")
	}

	ctx, cancel := context.WithTimeout(t.Context(), 2*time.Second)
	defer cancel()
	if r, err := panel.Request(ctx, "ACHTUNG", VerbGet, "NEXT"); err != nil || len(r.Args) != 1 || r.Args[0] != "" {
		t.Fatalf("GET NEXT = %+v, %v; want one empty value", r, err)
	}
	var re *ReplyError
	if _, err := panel.Request(ctx, "ACHTUNG", VerbSet, "DUE", ""); !errors.As(err, &re) || re.Code != CodeArg {
		t.Fatalf("a panel emptied a time: %v", err)
	}
}

func TestBuildVersionIsNeverEmpty(t *testing.T) {
	if v := BuildVersion(); v == "" || pseudoVersion.MatchString(v) {
		t.Fatalf("version %q", v)
	}
	for v, pseudo := range map[string]bool{
		"v0.0.0-20260910230053-59df2f9b670d+dirty": true,
		"v0.2.4-0.20260911010203-abcdef123456":     true,
		"v0.2.3":                                   false,
		"v1.0.0-rc.1":                              false,
	} {
		if pseudoVersion.MatchString(v) != pseudo {
			t.Errorf("%q pseudo = %v", v, !pseudo)
		}
	}
}
