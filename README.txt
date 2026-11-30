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
  ▪ v1.0.0 (unreleased) — the wire is one C core (`c/monolink.h`) that Go calls
    through cgo; v1 is gone; no per-argument limit; streamed replies
    (MORE...END); many requests in flight; handlers keep a sender's order;
    `marshal`, `reservoir` and `stream` are modules of their own. See
    ▓ THE C CORE, below, and ▓ MIGRATING A NODE.
  ▪ v0.3.1 (2026-09-13) — marshal changes that name their session, a Proof
    for Enrol and Redeem; the client dials again after a clean close,
    pings, and gives a write 10 s.
  ▪ v0.3.0 (2026-09-12) — passkeys, tickets, RequestAsNode, SecureTLS; no
    frame arguments in logs; late replies dropped; at most 64 handlers.

  ───────────────────────────────────────────────────────────────
  ▓ THE WIRE
    2:ID:FROM:TO:VERB:NOUN[:ARG...]               escaped, correlated

  "%" and ":" are escaped in every argument, so a colon a person typed is a
  colon, not a separator. Structured arguments add a second layer for "|".
  There is no sanitising: nothing is ever silently rewritten, and an argument
  is bytes - as long as the frame (4096 B, 512 for a leaf) allows. v1 is
  gone: a frame that does not begin "2:" is refused (E_VERSION), by the Go
  binding as by the hub.

  `testdata/conformance.json` (format 2) is the contract: escaping, records,
  addresses, parsing and encoding, generated size cases, stream rules, values
  and REG. The Go test runs every section. **Add a case before changing any
  codec.**

  ───────────────────────────────────────────────────────────────
  ▓ THE C CORE
  The wire is implemented once, in freestanding C (`c/`): frame parse and
  build, both escape layers, addresses, limits, type and value checks, REG,
  the request table, stream reassembly and stream sending. The Go package
  compiles it in with cgo and keeps only I/O, goroutines, TLS, reconnect and
  API glue - there is no second Go codec to drift. `make -C c test` runs the
  core under ASan and UBSan; `go test` runs the same table against the binding.

  **Building needs cgo**: `CGO_ENABLED=1` and a C compiler. A release links
  static (deploy/build.sh):

    CGO_ENABLED=1 go build -trimpath -buildvcs=false -tags netgo,osusergo \
      -buildmode=pie -ldflags '-s -w -buildid= -linkmode external -extldflags "-static-pie -Wl,-z,relro,-z,now"'

  Under `CGO_ENABLED=0` the package fails to compile, with a name that says so.
  There is no pure-Go fallback, on purpose: a second codec is what drifts.
  So a cross-compile needs a C toolchain for the target (CC=...), and a
  consumer that wants to build without one (a client for another OS, say)
  cannot. Releases are static-pie with full RELRO and BIND_NOW (see
  deploy/build.sh).
  Memory: Go passes flat buffers and plain structs and C keeps nothing but the
  request table, which lives in C memory behind one mutex and is freed by
  `Close`. It is allocated at the first request, not at `New`, and a Client
  (or Tracker) that is dropped without `Close` is freed when collected
  (runtime.AddCleanup), so an abandoned one leaks nothing. Go's own `-race` and cgocheck run in the tests.

  ───────────────────────────────────────────────────────────────
  ▓ CONTROL PLANE

  ─── A CLIENT ───
  ```go
  c := monolink.New("GOVERNOR", "wss://192.168.0.69:8443",
      monolink.WithTLS(tlsCfg))
  c.Connect(ctx)

  r, err := c.Request(ctx, "ACHTUNG", monolink.VerbGet, "JOBS")
  var re *monolink.ReplyError
  if errors.As(err, &re) { /* re.Code: BUSY, NAC, DENIED ... */ }
  ```
  ▪ `Request` matches the answer by id AND sender, in the core's request
    table. Up to `WithWindow` (16) requests are in flight at once; one more
    fails at once with ERR:BUSY (`ErrWindowFull`), never queued. Each frame of
    an answer must arrive within `WithRequestTimeout` (60 s) or the context's
    deadline, whichever is nearer.
  ▪ **Streamed answers** (MORE...END) are assembled by `Request` into one
    `Message`: Verb OK, Args of every part in order, `Parts` the count. A
    stream that breaks a rule is a `*StreamError` (`ErrStream`), never a short
    answer; everything further under that id is dropped, as is the whole of
    an answer to a request given up on. `RequestStream` returns the parts as
    they arrive (`Next`, then io.EOF).
  ▪ A handler answers a large result with `req.ReplyStream(noun, args...)`:
    one OK if it fits, else a stream planned whole first (nothing is sent if it
    cannot be: `ErrTooBig`, answer ERR:MEM). A `Node` action's results do
    this on their own. Frames to a node that declared a smaller limit in
    REG:NODE are held to it (`SetPeerMaxFrame`).
  ▪ A service that reads its requests from `Inbox()` (to keep their order)
    answers the same way: `c.ReplyStream(msg, noun, args...)` is
    `req.ReplyStream` for a message taken from the inbox, `c.Reply(msg, verb,
    noun, args...)` is `req.Reply`, and `c.RequestOf(msg)` gives the `*Request`
    itself. All take the one planner and the asker's declared limit.
  ▪ **Handlers keep order.** A sender's frames are handled one at a time, in
    the order they arrived; different senders run at once (at most 64). A
    sender may have 32 waiting behind the running one; past that, and past 64
    senders, a request is answered ERR:BUSY at once. A handler may `Request`
    freely (answers are matched on the read loop) - but two nodes whose
    handlers each `Request` the other wait out their timeouts. `Inbox()` is in
    order too.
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

  Every noun a Node does not own falls through to the client's `"*"` handler - so a service can adopt the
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
  ▓ MIGRATING A NODE (to 1.0)
  ▪ The Go API is kept. `WithDialect(V2)` is a no-op; `WithDialect(V1)`,
    `Message{Version: V1}` and `RequestDialect(V1, ...)` are refused with
    `ErrV1Removed`. `Encode` (the v1 builder) is gone. A zero `Version` is v2.
  ▪ `MaxField` (256) is no longer a protocol limit and nothing here applies
    it; it stays so code that used it as a size of its own compiles. `Str(0)`
    is as long as the frame carries. `Parse` no longer trims whitespace.
  ▪ The Go package needs cgo (see ▓ THE C CORE).
  ▪ `monolink/marshal`, `monolink/reservoir` and `monolink/stream` are
    modules of their own: `go get` them next to monolink. For local work,
    `monolith/monolink.work` lists them all.
  ▪ A reply to nothing this client asked still reaches the inbox and handlers
    (a relay owns it); one that names a request sent to another node is
    dropped, and the answer to a request given up on, whole, is dropped.

  ───────────────────────────────────────────────────────────────
  ▓ FINAL WORDS
  One link. Three planes. The colon is a separator again, and only that.
