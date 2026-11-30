import { readFileSync } from 'node:fs'
import { Monolink } from '../src/core'

export const wasmBytes = readFileSync(new URL('../core.wasm', import.meta.url))
export const loadCore = () => Monolink.loadSync(wasmBytes)
export const table = JSON.parse(readFileSync(new URL('../../testdata/conformance.json', import.meta.url), 'utf8'))
