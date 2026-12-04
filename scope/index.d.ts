import type { Atom } from '../atom/index.js'

/**
 * Isolated registry of store instances for one request or one server-rendered
 * page. Created by {@link createScope}, carried explicitly through the request
 * and disposed by {@link destroyScope}.
 */
export interface Scope {
  /** Sequence number used in error messages. */
  readonly id: number
  /** True after {@link destroyScope} ran. */
  readonly destroyed: boolean
}

/**
 * Store factory: the same function builds the store graph inside every scope.
 * It receives the scope so dependencies can be resolved from the same scope.
 */
export type StoreFactory<SomeStore = Atom> = (scope: Scope) => SomeStore

/**
 * Create an isolated registry of store instances for one request (or one
 * server-rendered page). Every {@link getStore} call with this scope resolves
 * the same factory to the same instance; different scopes never share
 * instances, listeners or lazy resources.
 *
 * ```js
 * let scope = createScope()
 * try {
 *   let $user = getStore(createUserStore, scope)
 * } finally {
 *   destroyScope(scope)
 * }
 * ```
 *
 * @returns Scope object meant to be passed explicitly through the request.
 */
export function createScope(): Scope

/**
 * Resolve a store factory inside a scope. The first call runs the factory and
 * memoizes its result; later calls with the same factory and scope return the
 * same instance. The factory receives the scope, so computed dependencies can
 * be built from the very same scope.
 *
 * Inside a factory (or a {@link runInScope} callback) the scope argument can
 * be omitted.
 *
 * @param factory Store factory, e.g. `scope => atom(0)`.
 * @param scope Scope of the current request.
 * @returns Store instance bound to the scope.
 */
export function getStore<SomeStore>(
  factory: StoreFactory<SomeStore>,
  scope?: Scope
): SomeStore

/**
 * @param store Store instance.
 * @returns Scope that owns the store, or null for global stores.
 */
export function getScope(store: object): Scope | null

/**
 * Destroy a scope: clear every timer its stores scheduled (unmount delays,
 * batched recomputes), run the unmount destructors of its lazy stores and
 * release their listeners. A late timer of the destroyed scope can never
 * touch instances of another scope.
 *
 * Calling it twice is a no-op.
 *
 * @param scope Scope to destroy.
 */
export function destroyScope(scope: Scope): void

/**
 * Run a callback with `scope` available through {@link currentScope}. Nested
 * calls are supported: inside the callback currentScope() returns the
 * innermost scope.
 *
 * With AsyncLocalStorage (Node.js) the ambient scope also survives awaited
 * continuations; for portable code keep passing the scope object explicitly
 * to getStore() as well.
 *
 * @param scope Scope to enter.
 * @param callback Work to run inside the scope.
 * @returns Whatever the callback returns.
 */
export function runInScope<T>(scope: Scope, callback: () => T): T

/**
 * @returns Scope entered by runInScope() or building a store on this call
 *   stack (or in the AsyncLocalStorage context), or null outside any scope.
 */
export function currentScope(): Scope | null

/**
 * Internal symbols used by the store factories; not part of the documented
 * public API.
 */
export const scopeOf: unique symbol
export const scopeDestroy: unique symbol
