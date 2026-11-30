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
