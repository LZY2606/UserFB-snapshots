import type { WritableAtom } from '../atom/index.js'
import type { AnyStore } from '../map/index.js'
import type {
  AllPaths,
  BaseDeepMap,
  FromPath,
  FromPathWithIndexSignatureUndefined
} from './path.js'

export {
  AllPaths,
  BaseDeepMap,
  FromPath,
  getPath,
  setByKey,
  setPath
} from './path.js'

export interface PathAdded {
  path: string
  value: unknown
}

export interface PathRemoved {
  path: string
  value: unknown
}

export interface PathChanged {
  oldValue: unknown
  path: string
  value: unknown
}

/**
 * Diff of the matched field set between two store values. Every group is
 * sorted stably by path. A field present with an explicit `undefined` value
 * appears in `added`/`removed`/`changed` like any other value; a missing
 * field only appears in `added` (when it appears) or `removed` (when it
 * disappears). The diff object, its groups and its entries are frozen.
 */
export interface PathDiff {
  added: readonly PathAdded[]
  changed: readonly PathChanged[]
  removed: readonly PathRemoved[]
}

export type PathDiffCallback = (diff: PathDiff) => void

export type DeepMapStore<T extends BaseDeepMap> = {
  /**
   * Subscribe to store changes.
   *
   * In contrast with {@link Store#subscribe} it do not call listener
   * immediately.
   *
   * @param listener Callback with store value and old value.
   * @param changedKey Key that changed, when the notification carries one.
   * @returns Function to remove listener.
   */
  listen(
    listener: (
      value: T,
      oldValue: T | undefined,
      changedKey: AllPaths<T> | undefined
    ) => void
  ): () => void

  /**
   * Low-level method to notify listeners about changes in the store.
   *
   * Can cause unexpected behaviour when combined with frontend frameworks
   * doing equality checks for values, e.g. React.
   */
  notify(oldValue?: T, changedKey?: AllPaths<T>): void

  /**
   * Change key in store value. Copies are made at each level of `key` so that
   * no part of the original object is mutated (but it does not do a full deep
   * copy -- some sub-objects may still be shared between the old value and the
   * new one).
   *
   * ```js
   * $settings.setKey('visuals.theme', 'dark')
   * ```
   *
   * @param key The key name. Attributes can be split with a dot `.` and `[]`.
   * @param value New value.
   */
  setKey: <K extends AllPaths<T>>(
    key: K,
    value: FromPathWithIndexSignatureUndefined<T, K>
  ) => void

  /**
   * Observe the set of deep fields matched by a single pattern.
   *
   * Pattern segments are separated by `.`. A plain segment matches an object
   * key or an array index, `*` matches exactly one level (no recursive
   * wildcards), and `\` escapes `.`, `*` and `\` inside object keys. Invalid
   * patterns throw before any listener is mounted.
   *
   * ```js
   * $store.listenPaths('sections.*.items.*.price', diff => {
   *   console.log(diff.added, diff.removed, diff.changed)
   * })
   * ```
   *
   * The callback receives a frozen `{ added, removed, changed }` diff, each
   * group sorted stably by path. The current match set is emitted as `added`
   * on subscription; both `setKey()` and whole-value `set()` produce later
   * rounds. Calling `setKey()` inside the callback starts a new independent
   * diff round.
   *
   * @param pattern Path pattern with optional single-level `*` wildcards.
   * @param callback Callback with the path diff of the matched set.
   * @returns Function to remove the listener.
   */
  listenPaths(pattern: string, callback: PathDiffCallback): () => void

  /**
   * Subscribe to store changes and call listener immediately.
   *
   * ```
   * import { $settings } from '../store'
   *
   * $settings.subscribe(settings => {
   *   console.log(settings)
   * })
   * ```
   *
   * @param listener Callback with store value and old value.
   * @param changedKey Key that changed, when the notification carries one.
   * @returns Function to remove listener.
   */
  subscribe(
    listener: (
      value: T,
      oldValue: T | undefined,
      changedKey: AllPaths<T> | undefined
    ) => void
  ): () => void
} & Omit<WritableAtom<T>, 'listen' | 'notify' | 'setKey' | 'subscribe'>

/**
 * Create deep map store. Deep map store is a store with an object as store
 * value, that supports fine-grained reactivity for deeply nested properties.
 *
 * @param init Initialize store and return store destructor.
 * @returns The store object with methods to subscribe.
 *
 * @deprecated Use `@nanostores/deepmap`.
 */
export function deepMap<T extends BaseDeepMap>(init?: T): DeepMapStore<T>

/**
 * Subscribe to the set of deep fields of a store matched by a path pattern.
 * Same as {@link DeepMapStore#listenPaths} but as a standalone function.
 *
 * @param store The store to observe.
 * @param pattern Path pattern with optional single-level `*` wildcards.
 * @param callback Callback with the path diff of the matched set.
 * @returns Function to remove the listener.
 */
export function listenPaths<T extends BaseDeepMap>(
  store: DeepMapStore<T>,
  pattern: string,
  callback: PathDiffCallback
): () => void

/**
 * Get a value by key from a store with an object value.
 * Works with `map`, `deepMap`, and `atom`.
 *
 * ```js
 * import { getKey, map } from 'nanostores'
 *
 * const $user = map({ name: 'John', profile: { age: 30 } })
 *
 * // Simple key access
 * getKey($user, 'name') // Returns 'John'
 *
 * // Nested access with dot notation
 * getKey($user, 'profile.age') // Returns 30
 *
 * // Array access
 * const $items = map({ products: ['apple', 'banana'] })
 * getKey($items, 'products[1]') // Returns 'banana'
 * ```
 *
 * @param store The store to get the value from.
 * @param key The key to access. Can be a simple key or a path with dot notation.
 * @returns The value for this key
 *
 * @deprecated Use `@nanostores/deepmap`.
 */
export function getKey<
  T extends Record<string, unknown>,
  K extends AllPaths<T>
>(store: AnyStore<T>, key: K): FromPath<T, K>
