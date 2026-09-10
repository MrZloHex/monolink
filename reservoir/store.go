// Package reservoir is the bulk plane. SPEC.txt Part V.
//
// The control plane carries meaning and never weight: a frame is never
// larger than the smallest node can afford to read, and a voice clip
// relayed to an ATmega328P is not a transport choice but a denial of
// service. Audio, images, documents and firmware live here instead, named
// by their content, and only the name crosses the bus.
//
// This file is the store. handler.go serves it over HTTPS; client.go
// reads and writes it. The reservoir node is a thin wrapper around both.
package reservoir

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// Hash names an object by its content: sha256.<64 lower-case hex>.
//
// Content addressing is not fashion. It gives deduplication, integrity
// without a second checksum, and a cache that cannot go stale — an object
// never changes, so anything holding a copy holds the right one.
type Hash string

const hashPrefix = "sha256."

// ParseHash validates a handle.
func ParseHash(s string) (Hash, error) {
	if len(s) != len(hashPrefix)+64 || !strings.HasPrefix(s, hashPrefix) {
		return "", fmt.Errorf("reservoir: %q is not sha256.<64 hex>", s)
	}
	if _, err := hex.DecodeString(s[len(hashPrefix):]); err != nil || strings.ToLower(s) != s {
		return "", fmt.Errorf("reservoir: %q is not sha256.<64 lower-case hex>", s)
	}
	return Hash(s), nil
}

func (h Hash) hex() string { return string(h)[len(hashPrefix):] }

// Meta is what the store knows about an object besides its bytes.
type Meta struct {
	Hash    Hash      `json:"hash"`
	Size    int64     `json:"size"`
	Type    string    `json:"type"` // media type, as the uploader said
	Created time.Time `json:"created"`
	Pinned  bool      `json:"pinned"`
}

var (
	ErrNotFound = errors.New("reservoir: no such object")
	ErrTooLarge = errors.New("reservoir: object too large")
)

// Store is a content-addressed object store on a directory.
//
// Layout: <dir>/o/<ab>/<hex> holds the bytes and <hex>.json the Meta, with
// <ab> the first two hex digits so no directory grows without bound.
// Writes go to <dir>/tmp and are renamed into place, so a crash never
// leaves a half-written object under a valid name.
type Store struct {
	dir     string
	ttl     time.Duration // unpinned objects older than this are swept
	maxSize int64

	mu sync.Mutex // serialises metadata updates
}

// Open prepares a store in dir. Unpinned objects expire after ttl; zero
// keeps them until they are unpinned and swept by hand. maxSize bounds a
// single object; zero means no bound.
func Open(dir string, ttl time.Duration, maxSize int64) (*Store, error) {
	for _, d := range []string{filepath.Join(dir, "o"), filepath.Join(dir, "tmp")} {
		if err := os.MkdirAll(d, 0o750); err != nil {
			return nil, err
		}
	}
	return &Store{dir: dir, ttl: ttl, maxSize: maxSize}, nil
}

func (s *Store) path(h Hash) string {
	x := h.hex()
	return filepath.Join(s.dir, "o", x[:2], x)
}

// Put stores an object and returns its name. Storing bytes that are
// already present keeps one copy and refreshes its age.
func (s *Store) Put(r io.Reader, mediaType string) (Meta, error) {
	tmp, err := os.CreateTemp(filepath.Join(s.dir, "tmp"), "put-*")
	if err != nil {
		return Meta{}, err
	}
	defer os.Remove(tmp.Name()) // a no-op once renamed

	sum := sha256.New()
	src := r
	if s.maxSize > 0 {
		src = io.LimitReader(r, s.maxSize+1)
	}
	n, err := io.Copy(io.MultiWriter(tmp, sum), src)
	if err == nil && s.maxSize > 0 && n > s.maxSize {
		err = ErrTooLarge
	}
	if err == nil {
		err = tmp.Sync()
	}
	if cerr := tmp.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		return Meta{}, err
	}

	h := Hash(hashPrefix + hex.EncodeToString(sum.Sum(nil)))
	if mediaType == "" {
		mediaType = "application/octet-stream"
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	p := s.path(h)
	m, err := s.readMeta(h)
	switch {
	case err == nil: // already held: keep it, refresh its age
		m.Created = time.Now().UTC()
	case errors.Is(err, ErrNotFound):
		if err := os.MkdirAll(filepath.Dir(p), 0o750); err != nil {
			return Meta{}, err
		}
		if err := os.Rename(tmp.Name(), p); err != nil {
			return Meta{}, err
		}
		m = Meta{Hash: h, Size: n, Type: mediaType, Created: time.Now().UTC()}
	default:
		return Meta{}, err
	}
	return m, s.writeMeta(m)
}

// Open returns the object's bytes and metadata. The caller closes the file.
func (s *Store) Get(h Hash) (*os.File, Meta, error) {
	s.mu.Lock()
	m, err := s.readMeta(h)
	s.mu.Unlock()
	if err != nil {
		return nil, Meta{}, err
	}
	f, err := os.Open(s.path(h))
	if errors.Is(err, os.ErrNotExist) {
		return nil, Meta{}, ErrNotFound
	}
	return f, m, err
}

// Stat returns an object's metadata.
func (s *Store) Stat(h Hash) (Meta, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.readMeta(h)
}

// Pin keeps an object from expiring, or with false lets it expire again.
func (s *Store) Pin(h Hash, pinned bool) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	m, err := s.readMeta(h)
	if err != nil {
		return err
	}
	m.Pinned = pinned
	return s.writeMeta(m)
}

// Sweep deletes unpinned objects older than the store's ttl and reports
// how many went. A store opened with ttl zero sweeps nothing.
func (s *Store) Sweep(now time.Time) (int, error) {
	if s.ttl <= 0 {
		return 0, nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	removed := 0
	err := s.each(func(m Meta) error {
		if m.Pinned || now.Sub(m.Created) < s.ttl {
			return nil
		}
		p := s.path(m.Hash)
		if err := os.Remove(p); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
		if err := os.Remove(p + ".json"); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
		removed++
		return nil
	})
	return removed, err
}

// Stats counts objects and their bytes — published by the reservoir node
// as properties, like any other node's health.
func (s *Store) Stats() (objects int, bytes int64, err error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	err = s.each(func(m Meta) error {
		objects++
		bytes += m.Size
		return nil
	})
	return objects, bytes, err
}

func (s *Store) each(fn func(Meta) error) error {
	return filepath.WalkDir(filepath.Join(s.dir, "o"), func(p string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() || !strings.HasSuffix(p, ".json") {
			return err
		}
		b, err := os.ReadFile(p)
		if err != nil {
			return err
		}
		var m Meta
		if err := json.Unmarshal(b, &m); err != nil {
			return fmt.Errorf("reservoir: %s: %w", p, err)
		}
		return fn(m)
	})
}

func (s *Store) readMeta(h Hash) (Meta, error) {
	b, err := os.ReadFile(s.path(h) + ".json")
	if errors.Is(err, os.ErrNotExist) {
		return Meta{}, ErrNotFound
	}
	if err != nil {
		return Meta{}, err
	}
	var m Meta
	if err := json.Unmarshal(b, &m); err != nil {
		return Meta{}, fmt.Errorf("reservoir: metadata for %s: %w", h, err)
	}
	return m, nil
}

// writeMeta replaces an object's metadata atomically.
func (s *Store) writeMeta(m Meta) error {
	b, err := json.Marshal(m)
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Join(s.dir, "tmp"), "meta-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if _, err := tmp.Write(b); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), s.path(m.Hash)+".json")
}
