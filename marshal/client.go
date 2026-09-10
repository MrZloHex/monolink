package marshal

import (
	"context"
	"fmt"
	"time"

	"github.com/MrZloHex/monolink"
)

// The calls a panel makes. Each asks MARSHAL in v2, whatever the panel
// otherwise speaks, and returns an ERR answer as a *monolink.ReplyError —
// CodeDenied for a wrong secret or a missing grant, CodeBusy while a name
// is locked out, CodeNAC for a session that is gone.

// Session is a panel's hold on a person being signed in.
type Session struct {
	Token   string
	User    string
	Expires time.Time
}

// SessionInfo is an open session as GET:SESSIONS lists it. The token stays
// with the panel that holds it.
type SessionInfo struct {
	User  string
	Panel string
	Since time.Time
}

func ask(ctx context.Context, c *monolink.Client, verb, noun string, args ...string) (monolink.Message, error) {
	return c.RequestDialect(ctx, monolink.V2, Node, verb, noun, args...)
}

// SignIn proves name knows secret and opens a session for this panel. The
// secret stays here: marshal sends a challenge, and this answers it.
func SignIn(ctx context.Context, c *monolink.Client, name, secret string) (Session, error) {
	r, err := ask(ctx, c, monolink.VerbAuth, NounUser, name)
	if err != nil {
		return Session{}, err
	}
	if r.Noun != NounChallenge || len(r.Args) != 2 {
		return Session{}, fmt.Errorf("marshal: expected a challenge, got %s:%s", r.Verb, r.Noun)
	}
	kdf, err := ParseKDF(r.Args[0])
	if err != nil {
		return Session{}, err
	}
	nonce := r.Args[1]
	proof := Proof(kdf.Verifier(secret), name, c.NodeID(), nonce)
	r, err = ask(ctx, c, monolink.VerbAuth, NounProof, name, nonce, proof)
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// Enrol creates the bubble's first person with the code marshal printed,
// grants them everything, and signs them in.
func Enrol(ctx context.Context, c *monolink.Client, code, name, secret string) (Session, error) {
	kdf, err := NewKDF()
	if err != nil {
		return Session{}, err
	}
	r, err := ask(ctx, c, monolink.VerbAuth, NounEnrol, code, name, kdf.String(), kdf.Verifier(secret))
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// Resume checks a session a panel kept from before, and extends it.
func Resume(ctx context.Context, c *monolink.Client, token string) (Session, error) {
	r, err := ask(ctx, c, monolink.VerbSet, NounSession, token)
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// SignOut ends a session.
func SignOut(ctx context.Context, c *monolink.Client, token string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounSession, token)
	return err
}

func parseSession(r monolink.Message) (Session, error) {
	if r.Noun != NounSession || len(r.Args) != 3 {
		return Session{}, fmt.Errorf("marshal: expected a session, got %s:%s", r.Verb, r.Noun)
	}
	exp, err := time.Parse(time.RFC3339, r.Args[2])
	if err != nil {
		return Session{}, fmt.Errorf("marshal: session expiry %q: %w", r.Args[2], err)
	}
	return Session{Token: r.Args[0], User: r.Args[1], Expires: exp}, nil
}

// NewUser adds a person. The verifier is made here, so the secret never
// leaves the panel it was typed at.
func NewUser(ctx context.Context, c *monolink.Client, name, secret string) error {
	return setSecret(ctx, c, monolink.VerbNew, name, secret)
}

// SetSecret changes a person's secret. Anyone may change their own.
func SetSecret(ctx context.Context, c *monolink.Client, name, secret string) error {
	return setSecret(ctx, c, monolink.VerbSet, name, secret)
}

func setSecret(ctx context.Context, c *monolink.Client, verb, name, secret string) error {
	kdf, err := NewKDF()
	if err != nil {
		return err
	}
	_, err = ask(ctx, c, verb, NounUser, name, kdf.String(), kdf.Verifier(secret))
	return err
}

// RemoveUser removes a person and ends their sessions.
func RemoveUser(ctx context.Context, c *monolink.Client, name string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounUser, name)
	return err
}

// Users lists the people in the bubble.
func Users(ctx context.Context, c *monolink.Client) ([]string, error) {
	r, err := ask(ctx, c, monolink.VerbGet, NounUsers)
	return r.Args, err
}

// Grants lists what a person may do. Anyone may read their own.
func Grants(ctx context.Context, c *monolink.Client, user string) ([]string, error) {
	r, err := ask(ctx, c, monolink.VerbGet, NounGrants, user)
	return r.Args, err
}

// Grant lets a person do what pattern covers.
func Grant(ctx context.Context, c *monolink.Client, user, pattern string) error {
	_, err := ask(ctx, c, monolink.VerbSet, NounGrant, user, pattern)
	return err
}

// Revoke removes one grant.
func Revoke(ctx context.Context, c *monolink.Client, user, pattern string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounGrant, user, pattern)
	return err
}

// Sessions lists who is signed in where.
func Sessions(ctx context.Context, c *monolink.Client) ([]SessionInfo, error) {
	r, err := ask(ctx, c, monolink.VerbGet, NounSessions)
	if err != nil {
		return nil, err
	}
	out := make([]SessionInfo, 0, len(r.Args))
	for _, a := range r.Args {
		p, err := monolink.SplitRecord(a)
		if err != nil || len(p) != 3 {
			return nil, fmt.Errorf("marshal: bad session record %q", a)
		}
		since, err := time.Parse(time.RFC3339, p[2])
		if err != nil {
			return nil, fmt.Errorf("marshal: bad session record %q: %w", a, err)
		}
		out = append(out, SessionInfo{User: p[0], Panel: p[1], Since: since})
	}
	return out, nil
}

// Allow asks whether the person holding token may do action. For a panel
// that would rather ask than match grants itself.
func Allow(ctx context.Context, c *monolink.Client, token, action string) (ok bool, reason string, err error) {
	r, err := ask(ctx, c, monolink.VerbGet, NounAllow, token, action)
	if err != nil {
		return false, "", err
	}
	if len(r.Args) == 0 {
		return false, "", fmt.Errorf("marshal: empty ALLOW answer")
	}
	if r.Args[0] == "YES" {
		return true, "", nil
	}
	if len(r.Args) > 1 {
		reason = r.Args[1]
	}
	return false, reason, nil
}
