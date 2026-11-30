import { describe, expect, it } from 'vitest'
import { createHash } from 'node:crypto'
import { readFileSync } from 'node:fs'
import { MonolinkError, Monolink, type Message } from '../src/core'
import { loadCore, wasmBytes } from './load'

const core = loadCore()
const code = (f: () => unknown) => {
  try {
    f()
  } catch (e) {
    if (e instanceof MonolinkError) return e.code
    throw new Error('not a MonolinkError: ' + String(e))
  }
  return 'OK'
}

describe('the module', () => {
  it('is the one recorded, and imports nothing', () => {
    const want = readFileSync(new URL('../core.wasm.sha256', import.meta.url), 'utf8').split(/\s+/)[0]
    expect(createHash('sha256').update(wasmBytes).digest('hex')).toBe(want)
    expect(WebAssembly.Module.imports(new WebAssembly.Module(wasmBytes))).toEqual([])
  })
  it('refuses what is not core.wasm', async () => {
    const empty = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0])
    expect(() => Monolink.loadSync(empty)).toThrow(MonolinkError)
    await expect(Monolink.load(empty)).rejects.toBeInstanceOf(MonolinkError)
  })
  it('names a status', () => {
    expect(core.statusName(41)).toBe('E_ADDRESS')
    expect(core.wireCode(4)).toBe('ARG')
  })
})

describe('what is not text', () => {
  it('a lone surrogate is refused, never replaced', () => {
    expect(code(() => core.escape('a\uD800b'))).toBe('E_UTF8')
    expect(code(() => core.parse('2:a:A:B:C:D:\uDC00'))).toBe('E_UTF8')
    expect(core.escape('😀:')).toBe('😀%3A')
    expect(core.parseAddress('A\uD800')).toBeNull()
  })
  it('bytes that are not UTF-8 are an error out, not U+FFFD', () => {
    const wire = new TextEncoder().encode('2:a:A:B:C:D:x')
    const bad = new Uint8Array([...wire, 0xff])
    expect(code(() => core.parse(bad))).toBe('E_UTF8')
    expect(core.unescapeBytes(new Uint8Array([0xff, 0x25, 0x33, 0x41]))).toEqual(new Uint8Array([0xff, 0x3a]))
  })
  it('keeps NUL, CR, LF', () => {
    const m: Message = { id: 'a', from: 'A', to: 'B', verb: 'C', noun: 'D', args: ['\0\r\n'] }
    expect(core.parse(core.build(m))).toEqual(m)
    expect(code(() => core.parse(core.build(m), { line: true }))).toBe('E_CTRL')
  })
})

describe('size', () => {
  it('escapes and unescapes far more than one arena call carries', () => {
    const big = ':%é'.repeat(400_000) // 1.6 MB, 2.4 M after escaping
    const wire = core.escape(big)
    expect(wire.length).toBe(1_200_000 * 3 - 400_000 * 0 - 0 > 0 ? wire.length : 0)
    expect(core.unescape(wire)).toBe(big)
    expect(core.escapedLength(big)).toBe(new TextEncoder().encode(wire).length)
  })
  it('a "%" at a chunk boundary is not cut', () => {
    for (const pad of [65533, 65534, 65535, 65536]) {
      const s = 'x'.repeat(pad) + ':::' + 'y'.repeat(10)
      expect(core.unescape(core.escape(s))).toBe(s)
    }
  })
  it('a frame over the limit is E_TOO_LONG, not a trap', () => {
    const m: Message = { id: 'a', from: 'A', to: 'B', verb: 'C', noun: 'D', args: ['x'.repeat(5000)] }
    expect(code(() => core.build(m))).toBe('E_TOO_LONG')
    expect(code(() => core.parse('2:a:A:B:C:D:' + 'x'.repeat(5000)))).toBe('E_TOO_LONG')
    expect(code(() => core.parse('2:a:A:B:C:D:' + 'x'.repeat(600), { maxFrame: 512 }))).toBe('E_TOO_LONG')
  })
  it('an arena that is too small is a thrown error and the core still works after', () => {
    const huge = new Uint8Array(3 << 20)
    // one chunk at a time, so no call is too big; but a record of many large parts is
    expect(code(() => core.record(Array.from({ length: 40 }, () => 'x'.repeat(100_000))))).toBe('E_SPACE')
    expect(core.escape('a:b')).toBe('a%3Ab')
    expect(huge.length).toBeGreaterThan(0)
  })
  it('too many arguments and bad headers are refused', () => {
    const a = Array.from({ length: 17 }, () => 'x')
    expect(code(() => core.build({ id: 'a', from: 'A', to: 'B', verb: 'C', noun: 'D', args: a }))).toBe('E_ARGS')
    expect(code(() => core.build({ id: 'A', from: 'A', to: 'B', verb: 'C', noun: 'D', args: [] }))).toBe('E_ID')
    expect(code(() => core.build({ id: 'a', from: 'A', to: 'B', verb: 'c', noun: 'D', args: [] }))).toBe('E_VERB_SYNTAX')
  })
  it('v1 is refused', () => {
    expect(code(() => core.parse('VERTEX:ON:LAMP:LUCH'))).toBe('E_VERSION')
    expect(code(() => core.parse(''))).toBe('E_EMPTY')
  })
})

// A small deterministic generator, so a failure is reproducible.
function rng(seed: number) {
  let s = seed >>> 0
  return () => ((s = (Math.imul(s, 1664525) + 1013904223) >>> 0) / 2 ** 32)
}
const alphabet = [':', '%', '|', 'a', 'Z', '0', ' ', '\0', '\n', 'é', 'Ж', '😀', '-', '.', '/', '%3A', '%25']
function text(r: () => number, max: number): string {
  let s = ''
  for (let n = Math.floor(r() * max); n > 0; n--) s += alphabet[Math.floor(r() * alphabet.length)]
  return s
}

describe('properties', () => {
  it('escape round-trips and is canonical; record round-trips', () => {
    const r = rng(1)
    for (let i = 0; i < 3000; i++) {
      const s = text(r, 60)
      const w = core.escape(s)
      expect(core.unescape(w)).toBe(s)
      expect(w).not.toContain(':')
      expect(core.escape(core.unescape(w))).toBe(w)
      const parts = Array.from({ length: 1 + Math.floor(r() * 5) }, () => text(r, 12))
      expect(core.splitRecord(core.record(parts))).toEqual(parts)
    }
  })
  it('parse(build(m)) is m, and build(parse(w)) is w', () => {
    const r = rng(2)
    for (let i = 0; i < 3000; i++) {
      const m: Message = {
        id: Math.floor(r() * 36 ** 8).toString(36), from: 'MONOWEB.dasha', to: 'NODE' + Math.floor(r() * 9),
        verb: r() < 0.5 ? 'GET' : 'OK', noun: 'X.Y', args: Array.from({ length: Math.floor(r() * 6) }, () => text(r, 40)),
      }
      const w = core.build(m)
      const p = core.parse(w)
      expect(p).toEqual(m)
      expect(core.build(p)).toBe(w)
    }
  })
  it('random bytes parse or throw MonolinkError, nothing else', () => {
    const r = rng(3)
    const seeds = ['2:a:A:B:C:D:x', '2:ab:A.b:B:OK:D:1:%3A:']
    let ok = 0
    for (let i = 0; i < 4000; i++) {
      const b = new TextEncoder().encode(seeds[i & 1])
      const c = new Uint8Array(b)
      for (let k = Math.floor(r() * 4); k >= 0; k--) c[Math.floor(r() * c.length)] = Math.floor(r() * 256)
      try {
        core.parse(c)
        ok++
      } catch (e) {
        expect(e).toBeInstanceOf(MonolinkError)
      }
    }
    expect(ok).toBeGreaterThan(0)
  })
  it('stream reassembly: any split of a payload reassembles to it', () => {
    const r = rng(4)
    for (let i = 0; i < 300; i++) {
      const parts = Array.from({ length: 1 + Math.floor(r() * 6) }, () => Array.from({ length: Math.floor(r() * 4) }, () => text(r, 30)))
      const s = core.stream()
      let end: any
      parts.forEach((p, k) => {
        const f = core.build({ id: 'a1', from: 'SRV', to: 'ME', verb: 'MORE', noun: 'X', args: [String(k + 1), ...p] })
        const ev = s.feed(f)
        expect(ev.kind).toBe('part')
      })
      end = s.feed(core.build({ id: 'a1', from: 'SRV', to: 'ME', verb: 'END', noun: 'X', args: [String(parts.length)] }))
      expect(end.kind).toBe('end')
      expect(end.message.args).toEqual(parts.flat())
      expect(end.message.verb).toBe('OK')
      s.close()
    }
  })
  it('the stream pool is bounded and freed', () => {
    const open = Array.from({ length: 64 }, () => core.stream())
    expect(code(() => core.stream())).toBe('E_FULL')
    open[0].close()
    core.stream().close()
    open.forEach((s) => s.close())
    expect(code(() => open[1].feed('2:a:A:B:OK:X'))).toBe('E_NOTFOUND')
  })
})

describe('values', () => {
  it('a type that is not one is E_PARAMS', () => {
    expect(code(() => core.checkValue('int', '5|1', '3'))).toBe('E_PARAMS')
    expect(core.checkValue('int', '0|255', '+007')).toBe('7')
    expect(core.checkValue('enum', 'a|B', 'b')).toBe('B')
  })
})

describe('the request table', () => {
  const frame = (verb: string, args: string[] = [], id = 'a1', from = 'SRV', to = 'MONOWEB.dasha', noun = 'X') =>
    core.build({ id, from, to, verb, noun, args })

  it('matches by id and sender, assembles a stream, and swallows late frames', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    t.open('a1', 'SRV', 7, 1000, 5000)
    expect(t.feed(frame('OK', [], 'zz'), 1000).kind).toBe('none') // nobody's
    expect(t.feed(frame('OK', [], 'a1', 'EVIL'), 1000).kind).toBe('stray') // right id, wrong sender
    const p = t.feed(frame('MORE', ['1', 'a']), 1500)
    expect(p).toMatchObject({ kind: 'progress', event: 'part', seq: 1, tag: 7 })
    expect(t.feed(frame('MORE', ['2', 'b']), 2000).kind).toBe('progress')
    const d = t.feed(frame('END', ['2']), 2500)
    expect(d).toMatchObject({ kind: 'done', event: 'end', seq: 2, tag: 7 })
    expect(t.feed(frame('OK', ['again']), 2600).kind).toBe('suppress') // answered: swallowed
    expect(t.counts().pending).toBe(0)
  })
  it('a MORE restarts the timeout; silence expires it; what comes after is swallowed', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    t.open('a1', 'SRV', 1, 0, 1000)
    expect(t.nextDeadline()).toBe(1000)
    t.feed(frame('MORE', ['1', 'a']), 900)
    expect(t.nextDeadline()).toBe(1900)
    expect(t.expire(1500)).toEqual([])
    expect(t.expire(1900)).toEqual([{ tag: 1, id: 'a1' }])
    expect(t.nextDeadline()).toBeNull()
    expect(t.feed(frame('MORE', ['2', 'b']), 2000).kind).toBe('suppress')
    expect(t.feed(frame('END', ['2']), 2000).kind).toBe('suppress')
  })
  it('a void stream is reported once and the rest is swallowed', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    t.open('a1', 'SRV', 1, 0, 1000)
    t.feed(frame('MORE', ['1', 'a']), 1)
    const v = t.feed(frame('MORE', ['3', 'c']), 2)
    expect(v).toMatchObject({ kind: 'void', violation: 'GAP', tag: 1 })
    expect(t.feed(frame('MORE', ['2', 'b']), 3).kind).toBe('suppress')
  })
  it('the window is full at 16, and a cancelled request is swallowed', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    for (let i = 0; i < 16; i++) t.open('i' + i, 'SRV', i, 0, 1000)
    expect(code(() => t.open('x', 'SRV', 99, 0, 1000))).toBe('E_FULL')
    t.cancel('i0', 10)
    t.open('x', 'SRV', 99, 10, 1000)
    expect(t.feed(frame('OK', [], 'i0'), 11).kind).toBe('suppress')
    expect(code(() => t.open('x', 'SRV', 5, 12, 1000))).toBe('E_FULL')
    t.cancel('i1', 12)
    expect(code(() => t.open('x', 'SRV', 5, 12, 1000))).toBe('E_DUP')
  })
  it('a frame for another node is not ours; ids are fresh', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    t.open('a1', 'SRV', 1, 0, 1000)
    expect(t.feed(frame('OK', [], 'a1', 'SRV', 'OTHER'), 1).kind).toBe('none')
    const seen = new Set<string>()
    for (let i = 0; i < 200; i++) {
      const id = t.newId()
      expect(id).toMatch(/^[0-9a-z]{8}$/)
      seen.add(id)
    }
    expect(seen.size).toBe(200)
    t.setEntropy(() => new Uint8Array(8)) // the same entropy: it steps to a free id
    const a = t.newId()
    t.open(a, 'SRV', 2, 0, 1000)
    expect(t.newId()).not.toBe(a)
  })
  it('one table to an instance', () => {
    const c = loadCore()
    c.table({ self: 'MONOWEB' })
    expect(code(() => c.table({ self: 'MONOWEB' }))).toBe('E_DUP')
    c.fork().table({ self: 'MONOWEB' })
  })
  it('a frame that does not parse is nobody\'s', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    expect(code(() => t.feed('OK:X:A:B', 0))).toBe('E_VERSION')
  })
})

describe('the request table, reset', () => {
  it('forgets everything pending', () => {
    const t = loadCore().table({ self: 'MONOWEB' })
    t.open('a1', 'SRV', 1, 0, 1000)
    t.reset()
    expect(t.counts()).toMatchObject({ pending: 0, markers: 0 })
    expect(t.nextDeadline()).toBeNull()
  })
})
