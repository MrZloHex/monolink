package reservoir

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

func TestAnObjectIsNeverPubliclyCacheable(t *testing.T) {
	s, err := Open(t.TempDir(), time.Hour, 1<<20)
	if err != nil {
		t.Fatal(err)
	}
	h := Handler(s)

	put := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodPut, "/o", strings.NewReader("a card for the morning"))
	req.Header.Set("Content-Type", "text/plain")
	h.ServeHTTP(put, req)
	if put.Code != http.StatusCreated {
		t.Fatalf("PUT: %d %s", put.Code, put.Body)
	}

	get := httptest.NewRecorder()
	h.ServeHTTP(get, httptest.NewRequest(http.MethodGet, put.Header().Get("Location"), nil))
	cc := get.Header().Get("Cache-Control")
	if get.Code != http.StatusOK || !strings.Contains(cc, "private") || strings.Contains(cc, "public") {
		t.Fatalf("GET: %d, Cache-Control %q", get.Code, cc)
	}
}
