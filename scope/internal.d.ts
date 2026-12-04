import type { Atom } from '../atom/index.js'
import type { Scope } from './index.js'

/**
 * Internal scope symbols shared by the store factories; not part of the
 * documented public API.
 */
export const scopeOf: unique symbol
export const scopeDestroy: unique symbol

/**
 * Tag a newly created store with the scope currently building, if any.
 *
 * @param store Newly created store.
 */
export function registerStore(store: Atom): void

/**
 * @returns Scope entered by runInScope()/building a store on this call
 *   stack, or null outside any scope.
 */
export function currentScope(): Scope | null

/**
 * Run a callback with `scope` on the building stack (and in the
 * AsyncLocalStorage context when available).
 *
 * @param scope Scope to enter.
 * @param callback Work to run inside the scope.
 * @returns Whatever the callback returns.
 */
export function runWithScope<T>(scope: Scope, callback: () => T): T

/**
 * Scope-aware setTimeout; the timer is registered on the store’s scope so
 * destroyScope() can cancel it.
 *
 * @param store Store that owns the timer.
 * @param callback Timer callback.
 * @param delay Optional delay in milliseconds.
 * @returns Timer handle.
 */
export function scopeSetTimeout(
  store: Atom,
  callback: () => void,
  delay?: number
): ReturnType<typeof setTimeout>

/**
 * Cancel a timer scheduled by {@link scopeSetTimeout}.
 *
 * @param store Store that owns the timer.
 * @param timer Timer handle.
 */
export function scopeClearTimeout(store: Atom, timer: unknown): void

/**
 * Validate that every dependency store of a computed graph belongs to the
 * same scope.
 *
 * @param stores Dependency stores.
 */
export function assertSameScope(stores: Atom[]): void
