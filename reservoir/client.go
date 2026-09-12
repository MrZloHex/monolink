package reservoir

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"
	"net/http"
	"strings"
)

// ErrCorrupt reports an object whose bytes do not match its name.
var ErrCorrupt = errors.New("reservoir: object does not match its hash")

// Client reads and writes a reservoir over HTTPS.
type Client struct {
	base string
	hc   *http.Client
}

// NewClient uses baseURL and an optional client TLS config.
// Use HTTPS in production; the URL scheme selects the transport.
func NewClient(baseURL string, tlsCfg *tls.Config) *Client {
	tr := http.DefaultTransport.(*http.Transport).Clone()
	if tlsCfg != nil {
		tr.TLSClientConfig = tlsCfg.Clone()
	}
	return &Client{base: strings.TrimRight(baseURL, "/"), hc: &http.Client{Transport: tr}}
}

// Put uploads an object and returns its hash.
func (c *Client) Put(ctx context.Context, r io.Reader, mediaType string) (Hash, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodPut, c.base+"/o", r)
	if err != nil {
		return "", err
	}
	if mediaType != "" {
		req.Header.Set("Content-Type", mediaType)
	}
	res, err := c.hc.Do(req)
	if err != nil {
		return "", err
	}
	defer res.Body.Close()
	if err := status(res, http.StatusCreated); err != nil {
		return "", err
	}
	b, err := io.ReadAll(io.LimitReader(res.Body, 128))
	if err != nil {
		return "", err
	}
	return ParseHash(strings.TrimSpace(string(b)))
}

// Get streams an object; read to EOF and check errors to verify its hash.
// Closing early does not verify integrity.
func (c *Client) Get(ctx context.Context, h Hash) (io.ReadCloser, string, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, c.base+"/o/"+string(h), nil)
	if err != nil {
		return nil, "", err
	}
	res, err := c.hc.Do(req)
	if err != nil {
		return nil, "", err
	}
	if err := status(res, http.StatusOK); err != nil {
		res.Body.Close()
		return nil, "", err
	}
	return &verified{rc: res.Body, want: h.hex(), sum: sha256.New()}, res.Header.Get("Content-Type"), nil
}

// Pin keeps an object from expiring; false lets it expire again.
func (c *Client) Pin(ctx context.Context, h Hash, pinned bool) error {
	method := http.MethodPost
	if !pinned {
		method = http.MethodDelete
	}
	req, err := http.NewRequestWithContext(ctx, method, c.base+"/o/"+string(h)+"/pin", nil)
	if err != nil {
		return err
	}
	res, err := c.hc.Do(req)
	if err != nil {
		return err
	}
	defer res.Body.Close()
	return status(res, http.StatusNoContent)
}

func status(res *http.Response, want int) error {
	switch res.StatusCode {
	case want:
		return nil
	case http.StatusNotFound:
		return ErrNotFound
	case http.StatusRequestEntityTooLarge:
		return ErrTooLarge
	}
	b, _ := io.ReadAll(io.LimitReader(res.Body, 256))
	return fmt.Errorf("reservoir: %s: %s", res.Status, strings.TrimSpace(string(b)))
}

// verified hashes what passes through and checks it at EOF.
type verified struct {
	rc   io.ReadCloser
	want string
	sum  hash.Hash
}

func (v *verified) Read(p []byte) (int, error) {
	n, err := v.rc.Read(p)
	v.sum.Write(p[:n])
	if err == io.EOF && hex.EncodeToString(v.sum.Sum(nil)) != v.want {
		return n, ErrCorrupt
	}
	return n, err
}

func (v *verified) Close() error { return v.rc.Close() }
