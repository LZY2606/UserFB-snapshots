import {
  snapshot,
  subscribe,
  unstable_getInternalStates,
} from '../../vanilla.ts'
import type { Snapshot } from '../../vanilla.ts'

type AnyObject = object

/** Options for {@link createViewGroup} */
export type ViewGroupOptions = {
  /**
   * Called when a scheduled (microtask) refresh fails. Synchronous
   * `flush()` calls throw the original error instead.
   */
  onError?: (error: unknown) => void
}

/** Snapshots of the group roots, in the order the roots were supplied */
export type RootSnapshots<R extends readonly AnyObject[]> = {
  [K in keyof R]: Snapshot<R[K]>
}

/** A view derived from a group's published root snapshots */
export type View<T> = {
  /** The last published value. Never catches up with source state on its own. */
  getSnapshot: () => T
  /** Subscribe to published value changes. Returns an idempotent unbind. */
  subscribe: (notify: () => void) => () => void
  /** Stops future updates/notifications; the last value is kept. */
  dispose: () => void
}

/** A group of proxies that publishes all derived views together */
export type ViewGroup<R extends readonly AnyObject[]> = {
  view: <T>(
    select: (roots: RootSnapshots<R>) => T,
    isEqual?: (a: T, b: T) => boolean,
  ) => View<T>
  /**
   * Pauses publication. The returned release is idempotent. Publication
   * resumes only after every outstanding hold has been released.
   */
  hold: () => () => void
  /** Publishes pending changes synchronously unless paused or delivering. */
  flush: () => void
  /** Disposes the whole group and all of its views. */
  dispose: () => void
}

type ViewImpl<T = any> = {
  select: (roots: any) => T
  isEqual: (a: T, b: T) => boolean
  value: T
  listeners: Set<() => void>
  disposed: boolean
}

const isObject = (x: unknown): x is AnyObject =>
  typeof x === 'object' && x !== null

/**
 * Creates a group of proxy roots whose derived views are refreshed and
 * published in a single batch.
 *
 * Source changes made in one synchronous call stack are combined into one
 * microtask refresh. A refresh takes snapshots of every root once, evaluates
 * every live view from that single input set, commits all results together,
 * and only then notifies changed views in registration order.
 */
export function createViewGroup<R extends readonly AnyObject[]>(
  roots: R,
  options?: ViewGroupOptions,
): ViewGroup<R> {
  if (!Array.isArray(roots) || roots.length === 0) {
    throw new TypeError('createViewGroup requires a non-empty array of roots')
  }
  const { proxyStateMap } = unstable_getInternalStates()
  for (const root of roots) {
    if (!isObject(root) || !proxyStateMap.has(root)) {
      throw new TypeError('createViewGroup roots must be proxy objects')
    }
  }

  const onError = options?.onError
  const rootList = roots as readonly AnyObject[]
  let publishedRootSnapshots: unknown[] = rootList.map((root) => snapshot(root))

  let disposed = false
  let holdCount = 0
  let needsRefresh = false
  let failed = false
  let scheduled = false
  let delivering = false

  const views = new Set<ViewImpl>()

  const reportError = (error: unknown): void => {
    try {
      if (onError) {
        onError(error)
      } else {
        console.error(error)
      }
    } catch {
      // an error thrown by onError itself is ignored
    }
  }

  const schedule = (): void => {
    if (scheduled) {
      return
    }
    scheduled = true
    Promise.resolve().then(runScheduled)
  }

  const runScheduled = (): void => {
    scheduled = false
    if (disposed || holdCount > 0 || delivering) {
      // Pending state is kept (except after disposal) so a later release or
      // flush can still publish the latest state.
      return
    }
    if (!needsRefresh) {
      return
    }
    needsRefresh = false
    try {
      const notifyErrors = performRefresh()
      failed = false
      notifyErrors.forEach((error) => reportError(error))
    } catch (error) {
      failed = true
      reportError(error)
    }
  }

  const markDirty = (): void => {
    if (disposed) {
      return
    }
    needsRefresh = true
    if (holdCount > 0) {
      return
    }
    schedule()
  }

  const performRefresh = (): unknown[] => {
    // One snapshot set for the whole round. Valtio keeps structural sharing
    // and ref semantics, so this does not deep-copy the source graph.
    const nextRootSnapshots = rootList.map((root) => snapshot(root))

    // Evaluate every live view before committing anything, so a throwing
    // selector or comparator leaves the previous published round intact.
    const computed: Array<[ViewImpl, unknown]> = []
    for (const view of views) {
      if (view.disposed) {
        continue
      }
      computed.push([view, view.select(nextRootSnapshots)])
    }

    const changed: Array<[ViewImpl, unknown]> = []
    for (const [view, nextValue] of computed) {
      if (!view.isEqual(view.value, nextValue)) {
        changed.push([view, nextValue])
      }
    }

    // Commit the whole round: root snapshots and all view results.
    publishedRootSnapshots = nextRootSnapshots
    for (const [view, nextValue] of changed) {
      view.value = nextValue
    }
    failed = false

    // Notify in view registration order. Everything is already committed,
    // so reading another view from a listener observes this round.
    delivering = true
    const notifyErrors: unknown[] = []
    try {
      for (const [view] of changed) {
        if (disposed) {
          break
        }
        if (view.disposed) {
          continue
        }
        const listeners = Array.from(view.listeners)
        for (const notify of listeners) {
          if (disposed || view.disposed) {
            break
          }
          if (!view.listeners.has(notify)) {
            // unsubscribed earlier in this delivery
            continue
          }
          try {
            notify()
          } catch (error) {
            // The round is already published; keep going and report later.
            notifyErrors.push(error)
          }
        }
      }
    } finally {
      delivering = false
    }
    return notifyErrors
  }

  const createView = <T>(
    select: (roots: RootSnapshots<R>) => T,
    isEqual: (a: T, b: T) => boolean = Object.is,
  ): View<T> => {
    if (disposed) {
      throw new Error('createViewGroup: group is disposed')
    }
    if (typeof select !== 'function') {
      throw new TypeError('createViewGroup: select must be a function')
    }
    if (typeof isEqual !== 'function') {
      throw new TypeError('createViewGroup: isEqual must be a function')
    }
    // Initial value comes from the published root snapshots only, never
    // from the current source state.
    const value = select(publishedRootSnapshots as RootSnapshots<R>)
    const view: ViewImpl<T> = {
      select: select as (roots: any) => T,
      isEqual,
      value,
      listeners: new Set(),
      disposed: false,
    }
    views.add(view)
    return {
      getSnapshot: () => view.value,
      subscribe: (notify) => {
        if (view.disposed || disposed) {
          return () => {}
        }
        view.listeners.add(notify)
        let active = true
        return () => {
          if (!active) {
            return
          }
          active = false
          view.listeners.delete(notify)
        }
      },
      dispose: () => {
        if (view.disposed) {
          return
        }
        view.disposed = true
        views.delete(view)
        view.listeners.clear()
      },
    }
  }

  const hold = (): (() => void) => {
    if (disposed) {
      throw new Error('createViewGroup: group is disposed')
    }
    holdCount += 1
    let released = false
    return () => {
      if (released) {
        return
      }
      released = true
      if (disposed) {
        return
      }
      holdCount -= 1
      if (holdCount > 0) {
        return
      }
      if (failed) {
        // A release is an explicit retry point after a failed round.
        needsRefresh = true
      }
      if (needsRefresh) {
        // Only schedule once for the final release.
        schedule()
      }
    }
  }

  const flush = (): void => {
    if (disposed || delivering) {
      // Never publish nested inside a delivery; the scheduled next round,
      // if any, handles changes made by callbacks.
      return
    }
    if (holdCount > 0) {
      needsRefresh = true
      return
    }
    if (!needsRefresh && !failed) {
      return
    }
    needsRefresh = false
    let notifyErrors: unknown[]
    try {
      notifyErrors = performRefresh()
      failed = false
    } catch (error) {
      failed = true
      throw error
    }
    // The round is already published; notify errors go through the same
    // reporting channel as scheduled refreshes instead of being thrown.
    notifyErrors.forEach((error) => reportError(error))
  }

  // Subscribe only once per unique root. Duplicate roots or roots sharing a
  // sub-proxy therefore cannot cause duplicate publications.
  const rootUnsubs = [...new Set(rootList)].map((root) =>
    subscribe(root, markDirty, true),
  )

  const dispose = (): void => {
    if (disposed) {
      return
    }
    disposed = true
    needsRefresh = false
    failed = false
    holdCount = 0
    rootUnsubs.forEach((unsubscribe) => unsubscribe())
    rootUnsubs.length = 0
    views.forEach((view) => {
      view.disposed = true
      view.listeners.clear()
    })
    views.clear()
  }

  return {
    view: createView,
    hold,
    flush,
    dispose,
  }
}
