const EMPTY = []

// The action state lives on the same global object as the Nano Stores epoch.
// This keeps action ids and observers shared when Nano Stores is loaded more
// than once (for instance, when different bundles include their own copy).
const sharedGlobal = (globalThis.nanostoresGlobal ||= { epoch: 0 })

let createState = () => ({
  byId: new Map(),
  current: EMPTY,
  delivering: false,
  executing: null,
  idleCheck: () => true,
  nextId: 0,
  observers: [],
  pending: []
})

export const actionState = (sharedGlobal.actionState ||= createState())

export function registerIdleCheck(check) {
  actionState.idleCheck = check
}

export function currentCauses() {
  return actionState.current
}

export function runWithCauses(causes, fn) {
  let previous = actionState.current
  actionState.current = causes == null ? EMPTY : causes
  try {
    return fn()
  } finally {
    actionState.current = previous
  }
}

function hasCauses(causes) {
  if (!causes) return false
  return Array.isArray(causes) ? causes.length > 0 : causes.size > 0
}

export function noteStoreChange(store, before) {
  let causes = actionState.current
  if (!hasCauses(causes)) return
  for (let id of causes) {
    let frame = actionState.byId.get(id)
    if (!frame) continue
    let change = frame.changes.get(store)
    if (!change) {
      change = { before, causes: new Set(), store }
      frame.changes.set(store, change)
    }
    for (let cause of causes) change.causes.add(cause)
  }
}

let isThenable = value =>
  value != null &&
  (typeof value === 'object' || typeof value === 'function') &&
  typeof value.then === 'function'

let invoke = fn => {
  let result = fn()
  if (isThenable(result)) {
    throw new TypeError('runAction() supports only synchronous callbacks')
  }
  return result
}

let buildRecord = frame => {
  let changes = []
  for (let change of frame.changes.values()) {
    let after = change.store.value
    if (!Object.is(change.before, after)) {
      let causes = [...change.causes].sort((a, b) => a - b)
      changes.push({
        after,
        before: change.before,
        causes,
        store: change.store
      })
    }
  }
  let record = {
    changes,
    id: frame.id,
    label: frame.label,
    status: frame.status
  }
  if (frame.status === 'threw') record.error = frame.error
  return record
}

let deliver = records => {
  let state = actionState
  state.delivering = true
  try {
    let observers = state.observers.slice()
    for (let record of records) {
      for (let observer of observers) {
        if (!observer.active) continue
        try {
          observer.callback(record)
        } catch (error) {
          if (observer.onError) {
            try {
              observer.onError(error)
            } catch {
              // An observer's error handler must not replace the action result
              // or stop the following observers and rounds.
            }
          }
        }
      }
    }
  } finally {
    state.delivering = false
  }
}

export function settleIfIdle() {
  let state = actionState
  if (state.delivering || state.executing) return
  if (!state.idleCheck()) return

  let completed = state.pending.filter(frame => !frame.running)
  state.pending = state.pending.filter(frame => frame.running)
  if (completed.length === 0) return
  completed.sort((a, b) => a.order - b.order)

  let records = []
  for (let frame of completed) {
    frame.settled = true
    state.byId.delete(frame.id)
    records.push(buildRecord(frame))
  }

  deliver(records)

  // Actions started inside observers wait for the next round and must not
  // change the records that were just fixed.
  settleIfIdle()
}

export function runAction(label, fn) {
  let state = actionState

  if (state.executing) return invoke(fn)

  let frame = {
    changes: new Map(),
    error: undefined,
    id: ++state.nextId,
    label,
    order: state.nextId,
    running: true,
    settled: false,
    status: undefined
  }
  state.pending.push(frame)
  state.byId.set(frame.id, frame)

  let previous = state.current
  state.executing = frame
  state.current = [frame.id]

  let error
  let result
  let threw = false
  try {
    result = invoke(fn)
  } catch (e) {
    error = e
    threw = true
  } finally {
    state.executing = null
    state.current = previous
  }

  frame.running = false
  if (threw) {
    frame.error = error
    frame.status = 'threw'
  } else {
    frame.status = 'returned'
  }

  settleIfIdle()

  if (threw) throw error
  return result
}

export function onAction(callback, options = {}) {
  let observer = {
    active: true,
    callback,
    onError: options.onError
  }
  actionState.observers.push(observer)

  return () => {
    if (!observer.active) return
    observer.active = false
    let index = actionState.observers.indexOf(observer)
    if (index !== -1) actionState.observers.splice(index, 1)
  }
}
