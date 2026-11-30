// monolink's conformance table (format 2) against the TypeScript binding, which is core.wasm:
// every section, every case. The table is the contract; add a case before changing a codec.
import { describe, expect, it } from 'vitest'
import { MonolinkError, type Message } from '../src/core'
import { loadCore, table } from './load'

const core = loadCore()

const code = (f: () => unknown): string => {
  try {
    f()
  } catch (e) {
    if (e instanceof MonolinkError) return e.code
    throw e
  }
  return 'OK'
}

describe('format', () => {
  it('is format 2, and the limits are the core\'s', () => {
    expect(table.format).toBe(2)
    const l = table.limits
    expect(core.limits).toMatchObject({
      maxFrame: l.max_frame, maxFrameLeaf: l.max_frame_leaf, maxArgs: l.max_args, maxAddress: l.max_address,
      maxNode: l.max_node, maxId: l.max_id, maxVerb: l.max_verb, maxNoun: l.max_noun, maxMore: l.max_more,
      minFrameDeclared: l.min_frame_declared,
    })
    expect(l.max_field).toBeUndefined()
  })
})

describe('escape', () => {
  it.each(table.escape as { text: string; wire: string }[])('$wire', ({ text, wire }) => {
    expect(core.escape(text)).toBe(wire)
    expect(core.unescape(wire)).toBe(text)
    expect(core.escapedLength(text)).toBe(new TextEncoder().encode(wire).length)
  })
  it.each(table.unescape_errors as { wire: string }[])('refuses $wire', ({ wire }) => {
    expect(code(() => core.unescape(wire))).toBe('E_ESCAPE')
  })
  it.each(table.unescape_lenient as { wire: string; text: string }[])('reads $wire', ({ wire, text }) => {
    expect(core.unescape(wire)).toBe(text)
  })
})

describe('record', () => {
  it.each(table.record as { parts: string[]; joined: string; wire: string }[])('$joined', ({ parts, joined, wire }) => {
    expect(core.record(parts)).toBe(joined)
    expect(core.escape(joined)).toBe(wire)
    expect(core.splitRecord(joined)).toEqual(parts)
  })
  it.each(table.record_errors as { joined: string }[])('refuses $joined', ({ joined }) => {
    expect(code(() => core.splitRecord(joined))).toBe('E_ESCAPE')
  })
})

describe('address', () => {
  it.each(table.address as { addr: string; ok: boolean; bubble?: string; node?: string; actor?: string }[])('$addr', (c) => {
    const a = core.parseAddress(c.addr)
    if (!c.ok) return expect(a).toBeNull()
    expect(a).toEqual({ bubble: c.bubble, node: c.node, actor: c.actor })
  })
})

interface FrameCase {
  name: string
  wire?: string
  head?: string
  fill?: string
  n?: number
  tail?: string
  ok?: boolean
  error?: string
  max_frame?: number
  line?: boolean
  id?: string
  from?: string
  to?: string
  verb?: string
  noun?: string
  args?: string[]
  arg_lens?: number[]
  lenient?: boolean
  version?: number
}

const wireOf = (c: FrameCase) => c.wire ?? c.head! + c.fill!.repeat(c.n ?? 0) + (c.tail ?? '')

function checkParse(c: FrameCase) {
  const wire = wireOf(c)
  const opt = { maxFrame: c.max_frame ?? 0, line: c.line ?? false }
  if (c.ok === false) {
    const got = code(() => core.parse(wire, opt))
    expect(got).not.toBe('OK')
    if (c.error) expect(got).toBe(c.error)
    return
  }
  const m = core.parse(wire, opt)
  for (const k of ['id', 'from', 'to', 'verb', 'noun'] as const) if (c[k] !== undefined) expect(m[k]).toBe(c[k])
  if (c.args) expect(m.args).toEqual(c.args)
  if (c.arg_lens) expect(m.args.map((a) => new TextEncoder().encode(a).length)).toEqual(c.arg_lens)
  if (!c.lenient && c.args) expect(core.build(m, opt)).toBe(wire) // the same message builds back to the same wire
}

describe('parse', () => {
  it.each(table.parse as FrameCase[])('$name', checkParse)
  it.each(table.parse_lenient as FrameCase[])('lenient: $name', checkParse)
  it.each(table.parse_gen as FrameCase[])('gen: $name', checkParse)
})

type BytesCase = { name: string; wire_hex: string; ok: boolean; error?: string; line?: boolean }
const hexBytes = (h: string) => new Uint8Array((h.match(/../g) ?? []).map((x) => parseInt(x, 16)))

describe('parse bytes', () => {
  it.each(table.parse_bytes as BytesCase[])('$name', (c) => {
    const got = code(() => core.parse(hexBytes(c.wire_hex), { line: c.line ?? false }))
    if (c.ok) expect(got).toBe('OK')
    else {
      expect(got).not.toBe('OK')
      if (c.error) expect(got).toBe(c.error)
    }
  })
})

describe('encode', () => {
  it.each(table.encode as FrameCase[])('$name', (c) => {
    if (c.version !== undefined && c.version !== 2) return expect(c.ok).toBe(false) // v1 has no builder
    const m: Message = { id: c.id!, from: c.from!, to: c.to!, verb: c.verb!, noun: c.noun!, args: c.args ?? [] }
    if (c.ok === false) {
      const got = code(() => core.build(m, { maxFrame: c.max_frame ?? 0 }))
      expect(got).not.toBe('OK')
      if (c.error) expect(got).toBe(c.error)
    } else expect(core.build(m, { maxFrame: c.max_frame ?? 0 })).toBe(c.wire)
  })
  it.each(table.encode_gen as { name: string; id: string; from: string; to: string; verb: string; noun: string; args_gen: { fill: string; n: number }[]; ok?: boolean; error?: string; max_frame?: number; wire_len?: number }[])(
    'gen: $name',
    (c) => {
      const m: Message = { id: c.id, from: c.from, to: c.to, verb: c.verb, noun: c.noun, args: c.args_gen.map((g) => g.fill.repeat(g.n)) }
      if (c.ok === false) {
        const got = code(() => core.build(m, { maxFrame: c.max_frame ?? 0 }))
        expect(got).not.toBe('OK')
        if (c.error) expect(got).toBe(c.error)
      } else expect(new TextEncoder().encode(core.build(m, { maxFrame: c.max_frame ?? 0 })).length).toBe(c.wire_len)
    },
  )
})

describe('stream', () => {
  it.each(table.stream as { name: string; frames: string[]; outcomes: string[] }[])('$name', (c) => {
    const s = core.stream()
    const got = c.frames.map((f) => {
      const ev = s.feed(f)
      switch (ev.kind) {
        case 'single': return 'SINGLE'
        case 'part': return `PART:${ev.seq}`
        case 'end': return `END:${ev.count}`
        case 'error': return 'ERROR'
        default: return `VIOLATION:${ev.violation}`
      }
    })
    s.close()
    expect(got).toEqual(c.outcomes)
  })
})

describe('values', () => {
  it.each(table.values as { kind: string; params: string; value: string; ok: boolean; canon?: string; params_ok?: boolean }[])('$kind $params $value', (c) => {
    if (c.params_ok === false) return expect(code(() => core.checkValue(c.kind, c.params, c.value))).toBe('E_PARAMS')
    if (!c.ok) return expect(code(() => core.checkValue(c.kind, c.params, c.value))).toBe('E_TYPE')
    const got = core.checkValue(c.kind, c.params, c.value)
    expect(got).toBe(c.canon)
    expect(core.checkValue(c.kind, c.params, got)).toBe(got) // canonical forms are fixed points
  })
})

describe('reg', () => {
  it.each(table.reg as Record<string, any>[])('$name', (c) => {
    if (!c.ok) {
      const got = code(() => core.parseReg(c.wire))
      expect(got).not.toBe('OK')
      expect(got).toBe(c.error) // the core's wire names: ARGC, ARG, NOUN, VERB
      return
    }
    const r = core.parseReg(c.wire)
    if ('class' in c) expect(r.class).toBe(c.class)
    if ('max_frame' in c) expect(r.maxFrame).toBe(c.max_frame)
    if ('product' in c) expect(r.product).toBe(c.product)
    if ('version' in c) expect(r.version).toBe(c.version)
    if ('reg_name' in c) expect(r.name).toBe(c.reg_name)
    if ('desc' in c) expect(r.desc).toBe(c.desc)
    if ('type' in c) expect(r.type.kind).toBe(c.type)
    if ('writable' in c) expect(r.writable).toBe(c.writable)
    if ('confirm' in c) expect(r.confirm).toBe(c.confirm)
    if ('int_min' in c) expect(r.type.min).toBe(BigInt(c.int_min))
    if ('int_max' in c) expect(r.type.max).toBe(BigInt(c.int_max))
  })
})
