// Minimal scope primitives used by the store factories (atom, lifecycle,
// computed, map-creator). The request-facing API and AsyncLocalStorage live
// in ./index.js; keeping them out of this module means importing atom() does
// not pull getStore(), destroyScope() or async-hooks into the smallest
// bundle.

export let scopeOf = Symbol('nanostores.scopeOf')
export let scopeDestroy = Symbol('nanostores.scopeDestroy')

// Synchronous stack of the scope whose factory is currently building (or that
// was entered by runInScope). Store construction is synchronous, so this
// stack cannot be confused by interleaved async tasks; it only tags newly
// created stores and powers currentScope().
let scopeStack = []

/**
 * Tag a store with the scope being built (if any). Called by the store
 * factories (atom, map, computed, ...) so every store created inside a
 * scoped factory is tracked for destroyScope() and same-scope checks.
 *
 * @param store Newly created store.
 */
export let registerStore = store => {
  let scope = scopeStack[scopeStack.length - 1]
  if (scope && !store[scopeOf]) {
    store[scopeOf] = scope
    scope.stores.add(store)
  }
}

/**
 * @returns Scope building a store on this call stack, or null outside any
 *   scope.
 */
export let currentScope = () =>
  scopeStack[scopeStack.length - 1] || null

/**
 * Run a callback with `scope` on the synchronous building stack.
 *
 * @param scope Scope to enter.
 * @param callback Work to run inside the scope.
 * @returns Whatever the callback returns.
 */
export let runWithScope = (scope, callback) => {
  scopeStack.push(scope)
  try {
    return callback()
  } finally {
    scopeStack.pop()
  }
}

/**
 * Scope-aware setTimeout. Stores created inside a scope register their timers
 * on that scope, so destroyScope() can cancel them; a late unmount timer of a
 * destroyed request cannot run against another request’s instance.
 *
 * @param store Store that owns the timer.
 * @param callback Timer callback.
 * @param delay Optional delay in milliseconds.
 * @returns Timer handle.
 */
export let scopeSetTimeout = (store, callback, delay) => {
  let scope = store[scopeOf]
  let timers = scope?.timers
  let timer = setTimeout(() => {
    timers?.delete(timer)
    if (scope?.destroyed) return
    callback()
  }, delay)
  timers?.add(timer)
  return timer
}

/**
 * Cancel a timer scheduled by {@link scopeSetTimeout}.
 *
 * @param store Store that owns the timer.
 * @param timer Timer handle returned by scopeSetTimeout().
 */
export let scopeClearTimeout = (store, timer) => {
  clearTimeout(timer)
  store[scopeOf]?.timers.delete(timer)
}

/**
 * Validate that every store of a computed graph belongs to the same scope.
 * A store already owned by another scope means the graph would leak one
 * request’s state into another; unmarked stores are treated as local stores
 * of the factory currently being built.
 *
 * @param stores Dependency stores of a computed store.
 */
export let assertSameScope = stores => {
  let expected = scopeStack[scopeStack.length - 1]
  let owner
  for (let store of stores) {
    let current = store?.[scopeOf]
    if (!current) continue
    if (!owner) {
      owner = current
    } else if (current !== owner) {
      throw new Error(
        `computed() dependencies must use the same scope, but the graph ` +
          `mixes scopes #${owner.id} and #${current.id}. Resolve every ` +
          'dependency with getStore(factory, scope).'
      )
    }
  }
  if (owner && expected && owner !== expected) {
    throw new Error(
      `computed() dependencies must use the same scope #${expected.id}, ` +
        `but a store of scope #${owner.id} was used. Resolve the ` +
        'dependency with getStore(factory, scope).'
    )
  }
}
