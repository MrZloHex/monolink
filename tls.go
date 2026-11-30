//go:build cgo

package monolink

import (
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"net/url"
	"os"
)

// LoadClientTLS configures mTLS with TLS 1.3 and only the supplied CA roots.
func LoadClientTLS(certFile, keyFile, serverCAFile string) (*tls.Config, error) {
	if serverCAFile == "" {
		return nil, errors.New("no CA to check the hub by: the bubble CA's certificate is needed")
	}
	cert, err := tls.LoadX509KeyPair(certFile, keyFile)
	if err != nil {
		return nil, fmt.Errorf("load client certificate: %w", err)
	}
	pem, err := os.ReadFile(serverCAFile)
	if err != nil {
		return nil, fmt.Errorf("read server CA bundle: %w", err)
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(pem) {
		return nil, fmt.Errorf("no certificates parsed from server CA file %q", serverCAFile)
	}
	return &tls.Config{
		Certificates: []tls.Certificate{cert},
		RootCAs:      pool,
		MinVersion:   tls.VersionTLS13,
	}, nil
}

// SecureTLS requires wss://, a client certificate/key, and a CA bundle.
func SecureTLS(hubURL, certFile, keyFile, caFile string) (*tls.Config, error) {
	if u, err := url.Parse(hubURL); err != nil || u.Scheme != "wss" {
		return nil, fmt.Errorf("the hub is reached over wss:// only, not %q", hubURL)
	}
	if certFile == "" || keyFile == "" {
		return nil, errors.New("a certificate and its key are needed to reach the hub")
	}
	return LoadClientTLS(certFile, keyFile, caFile)
}
