import type { AnyStore, StoreValue } from '../map/index.js'

/**
 * A net change of one store caused by an action.
 */
export interface ActionChange<StoreType extends AnyStore = AnyStore> {
  /**
   * Store value when the action settled.
   */
  after: StoreValue<StoreType>
  /**
   * Store value before this action first changed the store.
   */
  before: StoreValue<StoreType> | undefined
  /**
   * IDs of the actions whose attribution chain caused this change, sorted
   * ascending and without duplicates.
   */
  causes: number[]
  /**
   * The changed store.
   */
  store: StoreType
}

/**
 * One `runAction()` call.
 */
export interface ActionRecord {
  /**
   * Net store changes in the order in which the action first changed each
   * store. Changes with `Object.is(before, after)` are omitted.
   */
  changes: ActionChange[]
  /**
   * Original error when `status` is `'threw'`.
   */
  error?: unknown
  /**
   * Unique action ID.
   */
  id: number
  /**
   * Action label passed to `runAction()`.
   */
  label: string
  /**
   * Action outcome. A thenable returned by the action is recorded as `'threw'`
   * with a `TypeError`.
   */
  status: 'returned' | 'threw'
}

/**
 * Options for `onAction()`.
 */
export interface ActionObserverOptions {
  /**
   * Called when the observer callback throws. Errors thrown here are ignored.
   */
  onError?: (error: unknown) => void
}

/**
 * Run a synchronous UI action and attribute store changes to it.
 *
 * ```ts
 * import { runAction } from 'nanostores'
 *
 * runAction('toggle-theme', () => {
 *   $theme.set($theme.get() === 'dark' ? 'light' : 'dark')
 * })
 * ```
 *
 * Nested `runAction()` calls join the outermost action and produce a single
 * record. The action is settled only after the current notification queue is
 * drained, so synchronous derived writes of computed stores and listeners are
 * attributed to it as well. Actions are not rolled back.
 *
 * @param label Human-readable action name.
 * @param fn Synchronous callback. Returning a thenable throws a `TypeError`.
 * @returns The callback's return value.
 */
export function runAction<Value>(label: string, fn: () => Value): Value

/**
 * Observe settled actions in the order they were created.
 *
 * Observers receive a fixed record after the full notification round finished.
 * Actions started inside the callback are delivered in the next round. The
 * returned function unsubscribes the observer and can be called repeatedly.
 *
 * @param callback Receives each settled action record.
 * @param options Optional observer error handler.
 * @returns Function to remove the observer.
 */
export function onAction(
  callback: (record: ActionRecord) => void,
  options?: ActionObserverOptions
): () => void
