███╗   ███╗ ██████╗ ███╗   ██╗ ██████╗ ██╗     ██╗████████╗██╗  ██╗
████╗ ████║██╔═══██╗████╗  ██║██╔═══██╗██║     ██║╚══██╔══╝██║  ██║
██╔████╔██║██║   ██║██╔██╗ ██║██║   ██║██║     ██║   ██║   ███████║
██║╚██╔╝██║██║   ██║██║╚██╗██║██║   ██║██║     ██║   ██║   ██╔══██║
██║ ╚═╝ ██║╚██████╔╝██║ ╚████║╚██████╔╝███████╗██║   ██║   ██║  ██║
╚═╝     ╚═╝ ╚═════╝ ╚═╝  ╚═══╝ ╚═════╝ ╚══════╝╚═╝   ╚═╝   ╚═╝  ╚═╝




  ░▒▓█ _monolink_ █▓▒░
  The protocol of the bubble - control, bulk and stream 

  ───────────────────────────────────────────────────────────────
  ▓ OVERVIEW
  **monolink** is how a node joins a MONOLITH bubble. It is the reference
  implementation of `../monolith/SPEC.txt`: every Go node, panel and service
  uses it, and every other implementation.

  Three planes, because a bubble holds an ATmega328P and a telephone:

  ▪ **control** — `monolink`. Small, text, legible frames over the concentrator.
  ▪ **bulk**    — `monolink/reservoir`. Objects named by their hash, over HTTPS.
  ▪ **stream**  — `monolink/stream`. Negotiated on the bus, then direct.

  The bus carries meaning, never weight.

  ───────────────────────────────────────────────────────────────
  ▓ VERSIONS
  Consumed as a published module: tag, then `go get` in each consumer.
  ▪ v0.3.1 (2026-09-13) — marshal changes that name their session, a Proof
    for Enrol and Redeem; the client dials again after a clean close,
    pings, and gives a write 10 s.
  ▪ v0.3.0 (2026-09-12) — passkeys, tickets, RequestAsNode, SecureTLS; no
    frame arguments in logs; late replies dropped; at most 64 handlers.

  ───────────────────────────────────────────────────────────────
  ▓ THE WIRE
  Two dialects run on one bus while the bubble migrates. One character tells
  them apart: v2 begins with a digit, v1 with a letter.

    v1   TO:VERB:NOUN[:ARG...]:FROM                  no escaping
    v2   2:ID:FROM:TO:VERB:NOUN[:ARG...]             escaped, correlated

  v2 escapes "%" and ":" in every field, so a colon a person typed is a colon,
  not a separator. Structured arguments add a second layer for "|". There is no
  sanitising: nothing is ever silently rewritten.

  **The bus itself carries v2 only.** The enforcing concentrator refuses every
  v1 frame (SECURITY.txt §5): v1 has no id, and names its sender in its last
  field. So a node on the bus sends `WithDialect(V2)`. v1 lives on where the
  hub never sees it — vertex's serial line, behind uart2ws.

  `testdata/conformance.json` is the contract - 60 cases of escaping, records,
  addresses, parsing and encoding. **Add a case before changing any codec.**

  ───────────────────────────────────────────────────────────────
  ▓ CONTROL PLANE

  ─── A CLIENT ───
  ```go
  c := monolink.New("GOVERNOR", "wss://192.168.0.69:8443",
      monolink.WithTLS(tlsCfg), monolink.WithDialect(monolink.V2))
  c.Connect(ctx)

  r, err := c.Request(ctx, "ACHTUNG", monolink.VerbGet, "JOBS")
  var re *monolink.ReplyError
  if errors.As(err, &re) { /* re.Code: BUSY, NAC, DENIED ... */ }
  ```
  ▪ `Request` matches the answer by id in v2, and falls back to oldest-first per
    sender in v1 - best effort, which is v1's weakness, not the library's.
  ▪ `Reply` always answers in the dialect it was asked in, so nodes migrate one
    at a time and their correspondents never notice.
  ▪ A panel qualifies itself with the person signed in: `c.SetActor("mzh")`
    sends as `MONOVIEW.mzh`.
  ▪ Replies nobody is waiting for still reach `Handle` and the inbox.
  ▪ The connection is kept: after any close — a clean one too, a hub
    restarting — the client dials again every `WithReconnect` interval (3 s;
    0 gives up, and `Connected` says so). It pings every 30 s and leaves a hub
    silent for 75 s; a frame that cannot go out in 10 s fails, and the
    connection with it.

  ─── A PANEL'S TICKET ───
  ```go
  t, err := marshal.Ticketed(ctx, c, session.Token) // from marshal, shown to the hub
  ```
  A panel may do nothing but sign in until the hub holds a ticket for its
  person; renew it every few minutes. A ticket is
  `<person>:<panel>:<issued ms>:<expires s>:<signature>:<grant>...`, signed by
  marshal's Ed25519 key over "monolith-ticket-2\0" and the other fields.
  `Ticket.Check` refuses one expired, one lasting longer than `TicketTTL`
  (ten minutes, plus `ClockSkew`), and one signed in the future; the hub adds
  its own refusals. SPEC.txt §24.

  ─── A PANEL'S KEY, AND CHANGES ───
  ```go
  s, err := marshal.Redeem(ctx, c, code, name, cred, marshal.KeyProof(key, name, c.NodeID()))
  err = marshal.Grant(ctx, c, s.Token, "dasha", "VERTEX.*")
  ```
  marshal takes a key only with its answer to a challenge: `KeyProof` for a
  panel's own key, `PasskeyProof` for a passkey just made. A change to people,
  keys or grants names its session, which must be this panel's and signed in
  within `FreshSignIn` (five minutes): for a later change, sign in again and
  name the new session.

  ─── A NODE ───
  ```go
  n := monolink.NewNode(c, monolink.NodeInfo{
      Class: monolink.ClassNode, Product: "vertex", Version: "2.1.1"})

  lamp := n.WritableProp("LAMP.STATE", monolink.Bool(), "the desk lamp",
      func(v string) error { return setRelay(v == "ON") })
  n.WritableProp("LED.BRIGHT", monolink.Int(0, 255), "brightness", setPWM)
  n.Action("BUZZ.BEEP", monolink.Int(0, 5000), "how long", beep)

  lamp.Set("OFF") // somebody pulled the cord: published if it changed
  ```
  The node answers GET, SET and DO, registers itself and every property on
  connect, re-registers when anyone calls the roll (`GET:REG`), and publishes a
  property whenever it changes. It keeps no list of subscribers — which is what
  lets a small node take part. UPTIME and VERSION come for free.

  Types - `Bool Int Str Enum Time Dur Blob None` - validate and canonicalise:
  "on" is stored as "ON", "007" as "7". Panels render controls from them.

  A Node handles v2 only. Every v1 message, and every noun it does not own,
  falls through to the client's `"*"` handler - so a service can adopt the
  object model one noun at a time with its old handlers intact.

  ───────────────────────────────────────────────────────────────
  ▓ BULK PLANE — reservoir
  ```go
  store, _ := reservoir.Open("/var/lib/reservoir", 7*24*time.Hour, 64<<20)
  http.Serve(tlsListener, reservoir.Handler(store))   // client certs required

  rc := reservoir.NewClient("https://reservoir:8444", tlsCfg)
  h, _ := rc.Put(ctx, clip, "audio/ogg")       // sha256.<64 hex>
  c.Send("VOX", monolink.VerbNew, "UTTER", string(h))
  ```
  Content-addressed, so storing the same bytes twice keeps one copy. Reads are
  verified against the name as they stream: a damaged copy fails with
  `ErrCorrupt` instead of being believed. Range requests work; unpinned objects
  expire; `Stats` feeds the node's health properties.

  ───────────────────────────────────────────────────────────────
  ▓ STREAM PLANE
  ```go
  l, _ := stream.Listen(":9000", "domofon.local", tlsCfg)
  offer, _ := l.Offer("AUDIO", "opus", 30*time.Second)
  req.Reply(monolink.VerbOK, stream.NounStream, offer.Args()...)
  conn, _ := l.Accept()                         // only for issued tokens
  ```
  The caller reads the reply with `stream.ParseOffer` and connects with
  `stream.Dial`. Tokens are single use and expire; anything else is refused.

  ───────────────────────────────────────────────────────────────
  ▓ MIGRATING A NODE
  ▪ Clients default to **v1**. Switch a node with `WithDialect(V2)` once
    everything it talks to parses v2 - and before it joins the enforcing
    hub, which carries nothing else. Every node the server runs is switched.
  ▪ In v1, `Send` joins fields exactly as monolink v0.1 did, colons and all.
    **Code relies on this:** monoview sends an alarm's date and time as one
    `"date:time"` argument that v1 splits into two. In v2 that argument stays
    one field, escaped — change the sender before switching its dialect.
  ▪ The v0.1 API is unchanged: `New`, `Handle`, `Send`, `Request.Reply`,
    `Message`, `Parse`, `Encode`, `LoadClientTLS`.

  ───────────────────────────────────────────────────────────────
  ▓ FINAL WORDS
  One link. Three planes. The colon is a separator again, and only that.
