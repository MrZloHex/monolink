package monolink

import (
	"context"
	"fmt"
	"io"
	"log"
	"os"
	"runtime"
	"testing"
	"time"
)

// rssMB is this process's resident memory in MiB; the request tables live in
// C memory, so only this (not the Go heap) shows a leak of them.
func rssMB() int {
	b, _ := os.ReadFile("/proc/self/statm")
	var a, r int
	fmt.Sscanf(string(b), "%d %d", &a, &r)
	return r * os.Getpagesize() / (1 << 20)
}

func collect() {
	for i := 0; i < 5; i++ {
		runtime.GC()
		time.Sleep(20 * time.Millisecond) // cleanups run on their own goroutine
	}
}

func needLinux(t *testing.T) {
	if _, err := os.Stat("/proc/self/statm"); err != nil {
		t.Skip("no /proc")
	}
}

// A Client that fails to connect and is dropped without Close (what portal
// did on every failed hub connect) must leave no C memory behind. Before the
// table was allocated lazily, 3000 of them left ~290 MB.
func TestFailedConnectLeaksNothing(t *testing.T) {
	needLinux(t)
	quiet := log.New(io.Discard, "", 0)
	collect()
	before := rssMB()
	live0 := liveTables.Load()
	for i := 0; i < 3000; i++ {
		c := New("PORTAL", "ws://127.0.0.1:1", WithReconnect(0), WithLogger(quiet))
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		_ = c.Connect(ctx)
		cancel()
	}
	collect()
	if n := liveTables.Load() - live0; n != 0 {
		t.Fatalf("%d tables allocated by clients that never connected (RSS +%d MB)", n, rssMB()-before)
	}
	if grew := rssMB() - before; grew > 40 {
		t.Fatalf("RSS grew %d MB over 3000 abandoned clients", grew)
	}
}

// A Client that did use its table (a request was opened, the janitor runs)
// and is then dropped unclosed is collected and its table freed: the janitor
// must not keep it reachable.
func TestAbandonedClientFreesItsTable(t *testing.T) {
	needLinux(t)
	quiet := log.New(io.Discard, "", 0)
	collect()
	before := rssMB()
	live0 := liveTables.Load()
	g0 := runtime.NumGoroutine()
	for i := 0; i < 3000; i++ {
		c := New("PORTAL", "ws://127.0.0.1:1", WithReconnect(0), WithLogger(quiet))
		_, _ = c.Request(context.Background(), "GOVERNOR", "GET", "EVENTS") // not connected: fails, table allocated
	}
	collect()
	if n := liveTables.Load() - live0; n > 20 {
		t.Fatalf("%d request tables left after 3000 abandoned clients that made a request (RSS +%d MB)", n, rssMB()-before)
	}
	if g := runtime.NumGoroutine(); g > g0+20 {
		t.Fatalf("%d janitor goroutines left behind (from %d)", g-g0, g0)
	}
}

func TestAbandonedTrackerFreesItsTable(t *testing.T) {
	needLinux(t)
	collect()
	before := rssMB()
	live0 := liveTables.Load()
	for i := 0; i < 3000; i++ {
		if _, err := NewTracker(256); err != nil {
			t.Fatal(err)
		}
	}
	collect()
	if n := liveTables.Load() - live0; n > 20 {
		t.Fatalf("%d tables left after 3000 abandoned trackers (RSS +%d MB)", n, rssMB()-before)
	}
}

// Close after the cleanup's table, and a request after Close, stay safe.
func TestLazyTableCloseThenRequest(t *testing.T) {
	c := New("PORTAL", "ws://127.0.0.1:1", WithReconnect(0), WithLogger(log.New(io.Discard, "", 0)))
	c.Close()
	if _, err := c.Request(context.Background(), "GOVERNOR", "GET", "EVENTS"); err == nil {
		t.Fatal("request on a closed client succeeded")
	}
	c.Close()
}
