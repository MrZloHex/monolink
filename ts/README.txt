monolink/ts — monolink 1.0.0 in TypeScript
==========================================

A binding to core.wasm: the C core (../c) compiled to WebAssembly. There is no
second codec. Escapes, addresses, limits, types, REG, stream reassembly and the
request table are the core's; this is strings in, results out, and a thrown
MonolinkError (.code is the core's status: E_ESCAPE, E_TOO_LONG, E_VERSION, ARGC...).
Nothing that goes wrong in the module - a trap, an exhausted arena, a bad
length - leaves as anything else.

  const core = await Monolink.load(bytes)       // or Monolink.loadSync (Node, tests)
  core.parse(wire, { maxFrame, line })          // Message {id from to verb noun args}; bytes as sent
  core.build(msg, { maxFrame, line })           // refuses, never truncates
  core.escape / unescape / record / splitRecord / escapedLength
  core.parseAddress / validId / validVerb / validNoun / isAll / knownCode
  core.checkValue(kind, params, value)          // canonical form, E_TYPE / E_PARAMS
  core.parseReg(wire)                           // NODE, PROP, ACT
  core.stream().feed(frame)                     // single | part | end (assembled) | error | violation
  core.table({ self, window }) -> RequestTable  // newId open retry cancel feed expire nextDeadline counts reset
  core.fork()                                   // another instance: its own memory and table

Text: UTF-8 both ways. A lone surrogate going in, or bytes that are not UTF-8
coming out, are E_UTF8, never U+FFFD. The request table's window (16) is enforced
here (E_FULL); the core's table also remembers recent ids.

core.wasm — built by `make -C ../c wasm-ts` (clang 22, wasm-ld; see the Makefile):
  clang --target=wasm32 -ffreestanding -fno-stack-protector -nostdlib -std=c11 -O2 -Wall -Wextra -c <core>.c wasm/ml_wasm.c
  wasm-ld --no-entry --gc-sections --stack-first -z stack-size=65536 --strip-all
Zero imports; one fixed memory (1 MiB arena, 1024 request slots, 64 streams),
never grown. Reproducible: two builds give the same bytes. core.wasm.sha256 is
checked by the tests; rebuild after any change to ../c.

Tests: `npm test` (vitest): the whole of ../testdata/conformance.json, the binding's own
cases, and property tests (thousands of random frames). The first run needs
node_modules (npm install, or a link to monoweb's).
