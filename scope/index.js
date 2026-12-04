// Request-scoped store instances.
//
// A scope is an explicit object: stores are never resolved through a mutable
// global “current scope”. Application code carries the scope object through
// every async task and calls getStore(factory, scope), so interleaved
// requests and nested promises always observe their own instances even when
// their microtasks run in between another request’s work.
//
// The same store factory builds the graph in every scope; each scope memoizes
// the factory result, so onMount closures, computed dependencies and lazy
// resources belong to exactly one request.

import {
  currentScope as syncScope,
  runWithScope,
  scopeDestroy,
  scopeOf
} from './internal.js'

export { scopeDestroy, scopeOf }

// AsyncLocalStorage keeps the ambient scope across awaited continuations.
// Node.js exposes it through node:async_hooks (not globalThis); the specifier
// is a template so browser bundlers never resolve the Node built-in. This
// module is only loaded when the scope API is imported, so atom()-only
// bundles tree-shake it (and the async-hooks import) away.
let ambientStorage = globalThis.AsyncLocalStorage
  ? new globalThis.AsyncLocalStorage()
  : null
if (!ambientStorage && typeof process !== 'undefined' && process.versions?.node) {
  try {
    let asyncHooks = await import(`node:async_hooks`)
    if (asyncHooks.AsyncLocalStorage) {
      ambientStorage = new asyncHooks.AsyncLocalStorage()
    }
  } catch {}
}

// Pick the ambient runner once at module load. Runtimes without
// AsyncLocalStorage (browsers) simply use the synchronous stack.
let runAmbient = ambientStorage
  ? (scope, callback) =>
      ambientStorage.run(scope, () => runWithScope(scope, callback))
  : runWithScope
let readAmbient = ambientStorage
  ? () => ambientStorage.getStore()
  : () => null

let scopes = new WeakSet()
let scopeSequence = 0

let nameOf = factory => factory.name || '(anonymous factory)'

/**
 * Create an isolated registry of store instances for one request (or one
 * server-rendered page). Every getStore() call with this scope resolves the
 * same factory to the same instance; different scopes never share instances,
 * listeners or lazy resources.
 *
 * @returns Scope object meant to be passed explicitly through the request.
 */
export let createScope = () => {
  let scope = {
    creating: new Set(),
    creationStack: [],
    destroyed: false,
    id: ++scopeSequence,
    instances: new Map(),
    stores: new Set(),
    timers: new Set()
  }
  scopes.add(scope)
  return scope
}

let assertScope = scope => {
  if (!scopes.has(scope)) {
    throw new Error(
      'Expected a scope created by createScope(). ' +
        'Pass the same scope object to every getStore() call of the request.'
    )
  }
}

let assertAlive = scope => {
  if (scope.destroyed) {
    throw new Error(
      `Cannot resolve a store in destroyed scope #${scope.id}. ` +
        'Create a new scope with createScope() for the next request.'
    )
  }
}

let resolveStore = (factory, scope) => {
  if (scope.creating.has(factory)) {
    let chain = scope.creationStack.map(nameOf).join(' -> ')
    throw new Error(
      `Circular store creation in scope #${scope.id}: ` +
        `${chain} -> ${nameOf(factory)}. Break the dependency cycle ` +
        'between the store factories.'
    )
  }

  scope.creating.add(factory)
  scope.creationStack.push(factory)
  try {
    return runWithScope(scope, () => factory(scope))
  } finally {
    scope.creationStack.pop()
    scope.creating.delete(factory)
  }
}

/**
 * Resolve a store factory inside a scope. The first call runs the factory and
 * memoizes its result; later calls with the same factory and scope return the
 * same instance. The factory receives the scope, so it can build computed
 * dependencies from the very same scope.
 *
 * Inside a factory (or runInScope callback) the scope argument can be
 * omitted: the building scope is used.
 *
 * @param factory Store factory, e.g. `scope => atom(0)`.
 * @param scope Scope of the current request.
 * @returns Store instance bound to the scope.
 */
export let getStore = (factory, scope = currentScope()) => {
  if (typeof factory !== 'function') {
    throw new Error(
      'getStore() expects a store factory function. ' +
        'Wrap the store creation, e.g. getStore(() => atom(0), scope).'
    )
  }
  if (!scope) {
    throw new Error(
      'No scope was passed to getStore() and no scope is active. ' +
        'Create one with createScope(), or run the code in runInScope().'
    )
  }
  assertScope(scope)
  assertAlive(scope)

  let instance = scope.instances.get(factory)
  if (instance) return instance

  instance = resolveStore(factory, scope)
  if (instance && typeof instance === 'object' && !instance[scopeOf]) {
    // Atoms tag themselves through registerStore() while the factory runs;
    // plain objects (e.g. lazy resources) are tagged here.
    instance[scopeOf] = scope
    scope.stores.add(instance)
  }
  scope.instances.set(factory, instance)
  return instance
}

/**
 * @param store Store instance.
 * @returns Scope that owns the store, or null for global stores.
 */
export let getScope = store => store?.[scopeOf] || null

/**
 * Destroy a scope: clear every timer its stores scheduled (unmount delays,
 * batched recomputes), run the unmount destructors of its lazy stores and
 * release their listeners. Timers of the destroyed scope can never touch
 * instances of another scope.
 *
 * Calling it twice is a no-op.
 *
 * @param scope Scope to destroy.
 */
export let destroyScope = scope => {
  assertScope(scope)
  if (scope.destroyed) return

  scope.destroyed = true
  for (let timer of scope.timers) clearTimeout(timer)
  scope.timers.clear()

  for (let store of scope.stores) {
    store[scopeDestroy]?.()
  }
  // off() of a mounted store schedules one more unmount timer.
  for (let timer of scope.timers) clearTimeout(timer)
  scope.timers.clear()

  scope.stores.clear()
  scope.instances.clear()
  scope.creating.clear()
  scope.creationStack.length = 0
}

/**
 * Run a callback with `scope` available through currentScope(). Nested calls
 * are supported: inside the callback currentScope() returns the innermost
 * scope. With AsyncLocalStorage (Node.js) the ambient scope also survives
 * awaited continuations; for portable code keep passing the scope object
 * explicitly to getStore() as well.
 *
 * @param scope Scope to enter.
 * @param callback Work to run inside the scope.
 * @returns Whatever the callback returns.
 */
export let runInScope = (scope, callback) => {
  assertScope(scope)
  assertAlive(scope)
  return runAmbient(scope, callback)
}

/**
 * @returns Scope entered by runInScope() or building a store on this call
 *   stack (or in the AsyncLocalStorage context), or null outside any scope.
 */
export function currentScope() {
  return readAmbient() || syncScope()
}
