import { enqueue, __batched } from './batcher.js'

/**
 * Reactive core: read-unit tracking, dependency replacement, synchronous
 * transactions and coalesced commit rounds.
 *
 * A read unit is one of:
 *   - { kind: 'get',  key }  -> value read through the get trap (Object.is)
 *   - { kind: 'has',  key }  -> Reflect.has boolean
 *   - { kind: 'keys' }       -> ordered Reflect.ownKeys projection
 *   - { kind: 'desc', key }  -> own-property descriptor projection
 *                              (presence + enumerable/configurable/writable/value)
 *
 * Units are interned per observed node (one per Proxy wrapping one target) so
 * Symbol keys keep their identity and are never stringified.
 */

const ABSENT = Symbol('absent-descriptor')

// Internal Hyperactiv markers must never become user dependencies.
export const INTERNAL_KEYS = new Set(['__handler', '__key', '__parent'])

export function isInternalKey(key) {
  return INTERNAL_KEYS.has(key)
}

/* ------------------------------------------------------------------ */
/* Tracking stack                                                      */
/* ------------------------------------------------------------------ */

// Frames are pushed by every computed execution. The top frame collects the
// read units touched by the current (possibly failing) run.
let trackingStack = []

/* ------------------------------------------------------------------ */
/* Transaction / commit scheduling state                                */
/* ------------------------------------------------------------------ */

// Active user transaction (the synchronous callback body).
let activeTx = null
// Accumulator for mutations produced while a commit round is running; writes
// during a round feed the next frozen round instead of the current one.
let commitBucket = null

let subSeq = 0

const MAX_COMMIT_ROUNDS = 100000

/* ------------------------------------------------------------------ */
/* Nodes and units                                                     */
/* ------------------------------------------------------------------ */

export function createNode(target, { batch, isTracked }) {
  const node = {
    target,
    proxy: null,
    batch,
    // (key, currentValue) => boolean: props/ignore filtering plus internal
    // marker exclusion, supplied by observe().
    isTracked: typeof isTracked === 'function' ? isTracked : () => true,
    maps: {
      get: new Map(),
      has: new Map(),
      desc: new Map()
    },
    keysUnit: { node: null, kind: 'keys', key: null, subs: new Set() }
  }
  node.keysUnit.node = node
  return node
}

export function unitFor(node, kind, key) {
  if (kind === 'keys') return node.keysUnit
  const map = node.maps[kind]
  let unit = map.get(key)
  if (!unit) {
    unit = { node, kind, key, subs: new Set() }
    map.set(key, unit)
  }
  return unit
}

export function trackRead(node, kind, key) {
  const frame = trackingStack[trackingStack.length - 1]
  if (!frame) return
  frame.reads.add(unitFor(node, kind, key))
}

/* ------------------------------------------------------------------ */
/* Projections and equality                                            */
/* ------------------------------------------------------------------ */

function descriptorSignature(desc) {
  if (!desc) return ABSENT
  return [
    desc.enumerable ? 1 : 0,
    desc.configurable ? 1 : 0,
    desc.writable ? 1 : 0,
    desc.value
  ]
}

function descriptorSignaturesEqual(a, b) {
  if (a === ABSENT || b === ABSENT) return a === b
  return a[0] === b[0] && a[1] === b[1] && a[2] === b[2] && Object.is(a[3], b[3])
}

/**
 * Ordered structural projection for the ownKeys unit. The raw trap still
 * returns the full Reflect.ownKeys list to callers; dependency projection
 * only contains keys that pass the observer filter and excludes internal
 * markers. Symbol keys are preserved by identity.
 */
function projectedKeys(node) {
  const keys = Reflect.ownKeys(node.target)
  const out = []
  for (const key of keys) {
    if (isInternalKey(key)) continue
    if (!node.isTracked(key, node.target[key])) continue
    out.push(key)
  }
  return out
}

export function signature(unit) {
  const target = unit.node.target
  switch (unit.kind) {
    case 'get':
      return target[unit.key]
    case 'has':
      return Reflect.has(target, unit.key)
    case 'keys':
      return projectedKeys(unit.node)
    case 'desc':
      return descriptorSignature(Reflect.getOwnPropertyDescriptor(target, unit.key))
    default:
      return undefined
  }
}

function signaturesEqual(unit, previous, current) {
  switch (unit.kind) {
    case 'get':
      return Object.is(previous, current)
    case 'has':
      return previous === current
    case 'keys': {
      if (!Array.isArray(previous) || !Array.isArray(current)) return previous === current
      if (previous.length !== current.length) return false
      for (let i = 0; i < previous.length; i++) {
        if (!Object.is(previous[i], current[i])) return false
      }
      return true
    }
    case 'desc':
      return descriptorSignaturesEqual(previous, current)
    default:
      return previous === current
  }
}

function isSubDirty(sub) {
  for (const unit of sub.deps) {
    if (!signaturesEqual(unit, sub.sigs.get(unit), signature(unit))) return true
  }
  return false
}

/* ------------------------------------------------------------------ */
/* Computed subscribers                                                */
/* ------------------------------------------------------------------ */

export function createSub() {
  return {
    seq: ++subSeq,
    wrapper: null,
    callback: null,
    deps: new Set(),
    sigs: new Map(),
    disposed: false,
    runDepth: 0
  }
}

/**
 * Run a computed body inside a fresh tracking frame. Dependencies are
 * replaced only after a successful return; a throwing run keeps the previous
 * successful dependency set and its frame is always popped.
 */
export function runSub(sub, body) {
  const frame = { reads: new Set() }
  trackingStack.push(frame)
  sub.runDepth++
  try {
    const result = body()
    commitReads(sub, frame.reads)
    return result
  } finally {
    trackingStack.pop()
    sub.runDepth--
  }
}

function commitReads(sub, reads) {
  if (sub.disposed) {
    sub.deps = new Set()
    sub.sigs = new Map()
    return
  }
  const nextDeps = new Set(reads)
  // Capture projections before mutating the subscription graphs.
  const sigs = new Map()
  for (const unit of nextDeps) sigs.set(unit, signature(unit))
  for (const unit of sub.deps) {
    if (!nextDeps.has(unit)) unit.subs.delete(sub)
  }
  for (const unit of nextDeps) {
    unit.subs.add(sub)
  }
  sub.deps = nextDeps
  sub.sigs = sigs
}

export function disposeSub(sub) {
  if (!sub) return
  sub.disposed = true
  for (const unit of sub.deps) unit.subs.delete(sub)
  sub.deps.clear()
  sub.sigs.clear()
}

/* ------------------------------------------------------------------ */
/* Bubble mutation handlers (__handler / __key / __parent)             */
/* ------------------------------------------------------------------ */

function invokeHandlerChain(node, key, value, oldValue, errors) {
  const proxy = node.proxy
  const ancestry = [key]
  let parent = node.target
  while (parent) {
    const handler = parent.__handler
    if (typeof handler === 'function') {
      try {
        if (handler(ancestry, value, oldValue, proxy) === false) break
      } catch (error) {
        if (errors) {
          errors.push(error)
          break
        }
        throw error
      }
    }
    const parentKey = parent.__key
    const grandparent = parent.__parent
    if (parentKey != null && grandparent) {
      ancestry.unshift(parentKey)
      parent = grandparent
    } else {
      break
    }
  }
}

/* ------------------------------------------------------------------ */
/* Mutation recording and dispatch                                    */
/* ------------------------------------------------------------------ */

function newBucket() {
  return {
    touched: new Set(),
    handlers: new Map(), // Node -> Map<key, handler record>
    handlerOrder: []     // flattened records in first-touch order
  }
}

function addHandlerSeed(bucket, node, seed) {
  let perNode = bucket.handlers.get(node)
  if (!perNode) {
    perNode = new Map()
    bucket.handlers.set(node, perNode)
  }
  if (perNode.has(seed.key)) return
  const record = {
    node,
    key: seed.key,
    entryValue: seed.entryValue,
    entrySig: descriptorSignature(seed.entryDesc)
  }
  perNode.set(seed.key, record)
  bucket.handlerOrder.push(record)
}

/**
 * Called by every proxy mutation trap after the underlying write was applied.
 * `units` are the read units whose projection changed for this operation;
 * `seeds` describe per-property handler coalescing inputs (entry state before
 * the first write in the current boundary).
 */
export function recordMutation(node, units, seeds = []) {
  const bucket = activeTx || commitBucket
  if (bucket) {
    for (const unit of units) bucket.touched.add(unit)
    for (const seed of seeds) addHandlerSeed(bucket, node, seed)
    return
  }
  dispatchImmediate(node, units, seeds)
}

function invokeSubscriber(sub) {
  if (sub.callback) {
    sub.callback()
  } else if (sub.wrapper) {
    sub.wrapper()
  }
}

function dispatchImmediate(node, units, seeds) {
  // Bubble handlers run first, mirroring the historical set-trap order.
  for (const seed of seeds) {
    const finalValue = node.target[seed.key]
    invokeHandlerChain(node, seed.key, finalValue, seed.entryValue, null)
  }

  const candidates = new Set()
  for (const unit of units) {
    for (const sub of unit.subs) {
      if (!sub.disposed) candidates.add(sub)
    }
  }
  const ordered = [...candidates].sort((a, b) => a.seq - b.seq)
  for (const sub of ordered) {
    // A computation currently executing must not re-enter itself through the
    // write it just performed.
    if (sub.runDepth > 0) continue
    if (node.batch) {
      enqueue(sub.wrapper, node.batch)
      sub.wrapper[__batched] = true
    } else {
      invokeSubscriber(sub)
    }
  }
}

/* ------------------------------------------------------------------ */
/* Transaction commit: frozen rounds, coalesced diff, error aggregation*/
/* ------------------------------------------------------------------ */

function freezeHandlerReports(bucket) {
  const reports = []
  for (const record of bucket.handlerOrder) {
    const currentDesc = Reflect.getOwnPropertyDescriptor(record.node.target, record.key)
    const currentSig = descriptorSignature(currentDesc)
    // Report only properties whose final projection differs from the state
    // before the boundary's first write. Key-order-only churn with an
    // identical descriptor/value is not reported.
    if (descriptorSignaturesEqual(record.entrySig, currentSig)) continue
    reports.push({
      node: record.node,
      key: record.key,
      entryValue: record.entryValue,
      finalValue: record.node.target[record.key]
    })
  }
  return reports
}

function commitBucketLoop(seed) {
  const errors = []
  let bucket = seed
  let rounds = 0
  // A transaction started re-entrantly from a commit callback runs its own
  // loop; restore the outer round's accumulator afterwards so its frozen
  // round keeps collecting the writes of its remaining callbacks.
  const previousCommitBucket = commitBucket

  try {
    while ((bucket.touched.size > 0 || bucket.handlerOrder.length > 0) && rounds < MAX_COMMIT_ROUNDS) {
      rounds++
      // Freeze this round's notification set and net handler reports. Writes
      // performed by the callbacks below accumulate into a fresh next bucket
      // and therefore only affect the following round.
      const frozenTouched = bucket.touched
      const reports = freezeHandlerReports(bucket)
      const next = newBucket()
      commitBucket = next

      for (const report of reports) {
        invokeHandlerChain(
          report.node,
          report.key,
          report.finalValue,
          report.entryValue,
          errors
        )
      }

      const candidates = new Set()
      for (const unit of frozenTouched) {
        for (const sub of unit.subs) {
          if (!sub.disposed) candidates.add(sub)
        }
      }
      const ordered = [...candidates].sort((a, b) => a.seq - b.seq)
      for (const sub of ordered) {
        if (sub.runDepth > 0) continue
        try {
          // Coalesce against the projection captured at the subscriber's last
          // successful execution (transaction entry for auto computeds, the
          // explicit call moment for manually invoked wrappers).
          if (!isSubDirty(sub)) continue
          invokeSubscriber(sub)
        } catch (error) {
          // One failing computation must not block the others; the tracking
          // stack is already restored by runSub's finally.
          errors.push(error)
        }
      }

      commitBucket = null
      bucket = next
    }

    if (rounds >= MAX_COMMIT_ROUNDS && (bucket.touched.size > 0 || bucket.handlerOrder.length > 0)) {
      errors.push(new Error('transaction commit exceeded maximum reactive rounds'))
    }
  } finally {
    commitBucket = previousCommitBucket
  }
  return errors
}

function isThenable(value) {
  return value !== null &&
    (typeof value === 'object' || typeof value === 'function') &&
    typeof value.then === 'function'
}

function toAggregateError(errors, prefix) {
  const detail = errors
    .map(error => (error && typeof error.message === 'string' ? error.message : String(error)))
    .join('; ')
  return new AggregateError(errors, prefix ? `${prefix}: ${detail}` : detail)
}

/**
 * Run a synchronous callback inside one shared transaction boundary.
 * Direct reads see writes immediately; computed re-runs and mutation handlers
 * are coalesced and flushed once at the outermost boundary. Nested calls join
 * the same boundary (no savepoints, no rollback).
 */
export function transaction(fn) {
  if (typeof fn !== 'function') {
    throw new TypeError('transaction() expects a synchronous function')
  }
  if (activeTx) {
    return fn()
  }

  const tx = newBucket()
  activeTx = tx
  let bodyError = null
  let result
  try {
    result = fn()
  } catch (error) {
    bodyError = error
  } finally {
    activeTx = null
  }

  const commitErrors = commitBucketLoop(tx)

  if (bodyError !== null) {
    if (commitErrors.length > 0) {
      throw toAggregateError([bodyError, ...commitErrors], 'transaction callback failed')
    }
    throw bodyError
  }
  if (commitErrors.length > 0) {
    throw toAggregateError(commitErrors)
  }
  if (isThenable(result)) {
    throw new TypeError('transaction callback must be synchronous; a thenable was returned')
  }
  return result
}
