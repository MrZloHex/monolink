package reservoir

import (
	"errors"
	"net/http"
	"strings"
)

// Handler serves object uploads, downloads (including Range/HEAD), and pin changes.
// It performs no authentication; serve behind TLS that verifies bubble client certificates.
func Handler(s *Store) http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("PUT /o", func(w http.ResponseWriter, r *http.Request) {
		m, err := s.Put(r.Body, r.Header.Get("Content-Type"))
		if err != nil {
			fail(w, err)
			return
		}
		w.Header().Set("Location", "/o/"+string(m.Hash))
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		w.WriteHeader(http.StatusCreated)
		w.Write([]byte(string(m.Hash) + "\n"))
	})

	mux.HandleFunc("GET /o/{hash}", func(w http.ResponseWriter, r *http.Request) {
		h, err := ParseHash(r.PathValue("hash"))
		if err != nil {
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		f, m, err := s.Get(h)
		if err != nil {
			fail(w, err)
			return
		}
		defer f.Close()
		// Allow private caching without exposing authenticated objects to shared caches.
		w.Header().Set("Content-Type", m.Type)
		w.Header().Set("ETag", `"`+string(h)+`"`)
		w.Header().Set("Cache-Control", "private, max-age=31536000, immutable")
		http.ServeContent(w, r, "", m.Created, f) // handles Range and HEAD
	})

	pin := func(pinned bool) http.HandlerFunc {
		return func(w http.ResponseWriter, r *http.Request) {
			h, err := ParseHash(r.PathValue("hash"))
			if err != nil {
				http.Error(w, err.Error(), http.StatusBadRequest)
				return
			}
			if err := s.Pin(h, pinned); err != nil {
				fail(w, err)
				return
			}
			w.WriteHeader(http.StatusNoContent)
		}
	}
	mux.HandleFunc("POST /o/{hash}/pin", pin(true))
	mux.HandleFunc("DELETE /o/{hash}/pin", pin(false))
	return mux
}

func fail(w http.ResponseWriter, err error) {
	switch {
	case errors.Is(err, ErrNotFound):
		http.Error(w, err.Error(), http.StatusNotFound)
	case errors.Is(err, ErrTooLarge):
		http.Error(w, err.Error(), http.StatusRequestEntityTooLarge)
	default:
		http.Error(w, strings.TrimPrefix(err.Error(), "reservoir: "), http.StatusInternalServerError)
	}
}
