package reservoir

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

func newStore(t *testing.T, ttl time.Duration, max int64) *Store {
	t.Helper()
	s, err := Open(t.TempDir(), ttl, max)
	if err != nil {
		t.Fatal(err)
	}
	return s
}

func TestParseHash(t *testing.T) {
	good := "sha256." + strings.Repeat("0a", 32)
	if _, err := ParseHash(good); err != nil {
		t.Fatal(err)
	}
	for _, bad := range []string{"", "sha256.", "sha256." + strings.Repeat("0A", 32),
		"md5." + strings.Repeat("0a", 32), good + "0", "sha256." + strings.Repeat("zz", 32)} {
		if _, err := ParseHash(bad); err == nil {
			t.Errorf("ParseHash(%q) accepted", bad)
		}
	}
}

func TestStoreDeduplicates(t *testing.T) {
	s := newStore(t, 0, 0)
	a, err := s.Put(strings.NewReader("hello"), "text/plain")
	if err != nil {
		t.Fatal(err)
	}
	// sha256("hello")
	if a.Hash != "sha256.2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824" {
		t.Fatalf("hash %s", a.Hash)
	}
	b, _ := s.Put(strings.NewReader("hello"), "text/plain")
	if b.Hash != a.Hash {
		t.Fatal("identical content got two names")
	}
	if n, bytes, _ := s.Stats(); n != 1 || bytes != 5 {
		t.Fatalf("stats %d objects, %d bytes; want one copy", n, bytes)
	}
}

func TestStoreSweepsOnlyUnpinned(t *testing.T) {
	s := newStore(t, time.Hour, 0)
	keep, _ := s.Put(strings.NewReader("keep"), "")
	drop, _ := s.Put(strings.NewReader("drop"), "")
	if err := s.Pin(keep.Hash, true); err != nil {
		t.Fatal(err)
	}
	if n, _ := s.Sweep(time.Now().Add(30 * time.Minute)); n != 0 {
		t.Fatalf("swept %d objects before they were old", n)
	}
	if n, _ := s.Sweep(time.Now().Add(2 * time.Hour)); n != 1 {
		t.Fatalf("swept %d, want 1", n)
	}
	if _, err := s.Stat(drop.Hash); !errors.Is(err, ErrNotFound) {
		t.Fatalf("unpinned object survived: %v", err)
	}
	if _, err := s.Stat(keep.Hash); err != nil {
		t.Fatalf("pinned object was swept: %v", err)
	}
}

func TestStoreRefusesOversize(t *testing.T) {
	s := newStore(t, 0, 4)
	if _, err := s.Put(strings.NewReader("12345"), ""); !errors.Is(err, ErrTooLarge) {
		t.Fatalf("got %v", err)
	}
	if n, _, _ := s.Stats(); n != 0 {
		t.Fatal("a refused object was kept")
	}
}

func serve(t *testing.T, s *Store) *Client {
	t.Helper()
	srv := httptest.NewServer(Handler(s))
	t.Cleanup(srv.Close)
	return NewClient(srv.URL, nil)
}

func TestRoundTripOverHTTP(t *testing.T) {
	s := newStore(t, 0, 0)
	c := serve(t, s)
	ctx := context.Background()
	body := bytes.Repeat([]byte("voice clip "), 1000)

	h, err := c.Put(ctx, bytes.NewReader(body), "audio/ogg")
	if err != nil {
		t.Fatal(err)
	}
	rc, typ, err := c.Get(ctx, h)
	if err != nil {
		t.Fatal(err)
	}
	got, err := io.ReadAll(rc)
	rc.Close()
	if err != nil || !bytes.Equal(got, body) || typ != "audio/ogg" {
		t.Fatalf("got %d bytes, type %q, %v", len(got), typ, err)
	}
	if err := c.Pin(ctx, h, true); err != nil {
		t.Fatal(err)
	}
	if m, _ := s.Stat(h); !m.Pinned {
		t.Fatal("pin did not stick")
	}
	if _, _, err := c.Get(ctx, Hash("sha256."+strings.Repeat("00", 32))); !errors.Is(err, ErrNotFound) {
		t.Fatalf("unknown object: %v", err)
	}
}

func TestRangeRequests(t *testing.T) {
	s := newStore(t, 0, 0)
	srv := httptest.NewServer(Handler(s))
	defer srv.Close()
	m, _ := s.Put(strings.NewReader("0123456789"), "")

	req, _ := http.NewRequest(http.MethodGet, srv.URL+"/o/"+string(m.Hash), nil)
	req.Header.Set("Range", "bytes=2-4")
	res, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	b, _ := io.ReadAll(res.Body)
	res.Body.Close()
	if res.StatusCode != http.StatusPartialContent || string(b) != "234" {
		t.Fatalf("%s %q", res.Status, b)
	}
	if res.Header.Get("ETag") != `"`+string(m.Hash)+`"` {
		t.Fatalf("etag %q", res.Header.Get("ETag"))
	}
}

func TestCorruptionIsCaught(t *testing.T) {
	s := newStore(t, 0, 0)
	c := serve(t, s)
	m, _ := s.Put(strings.NewReader("the original"), "")
	if err := os.WriteFile(s.path(m.Hash), []byte("the forgery!"), 0o640); err != nil {
		t.Fatal(err)
	}
	rc, _, err := c.Get(context.Background(), m.Hash)
	if err != nil {
		t.Fatal(err)
	}
	defer rc.Close()
	if _, err := io.ReadAll(rc); !errors.Is(err, ErrCorrupt) {
		t.Fatalf("read a damaged object without complaint: %v", err)
	}
}

func TestBadHashIsRejected(t *testing.T) {
	srv := httptest.NewServer(Handler(newStore(t, 0, 0)))
	defer srv.Close()
	res, err := http.Get(srv.URL + "/o/not-a-hash")
	if err != nil {
		t.Fatal(err)
	}
	res.Body.Close()
	if res.StatusCode != http.StatusBadRequest {
		t.Fatalf("got %s", res.Status)
	}
}

func TestEarlyCloseIsUnverified(t *testing.T) {
	s := newStore(t, 0, 0)
	srv := httptest.NewServer(Handler(s))
	defer srv.Close()
	c := NewClient(srv.URL, nil)
	m, _ := s.Put(strings.NewReader(strings.Repeat("x", 100000)), "")
	rc, _, err := c.Get(context.Background(), m.Hash)
	if err != nil {
		t.Fatal(err)
	}
	io.ReadFull(rc, make([]byte, 10))
	if err := rc.Close(); !errors.Is(err, ErrUnverified) {
		t.Fatalf("early close: %v", err)
	}
	rc, _, _ = c.Get(context.Background(), m.Hash)
	if _, err := io.Copy(io.Discard, rc); err != nil {
		t.Fatal(err)
	}
	if err := rc.Close(); err != nil {
		t.Fatalf("full read close: %v", err)
	}
}

func TestStoreRefusesHandMadeHash(t *testing.T) {
	s := newStore(t, 0, 0)
	for _, h := range []Hash{"", "sha256.", "x", "sha256." + Hash(strings.Repeat("../", 22)),
		Hash("sha256." + strings.Repeat("0A", 32)), Hash("sha256.../../../../etc/passwd" + strings.Repeat("0", 40))} {
		if _, _, err := s.Get(h); !errors.Is(err, ErrBadHash) {
			t.Errorf("Get(%q): %v", h, err)
		}
		if _, err := s.Stat(h); !errors.Is(err, ErrBadHash) {
			t.Errorf("Stat(%q): %v", h, err)
		}
		if err := s.Pin(h, true); !errors.Is(err, ErrBadHash) {
			t.Errorf("Pin(%q): %v", h, err)
		}
	}
}

func TestPutRewritesDataLostToHalfSweep(t *testing.T) {
	s := newStore(t, 0, 0)
	m, err := s.Put(strings.NewReader("precious"), "text/plain")
	if err != nil {
		t.Fatal(err)
	}
	os.Remove(s.path(m.Hash)) // the crash: data gone, metadata left
	if _, err := s.Put(strings.NewReader("precious"), "text/plain"); err != nil {
		t.Fatal(err)
	}
	f, _, err := s.Get(m.Hash)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	b, _ := io.ReadAll(f)
	if string(b) != "precious" {
		t.Fatalf("data %q after re-put", b)
	}
}

func TestCorruptMetadataDoesNotStopSweepOrStats(t *testing.T) {
	s := newStore(t, time.Hour, 0)
	a, _ := s.Put(strings.NewReader("old"), "")
	b, _ := s.Put(strings.NewReader("bad"), "")
	os.WriteFile(s.path(b.Hash)+".json", []byte("{not json"), 0o600)
	if n, _, err := s.Stats(); err != nil || n != 1 {
		t.Fatalf("Stats = %d, %v; want 1, nil", n, err)
	}
	n, err := s.Sweep(time.Now().Add(2 * time.Hour))
	if err != nil || n != 1 {
		t.Fatalf("Sweep = %d, %v; want 1, nil", n, err)
	}
	if _, err := s.Stat(a.Hash); !errors.Is(err, ErrNotFound) {
		t.Fatalf("old object survived: %v", err)
	}
}

func TestOpenClearsStaleTmp(t *testing.T) {
	dir := t.TempDir()
	if _, err := Open(dir, 0, 0); err != nil {
		t.Fatal(err)
	}
	stale := dir + "/tmp/put-123"
	os.WriteFile(stale, []byte("x"), 0o600)
	if _, err := Open(dir, 0, 0); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(stale); !os.IsNotExist(err) {
		t.Fatalf("stale tmp file kept: %v", err)
	}
}
