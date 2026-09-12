package marshal

import (
	"context"
	"crypto/ed25519"
	"encoding/base64"
	"fmt"
	"strconv"
	"time"

	"github.com/MrZloHex/monolink"
)

// Calls use v2 and return *monolink.ReplyError for ERR replies.
// Sign-in requests use the bare node address until a ticket is presented.

// Session contains the token, person, and expiry.
type Session struct {
	Token   string
	User    string
	Expires time.Time
}

// SessionInfo describes a session without exposing its token.
type SessionInfo struct {
	User  string
	Panel string
	Since time.Time
}

// KeyInfo is one of a person's keys as GET:KEYS lists it.
type KeyInfo struct {
	Ref   string // Credential.Ref
	Kind  string
	Label string
	Added time.Time
}

func ask(ctx context.Context, c *monolink.Client, verb, noun string, args ...string) (monolink.Message, error) {
	return c.RequestDialect(ctx, monolink.V2, Node, verb, noun, args...)
}

func askAsNode(ctx context.Context, c *monolink.Client, verb, noun string, args ...string) (monolink.Message, error) {
	return c.RequestAsNode(ctx, Node, verb, noun, args...)
}

// Challenge requests a single-use panel nonce, valid for one minute.
func Challenge(ctx context.Context, c *monolink.Client) (string, error) {
	r, err := askAsNode(ctx, c, monolink.VerbAuth, NounChallenge)
	if err != nil {
		return "", err
	}
	if r.Noun != NounChallenge || len(r.Args) != 1 {
		return "", fmt.Errorf("marshal: expected a challenge, got %s:%s", r.Verb, r.Noun)
	}
	return r.Args[0], nil
}

// SignInPasskey signs in whoever's passkey made a, in answer to nonce.
func SignInPasskey(ctx context.Context, c *monolink.Client, nonce string, a Assertion) (Session, error) {
	r, err := askAsNode(ctx, c, monolink.VerbAuth, NounPasskey, PasskeyArgs(nonce, a)...)
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// SignInKey signs name in with a panel's own key, whose credential id is id.
func SignInKey(ctx context.Context, c *monolink.Client, name, id string, key ed25519.PrivateKey) (Session, error) {
	nonce, err := Challenge(ctx, c)
	if err != nil {
		return Session{}, err
	}
	sig := ed25519.Sign(key, KeyMessage(name, c.NodeID(), nonce))
	r, err := askAsNode(ctx, c, monolink.VerbAuth, NounKey, nonce, name, id, base64.RawURLEncoding.EncodeToString(sig))
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// Proof shows marshal that whoever offers a key holds it: given one of
// marshal's challenges, the arguments that answer it with that key. A code
// says a key may be added; only the key can say it is the offerer's.
type Proof func(nonce string) ([]string, error)

// KeyProof proves a panel's own key: its signature over KeyMessage, as
// signing in with it gives — name at panel.
func KeyProof(key ed25519.PrivateKey, name, panel string) Proof {
	return func(nonce string) ([]string, error) {
		return []string{nonce, base64.RawURLEncoding.EncodeToString(ed25519.Sign(key, KeyMessage(name, panel, nonce)))}, nil
	}
}

// PasskeyProof proves a passkey just made: assert has it answer nonce as
// signing in does — in a browser, navigator.credentials.get allowing that
// credential alone. The person is verified again, and the key shown to sign
// for this site.
func PasskeyProof(assert func(nonce string) (Assertion, error)) Proof {
	return func(nonce string) ([]string, error) {
		a, err := assert(nonce)
		if err != nil {
			return nil, err
		}
		return PasskeyArgs(nonce, a), nil
	}
}

// Enrol creates the first person with full grants and signs them in using the setup code.
func Enrol(ctx context.Context, c *monolink.Client, code, name string, cred Credential, prove Proof) (Session, error) {
	return register(ctx, c, NounEnrol, code, name, cred, prove)
}

// Redeem adds a credential using an invitation code and signs the person in.
func Redeem(ctx context.Context, c *monolink.Client, code, name string, cred Credential, prove Proof) (Session, error) {
	return register(ctx, c, NounRedeem, code, name, cred, prove)
}

// register offers cred for name: the code, the name, the credential — its
// label always, if empty — and the key's answer to a fresh challenge.
func register(ctx context.Context, c *monolink.Client, noun, code, name string, cred Credential, prove Proof) (Session, error) {
	nonce, err := Challenge(ctx, c)
	if err != nil {
		return Session{}, err
	}
	proof, err := prove(nonce)
	if err != nil {
		return Session{}, err
	}
	args := append(append([]string{code, name}, cred.Args()...), proof...)
	r, err := askAsNode(ctx, c, monolink.VerbAuth, noun, args...)
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// Resume checks a session this panel holds, and extends it.
func Resume(ctx context.Context, c *monolink.Client, token string) (Session, error) {
	r, err := askAsNode(ctx, c, monolink.VerbSet, NounSession, token)
	if err != nil {
		return Session{}, err
	}
	return parseSession(r)
}

// SignOut ends a session.
func SignOut(ctx context.Context, c *monolink.Client, token string) error {
	_, err := askAsNode(ctx, c, monolink.VerbStop, NounSession, token)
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

// A change to people, keys or grants names the session it is made in, by
// its token: marshal takes it only from that session's panel and person,
// and only within FreshSignIn of its sign-in — a panel's name says nothing
// of which session, since every browser is MONOWEB. Sign in again for a
// later change; the new session is the one to name.

// FreshSignIn is how long after signing in a session may change people,
// keys or grants.
const FreshSignIn = 5 * time.Minute

// Invite creates a one-time credential invitation; inviting others requires MARSHAL.NEW.INVITE.
func Invite(ctx context.Context, c *monolink.Client, token, name string) (code string, expires time.Time, err error) {
	r, err := ask(ctx, c, monolink.VerbNew, NounInvite, token, name)
	if err != nil {
		return "", time.Time{}, err
	}
	if len(r.Args) != 2 {
		return "", time.Time{}, fmt.Errorf("marshal: expected an invitation, got %d fields", len(r.Args))
	}
	exp, err := time.Parse(time.RFC3339, r.Args[1])
	return r.Args[0], exp, err
}

// Keys lists a person's keys. Anyone may list their own.
func Keys(ctx context.Context, c *monolink.Client, name string) ([]KeyInfo, error) {
	r, err := ask(ctx, c, monolink.VerbGet, NounKeys, name)
	if err != nil {
		return nil, err
	}
	out := make([]KeyInfo, 0, len(r.Args))
	for _, a := range r.Args {
		p, err := monolink.SplitRecord(a)
		if err != nil || len(p) != 4 {
			return nil, fmt.Errorf("marshal: bad key record %q", a)
		}
		added, _ := time.Parse(time.RFC3339, p[3])
		out = append(out, KeyInfo{Ref: p[0], Kind: p[1], Label: p[2], Added: added})
	}
	return out, nil
}

// RemoveKey removes a credential and its sessions; the last credential cannot be removed.
func RemoveKey(ctx context.Context, c *monolink.Client, token, name, ref string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounKey, token, name, ref)
	return err
}

// RemoveUser removes a person and ends their sessions.
func RemoveUser(ctx context.Context, c *monolink.Client, token, name string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounUser, token, name)
	return err
}

// SignOutEverywhere ends every session, invitation and ticket of name's —
// for when a device is gone, and its token with it. Their keys stay. For
// oneself it needs no fresh sign-in. It returns how many sessions ended.
func SignOutEverywhere(ctx context.Context, c *monolink.Client, token, name string) (int, error) {
	r, err := ask(ctx, c, monolink.VerbStop, NounSessions, token, name)
	if err != nil {
		return 0, err
	}
	if len(r.Args) != 2 {
		return 0, fmt.Errorf("marshal: expected who and how many, got %d fields", len(r.Args))
	}
	return strconv.Atoi(r.Args[1])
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
func Grant(ctx context.Context, c *monolink.Client, token, user, pattern string) error {
	_, err := ask(ctx, c, monolink.VerbSet, NounGrant, token, user, pattern)
	return err
}

// Revoke removes one grant.
func Revoke(ctx context.Context, c *monolink.Client, token, user, pattern string) error {
	_, err := ask(ctx, c, monolink.VerbStop, NounGrant, token, user, pattern)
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

// Allow checks the action against the session token via MARSHAL.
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
