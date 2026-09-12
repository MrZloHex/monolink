package monolink

import (
	"context"
	"errors"
	"strings"
	"testing"
	"time"
)

func waitFrame(t *testing.T, b *testBus, match func(string) bool) string {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		for _, f := range b.relayed() {
			if match(f) {
				return f
			}
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("no matching frame; relayed: %q", b.relayed())
	return ""
}

func TestRequestReplyV2(t *testing.T) {
	bus := newTestBus(t)
	vertex := bus.join(t, "VERTEX", WithDialect(V2))
	vertex.Handle(VerbGet, func(r *Request) { r.Reply(VerbOK, r.Msg.Noun, "ON") })
	luch := bus.join(t, "LUCH", WithDialect(V2))
	bus.waitClients(t, 2)

	r, err := luch.Request(t.Context(), "VERTEX", VerbGet, "LAMP.STATE")
	if err != nil {
		t.Fatal(err)
	}
	if r.Version != V2 || r.Verb != VerbOK || r.Noun != "LAMP.STATE" || r.Arg(0) != "ON" {
		t.Fatalf("reply %+v", r)
	}
	req := waitFrame(t, bus, func(f string) bool { return strings.HasPrefix(f, "2:") && strings.Contains(f, ":LUCH:VERTEX:GET:") })
	id := strings.Split(req, ":")[1]
	waitFrame(t, bus, func(f string) bool { return strings.HasPrefix(f, "2:"+id+":VERTEX:LUCH:OK:") })
}

func TestConcurrentRequestsMatchedByID(t *testing.T) {
	bus := newTestBus(t)
	gov := bus.join(t, "GOVERNOR", WithDialect(V2))
	gov.Handle(VerbGet, func(r *Request) {
		if r.Msg.Arg(0) == "slow" {
			time.Sleep(150 * time.Millisecond)
		}
		r.Reply(VerbOK, r.Msg.Noun, r.Msg.Arg(0))
	})
	ukaz := bus.join(t, "UKAZ", WithDialect(V2))
	bus.waitClients(t, 2)

	type res struct {
		asked, got string
		err        error
	}
	out := make(chan res, 2)
	for _, q := range []string{"slow", "fast"} {
		go func(q string) {
			r, err := ukaz.Request(t.Context(), "GOVERNOR", VerbGet, "AGENDA", q)
			out <- res{q, r.Arg(0), err}
		}(q)
		time.Sleep(20 * time.Millisecond) // ask slow first
	}
	for range 2 {
		r := <-out
		if r.err != nil || r.got != r.asked {
			t.Errorf("asked %q, got %q (%v)", r.asked, r.got, r.err)
		}
	}
}

func TestV1RequestsStillCorrelate(t *testing.T) {
	bus := newTestBus(t)
	vertex := bus.join(t, "VERTEX")
	vertex.Handle("*", func(r *Request) { r.Reply(VerbOK, "LAMP") })
	luch := bus.join(t, "LUCH")
	bus.waitClients(t, 2)

	r, err := luch.Request(t.Context(), "VERTEX", "ON", "LAMP")
	if err != nil {
		t.Fatal(err)
	}
	if r.Version != V1 || r.Verb != VerbOK {
		t.Fatalf("reply %+v", r)
	}
	waitFrame(t, bus, func(f string) bool { return f == "LUCH:OK:LAMP:VERTEX" })
}

func TestReplyUsesRequestDialect(t *testing.T) {
	bus := newTestBus(t)
	v1node := bus.join(t, "ACHTUNG") // speaks v1
	v1node.Handle("*", func(r *Request) { r.Reply(VerbOK, "UPTIME", "5m") })
	v2node := bus.join(t, "GOVERNOR", WithDialect(V2)) // speaks v2
	v2node.Handle("*", func(r *Request) { r.Reply(VerbOK, "UPTIME", "5m") })
	asker2 := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 3)

	if r, err := asker2.Request(t.Context(), "ACHTUNG", VerbGet, "UPTIME"); err != nil || r.Version != V2 {
		t.Fatalf("v1 node asked in v2 answered %+v, %v", r, err)
	}

	asker1 := bus.join(t, "LUCH") // speaks v1
	bus.waitClients(t, 4)
	if r, err := asker1.Request(t.Context(), "GOVERNOR", VerbGet, "UPTIME"); err != nil || r.Version != V1 {
		t.Fatalf("v2 node asked in v1 answered %+v, %v", r, err)
	}
}

func TestV1ReplyKeepsLegacyJoin(t *testing.T) {
	bus := newTestBus(t)
	achtung := bus.join(t, "ACHTUNG")
	achtung.Handle("*", func(r *Request) { r.Reply(VerbErr, "ADD", "write jobs.json: disk full") })
	asker := bus.join(t, "MONOVIEW")
	bus.waitClients(t, 2)

	if err := asker.Send("ACHTUNG", "NEW", "TIMER", "t1", "5m"); err != nil {
		t.Fatal(err)
	}
	waitFrame(t, bus, func(f string) bool { return f == "MONOVIEW:ERR:ADD:write jobs.json: disk full:ACHTUNG" })
}

func TestRequestDialectOverridesTheClients(t *testing.T) {
	bus := newTestBus(t)
	m := bus.join(t, "MARSHAL", WithDialect(V2))
	m.Handle("*", func(r *Request) {
		if r.Msg.Version == V2 { // reads only v2
			r.Reply(VerbOK, r.Msg.Noun)
		}
	})
	panel := bus.join(t, "MONOVIEW") // speaks v1
	bus.waitClients(t, 2)

	ctx, cancel := context.WithTimeout(t.Context(), 2*time.Second)
	defer cancel()
	if r, err := panel.RequestDialect(ctx, V2, "MARSHAL", VerbGet, "USERS"); err != nil || r.Version != V2 {
		t.Fatalf("answer %+v, %v", r, err)
	}
}

func TestActorQualifiesAddress(t *testing.T) {
	bus := newTestBus(t)
	seen := make(chan string, 1)
	vertex := bus.join(t, "VERTEX", WithDialect(V2))
	vertex.Handle(VerbSet, func(r *Request) {
		seen <- r.Msg.From
		r.Reply(VerbOK, r.Msg.Noun, r.Msg.Arg(0))
	})
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	if err := panel.SetActor("MZH"); err == nil {
		t.Fatal("actors are lower case; SetActor should refuse")
	}
	if err := panel.SetActor("mzh"); err != nil {
		t.Fatal(err)
	}
	if _, err := panel.Request(t.Context(), "VERTEX", VerbSet, "LED.BRIGHT", "200"); err != nil {
		t.Fatalf("reply to a qualified address was not delivered: %v", err)
	}
	if from := <-seen; from != "MONOVIEW.mzh" {
		t.Fatalf("vertex saw the request from %q", from)
	}
}

func TestErrAnswerIsReplyError(t *testing.T) {
	bus := newTestBus(t)
	ukaz := bus.join(t, "UKAZ", WithDialect(V2))
	ukaz.Handle(VerbDo, func(r *Request) { r.Reply(VerbErr, CodeBusy, "printer is feeding") })
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	_, err := panel.Request(t.Context(), "UKAZ", VerbDo, "PRINT.AGENDA")
	var re *ReplyError
	if !errors.As(err, &re) || re.Code != CodeBusy || re.Detail != "printer is feeding" {
		t.Fatalf("got %v", err)
	}
}

func TestRequestHonoursContext(t *testing.T) {
	bus := newTestBus(t)
	bus.join(t, "SILENT", WithDialect(V2))
	panel := bus.join(t, "MONOVIEW", WithDialect(V2))
	bus.waitClients(t, 2)

	ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
	defer cancel()
	if _, err := panel.Request(ctx, "SILENT", VerbGet, "X"); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("got %v", err)
	}
}

func TestUnclaimedRepliesReachInbox(t *testing.T) {
	bus := newTestBus(t)
	achtung := bus.join(t, "ACHTUNG")
	panel := bus.join(t, "MONOVIEW", WithInbox(8))
	bus.waitClients(t, 2)

	achtung.Send("MONOVIEW", VerbOK, "JOB", "DAILY", "morning")
	select {
	case m := <-panel.Inbox():
		if m.Noun != "JOB" || m.Arg(1) != "morning" {
			t.Fatalf("inbox got %+v", m)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("unclaimed reply never reached the inbox")
	}
}

func TestSendDialects(t *testing.T) {
	bus := newTestBus(t)
	v1 := bus.join(t, "MONOVIEW")
	v2 := bus.join(t, "MONOWEB", WithDialect(V2))
	bus.waitClients(t, 2)

	v1.Send("ACHTUNG", VerbNew, "ALARM", "wake", "2026.09.10:07.00")
	waitFrame(t, bus, func(f string) bool { return f == "ACHTUNG:NEW:ALARM:wake:2026.09.10:07.00:MONOVIEW" })

	v2.Send("ACHTUNG", VerbNew, "ALARM", "wake", "2026.09.10:07.00")
	f := waitFrame(t, bus, func(f string) bool { return strings.Contains(f, ":MONOWEB:ACHTUNG:NEW:ALARM:") })
	m, err := Parse(f)
	if err != nil || len(m.Args) != 2 || m.Arg(1) != "2026.09.10:07.00" {
		t.Fatalf("v2 frame %q parsed as %+v, %v", f, m, err)
	}
}
