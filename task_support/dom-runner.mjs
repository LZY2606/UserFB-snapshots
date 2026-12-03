// DOM-backed contract runner. This file is intentionally spawned WITHOUT the task loader
// (see contracts.mjs): the loader transpiles every local .js as ESM, which breaks CommonJS
// packages such as jsdom. Here plain Node ESM/CJS interop is used instead.
//
// Usage: node task_support/dom-runner.mjs <path-to-suite-module>
// The suite module default-exports an async function receiving
// {van, document, window, tick, assert, check, jsdomErrors, asyncErrors}.
import { JSDOM, VirtualConsole } from 'jsdom'
import assert from 'node:assert/strict'
import { pathToFileURL } from 'node:url'

const suitePath = process.argv[2]
if (!suitePath) throw new Error('missing suite module path')

const jsdomErrors = []
const asyncErrors = []
const virtualConsole = new VirtualConsole()
virtualConsole.on('jsdomError', e => jsdomErrors.push(e))
process.on('unhandledRejection', e => asyncErrors.push(e))

const dom = new JSDOM('<!DOCTYPE html><html><body></body></html>', {virtualConsole: virtualConsole})
const {window} = dom
for (const k of ['document', 'Text', 'Node', 'Element', 'DocumentFragment', 'HTMLElement', 'Event'])
  globalThis[k] = window[k]

let calls = 0
const methods = new Set(['ok','equal','notEqual','strictEqual','notStrictEqual','deepEqual','notDeepEqual',
  'deepStrictEqual','notDeepStrictEqual','throws','doesNotThrow','rejects','doesNotReject',
  'match','doesNotMatch','ifError','fail'])
const countingAssert = new Proxy(assert, {
  apply(fn, receiver, args) { calls++; return Reflect.apply(fn, receiver, args) },
  get(fn, key) {
    const value = Reflect.get(fn, key)
    return methods.has(key) ? (...args) => { calls++; return Reflect.apply(value, fn, args) } : value
  },
})
const tick = (ms = 30) => new Promise(resolve => setTimeout(resolve, ms))

const van = (await import(new URL('../src/van.js', import.meta.url).href)).default
const suite = await import(pathToFileURL(suitePath).href)
if (typeof suite.default !== 'function') throw new Error('suite module must default-export a function')

await suite.default({
  van, document: window.document, window, tick,
  assert: countingAssert,
  check: (condition, message) => countingAssert.ok(condition, message),
  jsdomErrors, asyncErrors,
})

if (calls === 0) throw new Error('No DOM assertions executed')
console.log(`DOM_CONTRACT_OK assertions=${calls}`)
