import assert from 'node:assert/strict'
import { contract } from './check.mjs'
import api from '../src/index.js'

const { observe, computed, dispose, batch, transaction } = api

// Predicate helpers so every contract can route real results through check().
function deepEq(actual, expected) {
  try {
    assert.deepStrictEqual(actual, expected)
    return true
  } catch {
    return false
  }
}
function capture(fn) {
  try {
    fn()
    return null
  } catch (error) {
    return error
  }
}

/* ================================================================== */
/* structural                                                          */
/* ================================================================== */

contract('structural', 'key / has / value read units keep separate event arrays', (check) => {
  const s = observe({ a: 1, b: 2 })
  const keyEvents = []
  const hasEvents = []
  const valueEvents = []

  // Pure key-sequence reader (Reflect.ownKeys units only).
  computed(() => keyEvents.push(Reflect.ownKeys(s).join('|')))
  computed(() => hasEvents.push(`${'a' in s}:${'b' in s}`))
  computed(() => valueEvents.push(s.a))

  check(deepEq(keyEvents, ['a|b']), 'initial key event')
  check(deepEq(hasEvents, ['true:true']), 'initial has event')
  check(deepEq(valueEvents, [1]), 'initial value event')

  s.a = 5
  check(deepEq(valueEvents, [1, 5]), 'value assignment notifies the value array')
  check(deepEq(keyEvents, ['a|b']), 'pure value write does not rerun the ownKeys-only reader')
  check(deepEq(hasEvents, ['true:true']), 'pure value write does not rerun existence reader')

  // An Object.keys reader additionally subscribes to descriptor projections,
  // so a descriptor value change can rerun it even though the rendered keys
  // string is unchanged (the spec explicitly allows this).
  const descriptorProbe = observe({ a: 1, b: 2 })
  const objectKeyRuns = []
  computed(() => objectKeyRuns.push(Object.keys(descriptorProbe).join('|')))
  const runsBeforeValueWrite = objectKeyRuns.length
  descriptorProbe.a = 6
  check(objectKeyRuns.length === runsBeforeValueWrite + 1 && objectKeyRuns.at(-1) === 'a|b',
    'Object.keys reader reruns on descriptor value change with equal key output')

  delete s.b
  check(deepEq(keyEvents, ['a|b', 'a']), 'delete updates the key event array')
  check(deepEq(hasEvents, ['true:true', 'true:false']), 'delete updates the has event array')
  check(deepEq(valueEvents, [1, 5]), 'reader of a is untouched by deleting b')

  s.b = 7
  check(deepEq(keyEvents, ['a|b', 'a', 'a|b']), 're-add appends b and restores the key sequence')
  check(deepEq(hasEvents, ['true:true', 'true:false', 'true:true']), 're-add updates has array')
  check(deepEq(valueEvents, [1, 5]), 'value reader still isolated')
})

contract('structural', 'ownKeys ordered projection keeps Symbol identity and descriptor reads', (check) => {
  const sym = Symbol('token')
  const s = observe({ a: 1, [sym]: 2 })

  const orderLog = []
  const symbolRefs = []
  computed(() => {
    const keys = Reflect.ownKeys(s)
    orderLog.push(keys.map(k => (typeof k === 'symbol' ? k.description : k)).join(','))
    const symbolKey = keys.find(k => typeof k === 'symbol')
    if (symbolKey) symbolRefs.push(symbolKey)
  })
  const ownCount = []
  computed(() => ownCount.push(Reflect.ownKeys(s).length))

  check(symbolRefs[0] === sym, 'Symbol key keeps identity (never stringified/merged)')
  check(orderLog[0] === 'a,token', 'string keys precede symbol keys in insertion order')
  check(deepEq(ownCount, [2]), 'ownKeys count initial')

  s.a = 9
  check(deepEq(ownCount, [2]), 'ownKeys-only reader ignores string value writes')
  s[sym] = 99
  check(deepEq(ownCount, [2]), 'ownKeys-only reader ignores Symbol value writes')
  check(s[sym] === 99, 'Symbol value is readable through the proxy')

  s.c = 3
  check(deepEq(ownCount, [2, 3]), 'adding a key notifies ownKeys reader')
  check(orderLog.at(-1) === 'a,c,token', 'new string key is ordered before existing symbols')
  check(symbolRefs.every(k => k === sym), 'Symbol identity stable across reruns')

  // Enumerable flip: Reflect.ownKeys sequence unchanged, Object.keys changes.
  // Push raw key arrays so Symbol identity stays observable (joining symbols throws).
  const ownLog = []
  const keysLog = []
  computed(() => ownLog.push(Reflect.ownKeys(s).slice()))
  computed(() => keysLog.push(Object.keys(s).join(',')))
  check(deepEq(ownLog.at(-1), ['a', 'c', sym]), 'ownKeys log preserves the Symbol by identity')
  const ownRunsBefore = ownLog.length
  Object.defineProperty(s, 'c', { enumerable: false })
  check(ownLog.length === ownRunsBefore, 'Reflect.ownKeys computation does not rerun on enumerable change')
  check(keysLog.at(-1) === 'a', 'Object.keys computation reruns after enumerable flip')
  check(deepEq(Object.keys(s), ['a']), 'Object.keys hides non-enumerable c')
  check(deepEq(Reflect.ownKeys(s), ['a', 'c', sym]), 'Reflect.ownKeys still lists c and the symbol')

  // Object.hasOwn builds a descriptor-presence dependency.
  const hasOwnLog = []
  computed(() => hasOwnLog.push(Object.hasOwn(s, 'c')))
  check(hasOwnLog[0] === true, 'Object.hasOwn initial')
  delete s.c
  check(hasOwnLog.at(-1) === false, 'Object.hasOwn reruns when the descriptor disappears')
})

contract('structural', 'array truncation produces holes and updates index / has / keys readers', (check) => {
  const row = observe([1, 2, 3])
  const lengthLog = []
  const indexLog = []
  const hasLog = []
  const keysLog = []
  const spreadLog = []

  computed(() => lengthLog.push(row.length))
  computed(() => indexLog.push(row[2])) // index 2 holds the initial value 3
  computed(() => hasLog.push(2 in row))
  computed(() => keysLog.push(Object.keys(row).join(',')))
  computed(() => spreadLog.push([...row].join(',')))

  check(deepEq(lengthLog, [3]) && deepEq(indexLog, [3]), 'array initial reads')

  row.length = 1
  check(deepEq(lengthLog, [3, 1]), 'length reader fires on truncation')
  check(deepEq(indexLog, [3, undefined]), 'index 2 reader observes the deleted index')
  check(deepEq(hasLog, [true, false]), '"2 in row" reader observes removal')
  check(deepEq(keysLog, ['0,1,2', '0']), 'Object.keys drops deleted indices')
  check(deepEq(spreadLog, ['1,2,3', '1']), 'truncated array iteration yields only the surviving element')
  check(row[1] === undefined && row[2] === undefined, 'indices 1 and 2 are gone')
  check(2 in row === false, 'Reflect.has reports index 2 absent')

  row.length = 3
  check(deepEq(lengthLog, [3, 1, 3]), 'length growth notifies the length reader')
  check(deepEq(indexLog, [3, undefined]), 'regrowing length does not recreate indices: no extra index run')
  check(deepEq(hasLog, [true, false]), 'has reader stays at false without extra runs')
  check(spreadLog.at(-1) === '1,,', 'iteration over regrown length sees the two holes as undefined')
  check(deepEq(Object.keys(row), ['0']), 'final keys are only index 0')
})

contract('structural', 'deep objects preserve proxy identity and track nested structure', (check) => {
  const child = { n: 2, meta: { x: 1 } }
  const s = observe({ child })
  const childProxy = s.child

  check(childProxy !== child && typeof childProxy === 'object', 'nested raw object is proxified')
  check(s.child === childProxy, 'deep proxy identity is preserved on repeated reads')

  const valueLog = []
  const childKeysLog = []
  const deepLog = []
  computed(() => valueLog.push(s.child.n))
  computed(() => childKeysLog.push(Object.keys(s.child).join(',')))
  computed(() => deepLog.push(s.child.meta?.x))

  check(deepEq(valueLog, [2]), 'nested value initial')
  check(deepEq(childKeysLog, ['n,meta']), 'nested keys initial')
  check(deepEq(deepLog, [1]), 'deeply nested value initial')

  s.child.n = 5
  check(deepEq(valueLog, [2, 5]), 'nested value mutation notifies')
  check(childKeysLog.at(-1) === 'n,meta' && childKeysLog.length === 2,
    'Object.keys reader reruns because the n descriptor value changed')

  s.child.meta.x = 9
  check(deepEq(deepLog, [1, 9]), 'deepest mutation notifies through nested proxies')
  check(childKeysLog.length === 2, 'grandchild value change does not alter child descriptors identity')

  delete s.child.meta
  check(childKeysLog.at(-1) === 'n', 'nested structural delete updates keys')
  check(deepEq(deepLog, [1, 9, undefined]), 'optional chaining keeps the computation alive after deletion')

  s.child.meta = { x: 7 }
  check(s.child.meta.x === 7, 'newly assigned nested object is observed')
  check(deepEq(deepLog, [1, 9, undefined, 7]), 're-added nested branch establishes new dependencies')
  check(s.child === childProxy, 'root child proxy identity still stable')
})

contract('structural', 'computed branch switching replaces the active read set', (check) => {
  const s = observe({ flag: true, a: 1, b: 10 })
  const seen = []
  computed(() => seen.push(s.flag ? s.a : s.b))

  s.a = 2
  s.flag = false
  s.a = 3 // a is no longer read after the branch switch
  s.b = 11
  check(deepEq(seen, [1, 2, 10, 11]), 'value branch switching tracks only the active branch')

  const f = observe({ mode: 'keys', a: 1, b: 2 })
  const out = []
  computed(() => {
    if (f.mode === 'keys') out.push('K:' + Object.keys(f).join(','))
    else out.push('V:' + f.b)
  })
  check(deepEq(out, ['K:mode,a,b']), 'structural branch initial')

  f.mode = 'value'
  check(deepEq(out, ['K:mode,a,b', 'V:2']), 'switch to value branch')

  f.a = 99
  check(out.length === 2, 'old keys branch keys (including a) no longer subscribed')

  f.b = 5
  check(deepEq(out, ['K:mode,a,b', 'V:2', 'V:5']), 'active value dependency fires')

  f.mode = 'keys'
  check(out.at(-1) === 'K:mode,a,b' && out.length === 4, 'switch back to structural branch')

  f.b = 7
  check(out.length === 5 && out.at(-1) === 'K:mode,a,b',
    'Object.keys reader reruns on descriptor value change even though rendered string is equal')
})

contract('structural', 'props / ignore filters apply to value and structural dependencies', (check) => {
  // The README dual-observe setup: two proxies over one raw object with
  // complementary filters.
  const object = { a: 0, b: 0, sum: 0 }
  const observeA = observe(object, { props: ['a'] })
  const observeB = observe(object, { ignore: ['a', 'sum'] })
  let triggers = 0
  computed(() => {
    triggers++
    observeA.sum = observeA.a + observeB.b
  })
  check(triggers === 1 && object.sum === 0, 'dual-filter computed initial')

  observeA.a = 2
  check(object.sum === 2 && triggers === 2, 'watched a triggers')

  observeA.b = 1 // ignored by A, but still written through to the raw target
  observeB.a = 1 // ignored by B, but still written through
  check(object.sum === 2 && triggers === 2, 'filtered writes do not trigger')

  observeB.b = 2
  check(object.sum === 3 && triggers === 3, 'watched b triggers with final raw values')

  // Structural projection only contains observed keys.
  const filtered = observe({ a: 1, b: 2 }, { props: ['a'] })
  const keyLog = []
  computed(() => keyLog.push(Object.keys(filtered).join(',')))
  check(keyLog[0] === 'a,b', 'proxy still exposes all own keys to callers')

  filtered.b = 9
  check(keyLog.length === 1, 'ignored key mutation does not rerun structural computed')
  filtered.a = 5
  check(keyLog.length === 2, 'observed key mutation reruns structural computed')

  const hasLog = []
  computed(() => hasLog.push('b' in filtered))
  check(hasLog.length === 1, 'has read of ignored key is not tracked')
  delete filtered.b
  check(hasLog.length === 1, 'deleting an ignored key does not notify its (untracked) has reader')
})

/* ================================================================== */
/* transaction                                                         */
/* ================================================================== */

contract('transaction', 'coalesces value / has / ownKeys projections to entry-vs-final diff', (check) => {
  const fields = observe({ a: 1, b: 2 })
  const valueEvents = []
  const hasEvents = []
  const ownKeyEvents = []
  const objectKeyEvents = []

  computed(() => valueEvents.push(fields.b))
  computed(() => hasEvents.push('b' in fields))
  computed(() => ownKeyEvents.push(Reflect.ownKeys(fields).join(',')))
  computed(() => objectKeyEvents.push(Object.keys(fields).join(',')))

  let midValue
  const returned = transaction(() => {
    fields.b = 9
    midValue = fields.b // direct reads inside the boundary see the latest write
    fields.b = 2
    return 'done'
  })

  check(returned === 'done', 'transaction returns the callback return value')
  check(midValue === 9, 'direct read inside transaction sees uncommitted latest value')
  check(deepEq(valueEvents, [2]), 'value dependency coalesced (2 -> 9 -> 2)')
  check(deepEq(hasEvents, [true]), 'has dependency coalesced')
  check(deepEq(ownKeyEvents, ['a,b']), 'ownKeys dependency coalesced')
  check(deepEq(objectKeyEvents, ['a,b']), 'Object.keys dependency coalesced')
})

contract('transaction', 'delete/restore with same descriptor is silent; reordering only wakes key deps', (check) => {
  // Delete b then restore with the exact same descriptor/value.
  const first = observe({ a: 1, b: 2 })
  const k1 = []
  const v1 = []
  const h1 = []
  computed(() => k1.push(Reflect.ownKeys(first).join(',')))
  computed(() => v1.push(first.b))
  computed(() => h1.push('b' in first))
  transaction(() => {
    delete first.b
    Object.defineProperty(first, 'b', {
      value: 2, writable: true, enumerable: true, configurable: true
    })
  })
  check(deepEq(k1, ['a,b']), 'same-descriptor restore: key order event array unchanged')
  check(deepEq(v1, [2]), 'same-descriptor restore: value reader unchanged')
  check(deepEq(h1, [true]), 'same-descriptor restore: has reader unchanged')

  // Delete a then restore its original value: key order becomes b,a.
  const second = observe({ a: 1, b: 2 })
  const k2 = []
  const va = []
  const ha = []
  computed(() => k2.push(Reflect.ownKeys(second).join(',')))
  computed(() => va.push(second.a))
  computed(() => ha.push('a' in second))
  transaction(() => {
    delete second.a
    second.a = 1
  })
  check(deepEq(k2, ['a,b', 'b,a']), 'key-order dependency fires once with new order')
  check(deepEq(va, [1]), 'plain read of restored a does not rerun')
  check(deepEq(ha, [true]), '"a" existence reader does not rerun')
  check(deepEq(Reflect.ownKeys(second), ['b', 'a']), 'final ordered keys are b,a')
  check(second.a === 1 && second.b === 2, 'final values intact')
})

contract('transaction', 'enumerable flip wakes Object.keys but not Reflect.ownKeys', (check) => {
  const s = observe({ a: 1, b: 2 })
  const ownLog = []
  const keysLog = []
  computed(() => ownLog.push(Reflect.ownKeys(s).join(',')))
  computed(() => keysLog.push(Object.keys(s).join(',')))

  transaction(() => {
    Object.defineProperty(s, 'b', { enumerable: false })
  })
  check(deepEq(ownLog, ['a,b']), 'Reflect.ownKeys computation does not rerun for enumerable change')
  check(deepEq(keysLog, ['a,b', 'a']), 'Object.keys computation reruns for enumerable change')
  check(deepEq(Object.keys(s), ['a']), 'Object.keys now excludes b')
  check(deepEq(Reflect.ownKeys(s), ['a', 'b']), 'Reflect.ownKeys still includes b')

  transaction(() => {
    Object.defineProperty(s, 'b', { enumerable: true })
  })
  check(deepEq(ownLog, ['a,b']), 'ownKeys computation still has not rerun')
  check(deepEq(keysLog, ['a,b', 'a', 'a,b']), 'Object.keys reruns when enumerable is restored')
})

contract('transaction', 'array length truncate/regrow tracks holes; full restore stays silent', (check) => {
  const row = observe([1, 2, 3])
  const lengthLog = []
  const indexLog = []
  const hasLog = []
  const keysLog = []
  computed(() => lengthLog.push(row.length))
  computed(() => indexLog.push(row[2])) // initial value is 3
  computed(() => hasLog.push(2 in row))
  computed(() => keysLog.push(Object.keys(row).join(',')))

  transaction(() => {
    row.length = 1
    row.length = 3 // length net identical; indices 1,2 stay deleted (holes)
  })
  check(deepEq(lengthLog, [3]), 'length-only computation does not move (entry/final length equal)')
  check(deepEq(indexLog, [3, undefined]), 'index 2 reader updates for the surviving hole')
  check(deepEq(hasLog, [true, false]), '"2 in row" reader updates')
  check(deepEq(keysLog, ['0,1,2', '0']), 'key sequence reader updates')
  check(row[2] === undefined && !(2 in row), 'final array keeps two empty slots')

  // A fresh array where the deleted indices and descriptors are fully restored
  // inside the same transaction: identical projection -> no notifications.
  const restored = observe([1, 2, 3])
  const len2 = []
  const idx2 = []
  const has2 = []
  const keys2 = []
  computed(() => len2.push(restored.length))
  computed(() => idx2.push(restored[2]))
  computed(() => has2.push(2 in restored))
  computed(() => keys2.push(Object.keys(restored).join(',')))

  transaction(() => {
    restored.length = 1
    restored[1] = 2
    restored[2] = 3
  })
  check(deepEq(len2, [3]), 'restored: length event array unchanged')
  check(deepEq(idx2, [3]), 'restored: index value event array unchanged')
  check(deepEq(has2, [true]), 'restored: existence event array unchanged')
  check(deepEq(keys2, ['0,1,2']), 'restored: key event array unchanged')
  check(deepEq([...restored], [1, 2, 3]), 'restored: contents identical')
})

contract('transaction', 'manual wrapper call inside tx rebases dependencies to that read', (check) => {
  const s = observe({ a: 1 })
  const log = []
  const f = computed(() => log.push(s.a))

  transaction(() => {
    s.a = 5
    f() // explicit read + dependency update at the mid-transaction state
  })
  check(deepEq(log, [1, 5]), 'explicit call executes and records its read')

  // No writes after the explicit call: commit must not auto-run f again.
  check(log.length === 2, 'commit does not replay the explicitly executed branch')

  transaction(() => {
    s.a = 6
  })
  check(deepEq(log, [1, 5, 6]), 'later change still triggers the rebound dependency')

  // Explicit call followed by another write in the same boundary: one commit run.
  const s2 = observe({ a: 1 })
  const log2 = []
  const f2 = computed(() => log2.push(s2.a))
  transaction(() => {
    s2.a = 5
    f2()
    s2.a = 7
  })
  check(deepEq(log2, [1, 5, 7]), 'commit compares against the explicit execution snapshot')
})

contract('transaction', 'failed run keeps last good branch; failed read set is not subscribed', (check) => {
  const s = observe({ flag: true, a: 1, b: 2, c: 3 })
  const log = []
  let mode = 'old'
  const f = computed(() => {
    if (mode === 'new') {
      const c = s.c // read on the failed attempt
      log.push('newbranch:' + c)
      throw new Error('tx-branch-fail')
    }
    const v = s.flag ? s.a : s.b
    log.push(v)
    return v
  })

  check(deepEq(log, [1]), 'initial successful branch (flag -> a)')

  s.flag = false
  check(deepEq(log, [1, 2]), 'successful branch switch to b replaces deps')

  mode = 'new'
  const error = capture(() => transaction(() => { s.b = 5 }))
  check(error instanceof AggregateError, 'commit reports failures as AggregateError')
  check(error.errors.length === 1 && error.errors[0].message === 'tx-branch-fail',
    'original failure preserved in AggregateError.errors')
  check(deepEq(log, [1, 2, 'newbranch:3']), 'failed attempt read the new branch before throwing')

  // Tracking stack and old dependencies remain usable.
  mode = 'old'
  transaction(() => { s.b = 6 })
  check(log.at(-1) === 6, 'old successful branch still notifies after the failed commit: ' + JSON.stringify(log))

  // The key read only by the failed attempt (c) must not be subscribed.
  const before = log.length
  transaction(() => { s.c = 99 })
  check(log.length === before, 'failed read set is not subscribed')

  // The assignment from the failed commit is retained.
  check(s.b === 6 && s.c === 99, 'completed assignments are retained after callback errors')
})

contract('transaction', 'handler coalescing and handler/computed reentrancy use frozen rounds', (check) => {
  const s = observe({ a: 1, b: 2 })
  const handlerEvents = []
  s.__handler = (ancestry, value, oldValue) => {
    handlerEvents.push({ path: ancestry.join('.'), value, old: oldValue })
    if (ancestry[0] === 'a' && value === 5) s.b = 9 // commit-phase write -> next round
  }
  const computedLog = []
  computed(() => computedLog.push([s.a, s.b]))

  transaction(() => {
    s.a = 1
    s.a = 5 // net a: 1 -> 5
    s.b = 2
    s.b = 7
    s.b = 2 // net b identical at transaction end
  })

  check(deepEq(handlerEvents, [
    { path: 'a', value: 5, old: 1 },
    { path: 'b', value: 9, old: 2 }
  ]), 'handlers report only net-changed properties with entry old values; reentrant write forms the next round: ' + JSON.stringify(handlerEvents))

  check(deepEq(computedLog, [[1, 2], [5, 9]]),
    'computed runs once in round one reading the handler write; its post-run snapshot absorbs it so round two skips')

  // Frozen notification set + registration order across a computed chain.
  const chain = observe({ a: 1, b: 0, c: 0 })
  const order = []
  computed(() => { order.push('f1:' + chain.a); if (chain.a === 2) chain.b = 10 })
  computed(() => { order.push('f2:' + chain.b) })
  computed(() => { order.push('f3:' + chain.a + ':' + chain.c) })

  transaction(() => { chain.a = 2 })
  check(deepEq(order, [
    'f1:1', 'f2:0', 'f3:1:0',
    'f1:2', 'f3:2:0',
    'f2:10'
  ]), 'round one frozen candidates run in registration order; f1 write to b schedules f2 in round two')
})

contract('transaction', 'commit isolates computation errors, orders them and keeps scheduling alive', (check) => {
  const s = observe({ a: 1, b: 2, c: 3 })
  const okLog = []
  computed(() => okLog.push(s.a))
  let throwB = false
  let throwC = false
  computed(() => { if (throwB) throw new Error('err-b'); return s.b })
  computed(() => { if (throwC) throw new Error('err-c'); return s.c })

  const error = capture(() => transaction(() => {
    throwB = true
    throwC = true
    s.a = 5
    s.b = 6
    s.c = 7
  }))

  check(error instanceof AggregateError, 'multiple commit errors become AggregateError')
  check(deepEq(error.errors.map(e => e.message), ['err-b', 'err-c']),
    'errors are collected in occurrence / registration order')
  check(deepEq(okLog, [1, 5]), 'a non-throwing independent computation still executes')
  check(s.b === 6 && s.c === 7, 'mutations before the throwing computations are kept')

  // Recovery: the scheduler and tracking stack work for the next modification.
  throwB = false
  throwC = false
  transaction(() => { s.a = 8 })
  check(okLog.at(-1) === 8, 'next transaction after errors runs the healthy computed')

  const recoveryError = capture(() => transaction(() => { s.b = 9; s.c = 10 }))
  check(recoveryError === null, 'previously failing computations retry and succeed once flags clear')
  check(s.b === 9 && s.c === 10, 'recovery writes applied')

  // A later plain (non-transaction) mutation also works after commit errors.
  s.a = 11
  check(okLog.at(-1) === 11, 'immediate mutation path recovers as well')
})

contract('transaction', 'accepts only sync callbacks, returns values, rejects thenables and nests boundary', (check) => {
  const badArgError = capture(() => transaction(42))
  check(badArgError instanceof TypeError, 'non-function callback throws TypeError')

  check(transaction(() => 42) === 42, 'number return is returned as-is')
  const obj = { x: 1 }
  check(transaction(() => obj) === obj, 'object return identity preserved')

  const s = observe({ a: 1 })
  const log = []
  computed(() => log.push(s.a))

  // A thenable return is rejected with TypeError only after the synchronous
  // commit of the mutations performed inside the callback.
  const thenError = capture(() => transaction(() => { s.a = 2; return Promise.resolve(1) }))
  check(thenError instanceof TypeError, 'thenable return throws TypeError after the synchronous commit')
  check(deepEq(log, [1, 2]), 'synchronous commit part still published before the TypeError')

  // A plain non-thenable object return is still passed through.
  check(transaction(() => new Date(0))?.getTime() === 0, 'non-thenable object return preserved')

  // Nested transactions share the outermost boundary (no savepoint rollback).
  const nested = observe({ a: 1 })
  const nestedLog = []
  computed(() => nestedLog.push(nested.a))
  transaction(() => {
    transaction(() => { nested.a = 3 })
    nested.a = 4
  })
  check(deepEq(nestedLog, [1, 4]), 'nested transaction calls coalesce into the outer commit')
})

/* ================================================================== */
/* compatibility                                                       */
/* ================================================================== */

contract('compatibility', 'default export keeps the Hyperactiv API surface', (check) => {
  check(typeof api === 'object' && api !== null, 'default export is an object')
  check(typeof api.observe === 'function', 'observe exported')
  check(typeof api.computed === 'function', 'computed exported')
  check(typeof api.dispose === 'function', 'dispose exported')
  check(typeof api.batch === 'function', 'batch exported')
  check(typeof api.transaction === 'function', 'transaction exported')

  // The four baseline behaviors, expressed through the contract harness.
  const s = observe({ flag: true, a: 1, b: 10 })
  const seen = []
  computed(() => seen.push(s.flag ? s.a : s.b))
  s.a = 2
  s.flag = false
  s.a = 3
  s.b = 11
  check(deepEq(seen, [1, 2, 10, 11]), 'baseline branch tracking')

  const nested = observe({ child: { n: 2 } })
  const child = nested.child
  const nestedSeen = []
  computed(() => nestedSeen.push(nested.child.n))
  nested.child.n = 5
  check(nested.child === child, 'baseline nested proxy identity')
  check(deepEq(nestedSeen, [2, 5]), 'baseline nested reactivity')

  const disposed = observe({ n: 1 })
  let calls = 0
  const f = computed(() => { calls++; return disposed.n })
  dispose(f)
  disposed.n = 2
  check(calls === 1, 'baseline dispose stops later runs')
  check(disposed.n === 2, 'baseline value mutation still applied after dispose')

  check(observe(s) === s, 'observing an existing proxy returns the same proxy')
})

contract('compatibility', 'manual batch() flushes the per-observer queue with final state once', (check) => {
  const s = observe({ a: 1, b: 2 }, { batch: true })
  const seen = []
  computed(() => seen.push(s.a + s.b))
  seen.length = 0

  s.a = 3
  s.b = 4
  check(deepEq(seen, []), 'batch observer defers computed calls')

  batch()
  check(deepEq(seen, [7]), 'manual batch publishes the coalesced final sum')

  batch()
  check(deepEq(seen, [7]), 'calling batch again is a no-op')

  s.a = 5
  batch()
  check(deepEq(seen, [7, 9]), 'batch works for subsequent mutation rounds with final values')
})

contract('compatibility', 'microtask and timer batch modes keep their old scheduling behavior', async (check) => {
  const micro = observe({ a: 1, b: 2 }, { batch: true })
  const microSeen = []
  computed(() => microSeen.push(micro.a + micro.b))
  microSeen.length = 0
  micro.a = 3
  micro.b = 4
  await Promise.resolve()
  check(deepEq(microSeen, [7]), 'microtask batch flushes once')
  await Promise.resolve()
  check(deepEq(microSeen, [7]), 'microtask batch does not duplicate')

  const timed = observe({ a: 1 }, { batch: 5 })
  const timedSeen = []
  computed(() => timedSeen.push(timed.a))
  timedSeen.length = 0
  timed.a = 10
  timed.a = 11
  await new Promise(resolve => setTimeout(resolve, 25))
  check(deepEq(timedSeen, [11]), 'integer batch debounces by milliseconds and publishes final value')
})

contract('compatibility', 'computed callback option and autoRun:false manual execution', (check) => {
  const s = observe({ a: 1 })
  let callbackCalls = 0
  computed(() => s.a, { callback: () => { callbackCalls++ } })
  check(callbackCalls === 0, 'callback mode does not invoke callback at setup')

  s.a = 2
  check(callbackCalls === 1, 'callback invoked on immediate dependency change')

  transaction(() => { s.a = 3; s.a = 4 })
  check(callbackCalls === 2, 'transaction coalesces callback notifications to one commit')

  const lazy = observe({ n: 1 })
  const log = []
  const f = computed(() => log.push(lazy.n), { autoRun: false })
  check(deepEq(log, []), 'autoRun:false skips the initial execution')
  f()
  check(deepEq(log, [1]), 'manual wrapper call establishes dependencies')
  lazy.n = 2
  check(deepEq(log, [1, 2]), 'dependencies from the manual run stay reactive')
})

contract('compatibility', 'delete and defineProperty participate in immediate reactivity outside transactions', (check) => {
  const s = observe({ a: 1, b: 2 })
  const events = []
  computed(() => events.push({ keys: Reflect.ownKeys(s).join(','), a: s.a, hasA: 'a' in s }))

  delete s.a
  check(events.at(-1).keys === 'b' && events.at(-1).a === undefined && events.at(-1).hasA === false,
    'delete trap notifies structural and value dependencies immediately')

  Object.defineProperty(s, 'b', { enumerable: false })
  check(events.at(-1).keys === 'b', 'ownKeys sequence unchanged by enumerable flip for Reflect.ownKeys reader')

  const keysOnly = []
  computed(() => keysOnly.push(Object.keys(s).join(',')))
  check(keysOnly.at(-1) === '', 'Object.keys reflects non-enumerable b as empty')

  Object.defineProperty(s, 'b', { enumerable: true })
  check(keysOnly.at(-1) === 'b', 'Object.keys reacts to enumerable restore outside a transaction')
})

contract('compatibility', 'computeAsync re-establishes dependencies for asynchronous computations', async (check) => {
  const s = observe({ a: 2, b: 3, c: 0 })
  const multiply = () => { s.c = s.a * s.b }

  const delayed = computed(({ computeAsync }) =>
    Promise.resolve().then(() => computeAsync(multiply)), { autoRun: false })

  await delayed()
  check(s.c === 6, 'computeAsync runs the tracked function and writes the result')

  // The established dependencies stay reactive; the wrapper re-runs the outer
  // async setup and the deferred computeAsync re-binds the read set.
  s.a = 5
  await new Promise(resolve => setTimeout(resolve, 10))
  check(s.c === 15, 'later dependency mutation flows through the async computation')
})

