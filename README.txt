███╗   ███╗ ██████╗ ███╗   ██╗ ██████╗ ██╗     ██╗████████╗██╗  ██╗
████╗ ████║██╔═══██╗████╗  ██║██╔═══██╗██║     ██║╚══██╔══╝██║  ██║
██╔████╔██║██║   ██║██╔██╗ ██║██║   ██║██║     ██║   ██║   ███████║
██║╚██╔╝██║██║   ██║██║╚██╗██║██║   ██║██║     ██║   ██║   ██╔══██║
██║ ╚═╝ ██║╚██████╔╝██║ ╚████║╚██████╔╝███████╗██║   ██║   ██║  ██║
╚═╝     ╚═╝ ╚═════╝ ╚═╝  ╚═══╝ ╚═════╝ ╚══════╝╚═╝   ╚═╝   ╚═╝  ╚═╝




  ░▒▓█ _monolink_ █▓▒░
  The protocol of the bubble — control, bulk and stream — as one Go library.

  ───────────────────────────────────────────────────────────────
  ▓ OVERVIEW
  **monolink** is how a node joins a MONOLITH bubble. It is the reference
  implementation of `../monolith/SPEC.txt`: every Go node, panel and service
  uses it, and every other implementation — C in ukaz, TypeScript in monoweb —
  is checked against the same conformance table.

  Three planes, because a bubble holds an ATmega328P and a telephone:

  ▪ **control** — `monolink`. Small, text, legible frames over the concentrator.
  ▪ **bulk**    — `monolink/reservoir`. Objects named by their hash, over HTTPS.
  ▪ **stream**  — `monolink/stream`. Negotiated on the bus, then direct.

  The bus carries meaning, never weight.

  And one for people: `monolink/marshal`, the half of MARSHAL every panel
  shares — how a secret becomes a verifier, the challenge proof, grant
  matching, and SignIn, Enrol, Resume and the rest. A secret never leaves
  the panel it was typed at. SPEC.txt §24.

  ───────────────────────────────────────────────────────────────
  ▓ THE WIRE
  Two dialects run on one bus while the bubble migrates. One character tells
  them apart: v2 begins with a digit, v1 with a letter.

    v1   TO:VERB:NOUN[:ARG...]:FROM                  no escaping
    v2   2:ID:FROM:TO:VERB:NOUN[:ARG...]             escaped, correlated

  v2 escapes "%" and ":" in every field, so a colon a person typed is a colon,
  not a separator. Structured arguments add a second layer for "|". There is no
  sanitising: nothing is ever silently rewritten.

  `testdata/conformance.json` is the contract — 60 cases of escaping, records,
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
    sender in v1 — best effort, which is v1's weakness, not the library's.
  ▪ `Reply` always answers in the dialect it was asked in, so nodes migrate one
    at a time and their correspondents never notice.
  ▪ A panel qualifies itself with the person signed in: `c.SetActor("mzh")`
    sends as `MONOVIEW.mzh`.
  ▪ Replies nobody is waiting for still reach `Handle` and the inbox.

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

  Types — `Bool Int Str Enum Time Dur Blob None` — validate and canonicalise:
  "on" is stored as "ON", "007" as "7". Panels render controls from them.

  A Node handles v2 only. Every v1 message, and every noun it does not own,
  falls through to the client's `"*"` handler — so a service can adopt the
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
    everything it talks to parses v2.
  ▪ In v1, `Send` joins fields exactly as monolink v0.1 did, colons and all.
    **Code relies on this:** monoview sends an alarm's date and time as one
    `"date:time"` argument that v1 splits into two. In v2 that argument stays
    one field, escaped — change the sender before switching its dialect.
  ▪ The v0.1 API is unchanged: `New`, `Handle`, `Send`, `Request.Reply`,
    `Message`, `Parse`, `Encode`, `LoadClientTLS`.

  ───────────────────────────────────────────────────────────────
  ▓ DEVELOPMENT
  Consumers import the published module and carry no `replace` directives, so
  work against them through the workspace — opt in, never implicit:

  ```sh
  export GOWORK=$HOME/Projects/monolith/monolink.work
  go test -race ./...
  ```
  The file is deliberately not called `go.work`: that name is picked up by every
  module beneath it, and the ones it does not list then refuse to build.

  ───────────────────────────────────────────────────────────────
  ▓ FINAL WORDS
  One link. Three planes. The colon is a separator again, and only that.
