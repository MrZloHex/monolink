// The monolink wire in TypeScript: nothing but a binding to core.wasm, the
// same C that the Go packages and the boards run (../c). There is no second
// codec here: every rule - escapes, addresses, limits, types, REG, streams,
// the request table - is the core's, and this file passes strings in, reads
// results out, and turns a failure into a thrown MonolinkError.
//
// Memory: the module owns one fixed linear memory (never grown) and a bump
// arena inside it (c/wasm/ml_wasm.c). Every call copies its inputs into the
// arena, calls, copies the results out and empties the arena, so nothing is
// held between calls except the request table and the stream pool, which the
// module keeps itself.

/** What a wasm trap, a bad length or a refusal of the core becomes. */
export class MonolinkError extends Error {
  /** The core's status name: "E_ESCAPE", "ARGC", "E_TOO_LONG"... */
  readonly code: string
  /** The core's status value (positive). */
  readonly status: number
  constructor(code: string, status: number, what?: string) {
    super(`monolink: ${what ?? code}`)
    this.name = 'MonolinkError'
    this.code = code
    this.status = status
  }
}

export interface Limits {
  maxFrame: number
  maxFrameLeaf: number
  maxArgs: number
  maxAddress: number
  maxNode: number
  maxId: number
  maxVerb: number
  maxNoun: number
  maxMore: number
  minFrameDeclared: number
  window: number
}

/** One frame, decoded: a colon a person typed is a colon here. */
export interface Message {
  id: string
  from: string
  to: string
  verb: string
  noun: string
  args: string[]
}

export interface Address {
  bubble: string // lower case, empty for this bubble
  node: string // upper case
  actor: string // lower case, empty when the node acts for itself
}

export interface ParseOptions {
  /** The limit in force: 0 or absent is 4096, 512 for a leaf, or a node's declared limit. */
  maxFrame?: number
  /** The transport is line framed: CR, LF and NUL are refused. */
  line?: boolean
}

export type Kind = 'none' | 'bool' | 'int' | 'str' | 'enum' | 'time' | 'dur' | 'blob'
const kinds: Kind[] = ['none', 'bool', 'int', 'str', 'enum', 'time', 'dur', 'blob']

/** A parsed REG frame (SPEC section 20). */
export interface Reg {
  reg: 'NODE' | 'PROP' | 'ACT'
  /** NODE */
  class: number
  maxFrame: number
  product: string
  version: string
  /** PROP, ACT */
  name: string
  desc: string
  writable: boolean
  confirm: boolean
  type: { kind: Kind; maxLen: number; min: bigint; max: bigint; values: string[] }
}

interface Exports {
  memory: WebAssembly.Memory
  mlw_reset(): void
  mlw_alloc(n: number): number
  mlw_arena_free(): number
  mlw_res(): number
  mlw_version(): number
  mlw_limit(i: number): number
  mlw_status_name(s: number): number
  mlw_wire_code(s: number): number
  mlw_code_noun(s: number): number
  mlw_code_known(p: number, n: number): number
  mlw_escape_len(s: number, n: number): number
  mlw_record_escape_len(s: number, n: number): number
  mlw_escape(s: number, n: number, d: number, cap: number): number
  mlw_unescape(s: number, n: number, d: number, cap: number): number
  mlw_record_escape(s: number, n: number, d: number, cap: number): number
  mlw_record_unescape(s: number, n: number, d: number, cap: number): number
  mlw_record_split(s: number, n: number, spans: number, cap: number): number
  mlw_record_join(d: number, cap: number, strs: number, n: number): number
  mlw_address_parse(s: number, n: number): number
  mlw_address_is_all(s: number, n: number): number
  mlw_valid_id(s: number, n: number): number
  mlw_valid_verb(s: number, n: number): number
  mlw_valid_noun(s: number, n: number): number
  mlw_parse(buf: number, len: number, max: number, flags: number): number
  mlw_build(...a: number[]): number
  mlw_value(...a: number[]): number
  mlw_reg_parse(buf: number, len: number, scratch: number, cap: number): number
  mlw_stream_new(): number
  mlw_stream_free(h: number): void
  mlw_stream_feed(h: number, buf: number, len: number, max: number): number
  mlw_tab_init(self: number, n: number, cap: number, late: number, linger: number): number
  mlw_tab_new_id(lo: number, hi: number, out: number): number
  mlw_tab_open(id: number, idn: number, to: number, ton: number, tag: number, now: number, timeout: number): number
  mlw_tab_retry(id: number, idn: number, now: number, timeout: number): number
  mlw_tab_cancel(id: number, idn: number, now: number): number
  mlw_tab_feed(buf: number, len: number, max: number, now: number): number
  mlw_tab_expire(now: number): number
  mlw_expired(): number
  mlw_expired_stride(): number
  mlw_expired_off_id(): number
  mlw_expired_off_id_len(): number
  mlw_tab_next_deadline(): number
  mlw_tab_counts(): number
}

// offsets in the module's result array (c/wasm/ml_wasm.c)
const R = { id: 0, argc: 10, len: 11, args: 12, verb: 44, kind: 48, event: 49, viol: 50, seq: 51, slot: 52, tag: 53, state: 54, pending: 56, markers: 57, evicted: 58, voided: 59 }

const enc = new TextEncoder()
const dec = new TextDecoder('utf-8', { fatal: true })
const lone = /[\uD800-\uDFFF]/

/** UTF-8 of s. A lone surrogate has no UTF-8: it is refused, never replaced. */
export function utf8(s: string): Uint8Array {
  if (lone.test(s)) {
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i)
      if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
        const d = s.charCodeAt(i + 1)
        if (d >= 0xdc00 && d <= 0xdfff) {
          i++
          continue
        }
      }
      if (c >= 0xd800 && c <= 0xdfff) throw new MonolinkError('E_UTF8', 0, 'text with a lone surrogate has no UTF-8')
    }
  }
  return enc.encode(s)
}

function text(b: Uint8Array): string {
  try {
    return dec.decode(b)
  } catch {
    throw new MonolinkError('E_UTF8', 0, 'the bytes are not UTF-8')
  }
}

const CHUNK = 1 << 16 // the most escaped in one call; escape is per byte, so cuts are free

const SOURCE_HINT = 'a wasm module (core.wasm)'

export class Monolink {
  readonly limits: Limits
  private x: Exports
  private mem: Uint8Array
  private resBase: number
  private busy = false
  private tableTaken = false

  private constructor(
    private readonly module: WebAssembly.Module,
    instance: WebAssembly.Instance,
  ) {
    this.x = instance.exports as unknown as Exports
    if (!this.x.memory || typeof this.x.mlw_version !== 'function') throw new MonolinkError('E_MODULE', 0, `not ${SOURCE_HINT}`)
    this.mem = new Uint8Array(this.x.memory.buffer)
    this.resBase = this.x.mlw_res()
    const v = this.x.mlw_version()
    if (v >> 16 !== 1) throw new MonolinkError('E_MODULE', 0, `core.wasm is version ${v >> 16}.${(v >> 8) & 255}, not 1.x`)
    const l = (i: number) => this.x.mlw_limit(i)
    this.limits = {
      maxFrame: l(0), maxFrameLeaf: l(1), maxArgs: l(2), maxAddress: l(3), maxNode: l(4), maxId: l(5),
      maxVerb: l(6), maxNoun: l(7), maxMore: l(8), minFrameDeclared: l(9), window: l(10),
    }
  }

  /** Compile and start core.wasm (the browser's way: asynchronous). */
  static async load(bytes: BufferSource | WebAssembly.Module): Promise<Monolink> {
    const module = bytes instanceof WebAssembly.Module ? bytes : await WebAssembly.compile(bytes)
    return new Monolink(module, await WebAssembly.instantiate(module, {}))
  }

  /** The same, synchronously: for Node and tests. A browser's main thread refuses this for a module this size. */
  static loadSync(bytes: BufferSource | WebAssembly.Module): Monolink {
    const module = bytes instanceof WebAssembly.Module ? bytes : new WebAssembly.Module(bytes)
    return new Monolink(module, new WebAssembly.Instance(module, {}))
  }

  /** Another instance of the same module: its own memory, arena and request table. */
  fork(): Monolink {
    return new Monolink(this.module, new WebAssembly.Instance(this.module, {}))
  }

  // ─── memory ────────────────────────────────────────────────────────

  private view(): Uint8Array {
    if (this.mem.buffer !== this.x.memory.buffer) this.mem = new Uint8Array(this.x.memory.buffer)
    return this.mem
  }

  /** Run fn with an empty arena, and leave it empty. Calls do not nest. */
  private scoped<T>(fn: () => T): T {
    if (this.busy) throw new MonolinkError('E_REENTRY', 0, 'the core is in use')
    this.busy = true
    this.x.mlw_reset()
    try {
      return fn()
    } catch (e) {
      if (e instanceof MonolinkError) throw e
      // a wasm trap or anything unforeseen is never let out as itself
      throw new MonolinkError('E_TRAP', 0, 'the core failed: ' + (e instanceof Error ? e.message : String(e)))
    } finally {
      this.x.mlw_reset()
      this.busy = false
    }
  }

  private alloc(n: number): number {
    const p = this.x.mlw_alloc(n)
    if (p === 0) throw new MonolinkError('E_SPACE', 0, 'too large for the core')
    return p
  }

  private put(b: Uint8Array): number {
    const p = this.alloc(b.length)
    this.view().set(b, p)
    return p
  }

  private take(p: number, n: number): Uint8Array {
    if (n < 0 || p < 0 || p + n > this.view().length) throw new MonolinkError('E_RANGE', 0, 'a result outside memory')
    return this.view().slice(p, p + n)
  }

  private res(i: number): number {
    return new DataView(this.x.memory.buffer).getUint32(this.resBase + 4 * i, true)
  }

  private cstr(p: number): string {
    if (p === 0) return ''
    const m = this.view()
    let e = p
    while (e < m.length && m[e] !== 0 && e - p < 64) e++
    return text(m.subarray(p, e))
  }

  /** The core's name for a status ("E_ESCAPE"). */
  statusName(status: number): string {
    return this.cstr(this.x.mlw_status_name(status))
  }

  /** The wire ERR code to answer with for a status: "ARG", ... or "" when none is owed. */
  wireCode(status: number): string {
    const w = this.x.mlw_wire_code(status)
    return w === 0 ? '' : this.cstr(this.x.mlw_code_noun(w))
  }

  private fail(r: number): never {
    const s = -r
    throw new MonolinkError(this.statusName(s), s)
  }

  /** r of a call that returns a length or a negative status. */
  private ok(r: number): number {
    if (r < 0) this.fail(r)
    return r
  }

  // ─── escaping ──────────────────────────────────────────────────────

  private mapBytes(src: Uint8Array, call: (s: number, n: number, d: number, cap: number) => number, factor: number, cut: (b: Uint8Array, at: number) => number): Uint8Array {
    if (src.length <= CHUNK) return this.scoped(() => {
      const s = this.put(src)
      const cap = src.length * factor
      const d = this.alloc(cap)
      return this.take(d, this.ok(call(s, src.length, d, cap)))
    })
    const out: Uint8Array[] = []
    for (let at = 0; at < src.length; ) {
      const end = cut(src, Math.min(src.length, at + CHUNK))
      out.push(this.mapBytes(src.subarray(at, end), call, factor, cut))
      at = end
    }
    return concat(out)
  }

  /** Field-escape bytes: "%" and ":" . */
  escapeBytes(src: Uint8Array): Uint8Array {
    return this.mapBytes(src, (s, n, d, c) => this.x.mlw_escape(s, n, d, c), 3, (_, at) => at)
  }
  /** Read a field-escaped argument; a "%" that is not %25 or %3A (either case) is E_ESCAPE. */
  unescapeBytes(src: Uint8Array): Uint8Array {
    return this.mapBytes(src, (s, n, d, c) => this.x.mlw_unescape(s, n, d, c), 1, cutEscape)
  }
  recordEscapeBytes(src: Uint8Array): Uint8Array {
    return this.mapBytes(src, (s, n, d, c) => this.x.mlw_record_escape(s, n, d, c), 3, (_, at) => at)
  }
  recordUnescapeBytes(src: Uint8Array): Uint8Array {
    return this.mapBytes(src, (s, n, d, c) => this.x.mlw_record_unescape(s, n, d, c), 1, cutEscape)
  }

  escape(s: string): string {
    return text(this.escapeBytes(utf8(s)))
  }
  unescape(s: string): string {
    return text(this.unescapeBytes(utf8(s)))
  }

  /** Bytes of s once field-escaped: what a frame's limit counts. */
  escapedLength(s: string): number {
    const b = utf8(s)
    let total = 0
    for (let at = 0; at < b.length; at += CHUNK) {
      total += this.scoped(() => this.x.mlw_escape_len(this.put(b.subarray(at, at + CHUNK)), Math.min(CHUNK, b.length - at)))
    }
    return total
  }

  /** Parts joined into one structured argument (a record): "%" and "|" escaped inside each. */
  record(parts: string[]): string {
    const bs = parts.map(utf8)
    return text(
      this.scoped(() => {
        const strs = this.alloc(8 * Math.max(1, bs.length))
        const dv = new DataView(this.x.memory.buffer)
        let cap = 1
        bs.forEach((b, i) => {
          dv.setUint32(strs + 8 * i, this.put(b), true)
          dv.setUint32(strs + 8 * i + 4, b.length, true)
          cap += b.length * 3 + 1
        })
        const d = this.alloc(cap)
        return this.take(d, this.ok(this.x.mlw_record_join(d, cap, strs, bs.length)))
      }),
    )
  }

  /** The parts of a decoded record argument; a record escape the core does not know is E_ESCAPE. */
  splitRecord(joined: string): string[] {
    const b = utf8(joined)
    let bars = 0
    for (const c of b) if (c === 0x7c) bars++
    return this.scoped(() => {
      const s = this.put(b)
      const cap = bars + 1
      const spans = this.alloc(8 * cap)
      const n = this.ok(this.x.mlw_record_split(s, b.length, spans, cap))
      const out: string[] = []
      for (let i = 0; i < n; i++) {
        const dv = new DataView(this.x.memory.buffer)
        const off = dv.getUint32(spans + 8 * i, true)
        const len = dv.getUint32(spans + 8 * i + 4, true)
        const d = this.alloc(len)
        out.push(text(this.take(d, this.ok(this.x.mlw_record_unescape(s + off, len, d, len)))))
      }
      return out
    })
  }

  // ─── addresses and the header grammar ──────────────────────────────

  /** Validate and split an address, or null when it is outside the grammar. */
  parseAddress(addr: string): Address | null {
    let b: Uint8Array
    try {
      b = utf8(addr)
    } catch {
      return null
    }
    return this.scoped(() => {
      const r = this.x.mlw_address_parse(this.put(b), b.length)
      if (r === 0) {
        const f = (i: number) => text(b.subarray(this.res(i), this.res(i) + this.res(i + 1)))
        return { bubble: f(0), node: f(2), actor: f(4) }
      }
      if (this.statusName(-r) === 'E_ADDRESS') return null
      this.fail(r)
    })
  }

  private flag(fn: (p: number, n: number) => number, s: string): boolean {
    let b: Uint8Array
    try {
      b = utf8(s)
    } catch {
      return false
    }
    return this.scoped(() => fn(this.put(b), b.length) === 1)
  }
  isAll(addr: string): boolean { return this.flag((p, n) => this.x.mlw_address_is_all(p, n), addr) }
  validId(s: string): boolean { return this.flag((p, n) => this.x.mlw_valid_id(p, n), s) }
  validVerb(s: string): boolean { return this.flag((p, n) => this.x.mlw_valid_verb(p, n), s) }
  validNoun(s: string): boolean { return this.flag((p, n) => this.x.mlw_valid_noun(p, n), s) }
  /** True when noun is one of the closed ERR set (SPEC section 13). */
  knownCode(noun: string): boolean { return this.flag((p, n) => this.x.mlw_code_known(p, n), noun) }

  // ─── frames ────────────────────────────────────────────────────────

  private frameOf(buf: number, wire: Uint8Array): Message {
    const r = (i: number) => this.res(i)
    const span = (i: number) => wire.subarray(r(i), r(i) + r(i + 1))
    const argc = r(R.argc)
    const args: string[] = []
    for (let i = 0; i < argc; i++) {
      const off = r(R.args + 2 * i)
      const len = r(R.args + 2 * i + 1)
      const d = this.alloc(len)
      args.push(text(this.take(d, this.ok(this.x.mlw_unescape(buf + off, len, d, len)))))
    }
    return { id: text(span(R.id)), from: text(span(R.id + 2)), to: text(span(R.id + 4)), verb: text(span(R.id + 6)), noun: text(span(R.id + 8)), args }
  }

  /**
   * Parse and validate one frame (a WebSocket message, bytes as sent: nothing is trimmed). Throws a
   * MonolinkError carrying the core's status: E_VERSION for anything that is not "2:...", E_TOO_LONG,
   * E_ESCAPE, ...
   */
  parse(wire: string | Uint8Array, opt: ParseOptions = {}): Message {
    const b = typeof wire === 'string' ? utf8(wire) : wire
    return this.scoped(() => {
      const buf = this.put(b)
      this.ok(this.x.mlw_parse(buf, b.length, opt.maxFrame ?? 0, opt.line ? 1 : 0))
      return this.frameOf(buf, b)
    })
  }

  /** The number of bytes of the frame m would be, or a thrown refusal. */
  build(m: Message, opt: ParseOptions = {}): string {
    return text(this.buildBytes(m, opt))
  }

  buildBytes(m: Message, opt: ParseOptions = {}): Uint8Array {
    const hdr = [m.id, m.from, m.to, m.verb, m.noun].map(utf8)
    const args = m.args.map(utf8)
    return this.scoped(() => {
      const ps = hdr.map((b) => this.put(b))
      const strs = this.alloc(8 * Math.max(1, args.length))
      const dv = new DataView(this.x.memory.buffer)
      args.forEach((b, i) => {
        dv.setUint32(strs + 8 * i, this.put(b), true)
        dv.setUint32(strs + 8 * i + 4, b.length, true)
      })
      const cap = this.limits.maxFrame + 64 // the limit is the core's: over it is E_TOO_LONG, never E_SPACE
      const d = this.alloc(cap)
      const n = this.ok(
        this.x.mlw_build(d, cap, opt.maxFrame ?? 0, opt.line ? 1 : 0, ps[0], hdr[0].length, ps[1], hdr[1].length, ps[2], hdr[2].length, ps[3], hdr[3].length, ps[4], hdr[4].length, strs, args.length),
      )
      return this.take(d, n)
    })
  }

  // ─── types and REG ─────────────────────────────────────────────────

  /**
   * Check a decoded value against a type (kind and its params as REG writes them) and give its
   * canonical form: "on" is "ON", "007" is "7". E_TYPE when it does not fit, E_PARAMS when the
   * type itself is not one.
   */
  checkValue(kind: string, params: string, value: string): string {
    const k = utf8(kind), p = utf8(params), v = utf8(value)
    return text(
      this.scoped(() => {
        const cap = v.length + 32
        const d = this.alloc(cap)
        return this.take(d, this.ok(this.x.mlw_value(this.put(k), k.length, this.put(p), p.length, this.put(v), v.length, d, cap)))
      }),
    )
  }

  /** Validate a REG frame (SPEC section 20). The failure's `code` is the core's status; `wire` of it is ARGC, ARG, NOUN, VERB. */
  parseReg(wire: string | Uint8Array): Reg {
    const b = typeof wire === 'string' ? utf8(wire) : wire
    return this.scoped(() => {
      const buf = this.put(b)
      const cap = b.length + 16
      const sc = this.alloc(cap)
      this.ok(this.x.mlw_reg_parse(buf, b.length, sc, cap))
      const r = (i: number) => this.res(i)
      const s = (i: number) => text(this.take(sc + r(i), r(i + 1)))
      const big = (lo: number, hi: number) => BigInt.asIntN(64, (BigInt(r(hi)) << 32n) | BigInt(r(lo)))
      const values = r(20) > 0 ? this.splitRecord(s(19)) : []
      return {
        reg: (['', 'NODE', 'PROP', 'ACT'] as const)[r(0)] as Reg['reg'],
        class: r(1), maxFrame: r(2), writable: r(3) === 1, confirm: r(4) === 1,
        product: s(5), version: s(7), name: s(9), desc: s(11),
        type: { kind: kinds[r(13)] ?? 'none', maxLen: r(14), min: big(15, 16), max: big(17, 18), values },
      }
    })
  }

  // ─── streams and the request table ─────────────────────────────────

  /** Reassembly of ONE streamed reply: feed it the frames of an id in order. */
  stream(opt: { maxFrame?: number } = {}): StreamAssembler {
    return new StreamAssembler(this, opt.maxFrame ?? 0)
  }

  /** The request table of this instance (one each: fork() for another). */
  table(opt: TableOptions): RequestTable {
    if (this.tableTaken) throw new MonolinkError('E_DUP', 0, 'this instance has a request table already')
    this.tableTaken = true
    return new RequestTable(this, opt)
  }

  /** @internal for StreamAssembler and RequestTable */
  internals() {
    return {
      x: this.x,
      scoped: <T>(fn: () => T) => this.scoped(fn),
      put: (b: Uint8Array) => this.put(b),
      ok: (r: number) => this.ok(r),
      res: (i: number) => this.res(i),
      frameOf: (buf: number, wire: Uint8Array) => this.frameOf(buf, wire),
      take: (p: number, n: number) => this.take(p, n),
      alloc: (n: number) => this.alloc(n),
      fail: (r: number) => this.fail(r),
      statusName: (s: number) => this.statusName(s),
      view: () => this.view(),
    }
  }
}

function concat(parts: Uint8Array[]): Uint8Array {
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0))
  let at = 0
  for (const p of parts) {
    out.set(p, at)
    at += p.length
  }
  return out
}

/** Where to cut src near `at` so that no "%xx" is split. */
function cutEscape(src: Uint8Array, at: number): number {
  for (let k = 1; k <= 2 && at - k >= 0; k++) if (src[at - k] === 0x25) return at - k
  return at
}

// ─── stream reassembly ───────────────────────────────────────────────

const violations = ['NONE', 'BAD_SEQ', 'SEQ_ZERO', 'SEQ_CAP', 'GAP', 'DUPLICATE', 'NOUN_CHANGED', 'COUNT_MISMATCH', 'BAD_END', 'END_FIRST', 'AFTER_END', 'MIXED', 'NOT_A_REPLY']

export type StreamEvent =
  | { kind: 'single'; message: Message }
  | { kind: 'part'; seq: number; message: Message }
  | { kind: 'end'; count: number; /** the whole answer: verb OK, the args of every part in order */ message: Message }
  | { kind: 'error'; message: Message }
  | { kind: 'violation'; violation: string }

const registry = new FinalizationRegistry<() => void>((free) => free())

export class StreamAssembler {
  private h: number
  private parts: string[] = []
  private first: Message | null = null
  private n = 0

  /** @internal */
  constructor(
    private readonly core: Monolink,
    private readonly maxFrame: number,
  ) {
    const i = core.internals()
    this.h = i.x.mlw_stream_new()
    if (this.h === 0) throw new MonolinkError('E_FULL', 0, 'too many streams open')
    const h = this.h
    const x = i.x
    registry.register(this, () => x.mlw_stream_free(h), this)
  }

  /**
   * Feed the next frame of the reply (already matched to its request). A frame that does not parse
   * throws and leaves the stream as it was; a rule broken is a 'violation' event, and the stream
   * stays void.
   */
  feed(wire: string | Uint8Array): StreamEvent {
    if (this.h === 0) throw new MonolinkError('E_NOTFOUND', 0, 'the stream is closed')
    const i = this.core.internals()
    const b = typeof wire === 'string' ? utf8(wire) : wire
    return i.scoped(() => {
      const buf = i.put(b)
      i.ok(i.x.mlw_stream_feed(this.h, buf, b.length, this.maxFrame))
      const ev = i.res(R.kind)
      const m = i.frameOf(buf, b)
      switch (ev) {
        case 1:
          return { kind: 'single', message: m }
        case 2: {
          const seq = i.res(R.seq)
          this.first ??= m
          this.parts.push(...m.args.slice(1))
          this.n = seq
          return { kind: 'part', seq, message: { ...m, args: m.args.slice(1) } }
        }
        case 3: {
          const f = this.first ?? m
          return { kind: 'end', count: i.res(R.seq), message: { id: f.id, from: f.from, to: f.to, verb: 'OK', noun: f.noun, args: this.parts.slice() } }
        }
        case 4:
          return { kind: 'error', message: m }
        default:
          return { kind: 'violation', violation: violations[i.res(R.viol)] ?? '?' }
      }
    })
  }

  /** MORE frames accepted so far. */
  get seen(): number {
    return this.n
  }

  close(): void {
    if (this.h !== 0) {
      this.core.internals().x.mlw_stream_free(this.h)
      this.h = 0
      registry.unregister(this)
    }
  }
}

// ─── the request table ───────────────────────────────────────────────

export interface TableOptions {
  /** This node (no actor): a frame to another node is not ours. "" checks nothing. */
  self: string
  /** Requests in flight at most (default 16). */
  window?: number
  /** Markers kept beyond the window to drop late frames (default 512). */
  memory?: number
  /** How long a given-up request's frames are swallowed (default 5 min). */
  lateMs?: number
  /** How long an answered one's (default 30 s). */
  lingerMs?: number
}

export type MatchKind = 'none' | 'stray' | 'suppress' | 'progress' | 'done' | 'void'
const matchKinds: MatchKind[] = ['none', 'stray', 'suppress', 'progress', 'done', 'void']
const events = ['violation', 'single', 'part', 'end', 'error'] as const

export interface Match {
  kind: MatchKind
  /** For progress and done: what the frame was. */
  event?: (typeof events)[number]
  /** For void: the rule broken. */
  violation?: string
  /** Part number (progress) or count (end). */
  seq: number
  /** The caller's tag from open (progress, done, void). */
  tag: number
  /** The frame, decoded. */
  message: Message
}

export class RequestTable {
  private x: Exports
  readonly window: number
  private ent: () => Uint8Array

  private readonly init: () => void

  /** @internal */
  constructor(
    private readonly core: Monolink,
    opt: TableOptions,
  ) {
    const i = core.internals()
    this.x = i.x
    this.window = opt.window ?? core.limits.window
    const cap = this.window + (opt.memory ?? 512)
    const self = utf8(opt.self)
    this.init = () => i.scoped(() => i.ok(this.x.mlw_tab_init(i.put(self), self.length, cap, opt.lateMs ?? 0, opt.lingerMs ?? 0)))
    this.init()
    this.ent = () => crypto.getRandomValues(new Uint8Array(8))
  }

  /** Forget every request and marker: a connection that closed answers nothing more. */
  reset(): void {
    this.init()
  }

  /** A fresh id of 8 [0-9a-z], from 64 bits of the platform's entropy, that collides with none pending or remembered. */
  newId(): string {
    const i = this.core.internals()
    const e = new DataView(this.ent().buffer)
    return i.scoped(() => {
      const d = i.alloc(16)
      i.ok(this.x.mlw_tab_new_id(e.getUint32(0, true), e.getUint32(4, true), d))
      return new TextDecoder().decode(i.take(d, 8))
    })
  }

  /** Register a request sent to `to`. Throws E_FULL when the window is full (the caller waits or answers BUSY), E_DUP for an id in use. */
  open(id: string, to: string, tag: number, now: number, timeoutMs: number): number {
    const i = this.core.internals()
    const a = utf8(id), t = utf8(to)
    // the core's table is the window plus the memory of recent ids, and is full only when all of it is pending
    if (i.ok(this.x.mlw_tab_counts()) >= this.window) throw new MonolinkError('E_FULL', 0, 'the request window is full')
    return i.scoped(() => i.ok(this.x.mlw_tab_open(i.put(a), a.length, i.put(t), t.length, tag, now, timeoutMs)))
  }

  /** The same id sent again: re-arms the deadline. */
  retry(id: string, now: number, timeoutMs: number): void {
    const i = this.core.internals()
    const a = utf8(id)
    i.scoped(() => i.ok(this.x.mlw_tab_retry(i.put(a), a.length, now, timeoutMs)))
  }

  /** The asker gives up: what still comes under this id is swallowed. */
  cancel(id: string, now: number): void {
    const i = this.core.internals()
    const a = utf8(id)
    i.scoped(() => i.ok(this.x.mlw_tab_cancel(i.put(a), a.length, now)))
  }

  /** Route one frame. A frame that does not parse throws; it is nobody's. */
  feed(wire: string | Uint8Array, now: number, maxFrame = 0): Match {
    const i = this.core.internals()
    const b = typeof wire === 'string' ? utf8(wire) : wire
    return i.scoped(() => {
      const buf = i.put(b)
      i.ok(this.x.mlw_tab_feed(buf, b.length, maxFrame, now))
      const kind = matchKinds[i.res(R.kind)] ?? 'none'
      const m: Match = { kind, seq: i.res(R.seq), tag: i.res(R.tag), message: i.frameOf(buf, b) }
      if (kind === 'progress' || kind === 'done') m.event = events[i.res(R.event)]
      if (kind === 'void') m.violation = violations[i.res(R.viol)] ?? '?'
      return m
    })
  }

  /** Requests whose deadline has passed (each is now remembered as given up). */
  expire(now: number): { tag: number; id: string }[] {
    const i = this.core.internals()
    const out: { tag: number; id: string }[] = []
    for (;;) {
      const n = i.scoped(() => {
        const n = i.ok(this.x.mlw_tab_expire(now))
        const base = this.x.mlw_expired(), stride = this.x.mlw_expired_stride()
        const dv = new DataView(this.x.memory.buffer)
        for (let k = 0; k < n; k++) {
          const at = base + k * stride
          const len = dv.getUint8(at + this.x.mlw_expired_off_id_len())
          out.push({ tag: dv.getUint32(at, true), id: new TextDecoder().decode(i.take(at + this.x.mlw_expired_off_id(), Math.min(len, 8))) })
        }
        return n
      })
      if (n < 16) return out
    }
  }

  /** When the next pending request times out, in the table's clock, or null when none waits. */
  nextDeadline(): number | null {
    const d = this.x.mlw_tab_next_deadline()
    return d < 0 ? null : d
  }

  counts(): { pending: number; markers: number; evicted: number; voided: number } {
    const i = this.core.internals()
    const pending = i.ok(this.x.mlw_tab_counts())
    return { pending, markers: i.res(R.markers), evicted: i.res(R.evicted), voided: i.res(R.voided) }
  }

  /** @internal for tests: replace the entropy. */
  setEntropy(fn: () => Uint8Array): void {
    this.ent = fn
  }
}
