import { snapshot, subscribe } from '../../vanilla.ts'
import type { Snapshot } from '../../vanilla.ts'

/** Snapshots of the root proxies, in the order of the roots array */
export type ViewGroupSnapshots<R extends readonly object[]> = {
  [K in keyof R]: Snapshot<R[K]>
}

/** A derived view that can be used directly with useSyncExternalStore */
export type ViewGroupView<T> = {
  getSnapshot: () => T
  subscribe: (notify: () => void) => () => void
  dispose: () => void
}

/** A group of views published atomically from the same root snapshots */
export type ViewGroup<R extends readonly object[]> = {
  view: <T>(
    select: (snapshots: ViewGroupSnapshots<R>) => T,
    isEqual?: (a: T, b: T) => boolean,
  ) => ViewGroupView<T>
  hold: () => () => void
  flush: () => void
  dispose: () => void
}

/** Options for createViewGroup */
export type ViewGroupOptions = {
  onError?: (error: unknown) => void
}

/**
 * createViewGroup
 *
 * The createViewGroup utility derives any number of views from a shared set of
 * root proxies and publishes them atomically. All views of a group are
 * re-evaluated from one consistent set of root snapshots and their results are
 * replaced together before any listener is notified, so readers always observe
 * a complete published round.
 *
 * @example
 * import { proxy } from 'valtio'
 * import { createViewGroup } from 'valtio/utils'
 * const group = createViewGroup([editorState, canvasState])
 * const themeView = group.view(([editor]) => editor.theme)
 * const zoomView = group.view(([, canvas]) => canvas.zoom)
 */
export function createViewGroup<R extends readonly object[]>(
  roots: R,
  options?: ViewGroupOptions,
): ViewGroup<R> {
  if (!Array.isArray(roots) || roots.length === 0) {
    throw new Error('createViewGroup requires a non-empty roots array')
  }
  type Snapshots = ViewGroupSnapshots<R>
  type ViewEntry = {
    select: (snapshots: Snapshots) => unknown
    isEqual: (a: unknown, b: unknown) => boolean
    value: unknown
    listeners: Set<() => void>
    disposed: boolean
  }
  const onError = options?.onError
  const reportError = (error: unknown) => {
    if (onError) {
      try {
        onError(error)
      } catch {
        // ignore secondary errors thrown by the error handler itself
      }
    } else {
      console.error(error)
    }
  }
  const views: ViewEntry[] = []
  let publishedSnapshots = roots.map((root) => snapshot(root)) as Snapshots
  let disposed = false
  let holdCount = 0
  let pending = false
  let delivering = false
  let scheduledToken: object | undefined
  const publish = (inSync: boolean) => {
    if (disposed || holdCount > 0 || delivering || !pending) {
      return
    }
    // take one consistent set of root snapshots for the whole round
    const nextSnapshots = roots.map((root) => snapshot(root)) as Snapshots
    const changed: [entry: ViewEntry, value: unknown][] = []
    try {
      views.forEach((entry) => {
        if (entry.disposed) {
          return
        }
        const nextValue = entry.select(nextSnapshots)
        if (!entry.isEqual(entry.value, nextValue)) {
          changed.push([entry, nextValue])
        }
      })
    } catch (error) {
      // A failed round publishes nothing and keeps the previous results.
      // It is retried on the next source change, release or explicit flush.
      if (inSync) {
        throw error
      }
      reportError(error)
      return
    }
    pending = false
    publishedSnapshots = nextSnapshots
    // replace all results together before notifying anyone
    changed.forEach(([entry, value]) => {
      entry.value = value
    })
    delivering = true
    let notifyError: unknown
    let hasNotifyError = false
    try {
      changed.forEach(([entry]) => {
        if (disposed || entry.disposed) {
          return
        }
        ;[...entry.listeners].forEach((listener) => {
          if (disposed || entry.disposed || !entry.listeners.has(listener)) {
            return
          }
          try {
            listener()
          } catch (error) {
            if (!hasNotifyError) {
              hasNotifyError = true
              notifyError = error
            }
          }
        })
      })
    } finally {
      delivering = false
    }
    if (hasNotifyError) {
      reportError(notifyError)
    }
  }
  const scheduleFlush = () => {
    pending = true
    if (disposed || scheduledToken) {
      return
    }
    const token = {}
    scheduledToken = token
    Promise.resolve().then(() => {
      if (scheduledToken !== token) {
        // cancelled by a synchronous flush or by dispose
        return
      }
      scheduledToken = undefined
      publish(false)
    })
  }
  const uniqueRoots = [...new Set(roots)]
  const unsubscribes = uniqueRoots.map((root) =>
    subscribe(root, scheduleFlush, true),
  )
  const view = <T>(
    select: (snapshots: Snapshots) => T,
    isEqual: (a: T, b: T) => boolean = Object.is,
  ): ViewGroupView<T> => {
    if (disposed) {
      throw new Error('view group is disposed')
    }
    const entry: ViewEntry = {
      select: select as ViewEntry['select'],
      isEqual: isEqual as ViewEntry['isEqual'],
      // computed synchronously from the published root snapshots
      value: select(publishedSnapshots),
      listeners: new Set(),
      disposed: false,
    }
    views.push(entry)
    return {
      getSnapshot: () => entry.value as T,
      subscribe: (notify) => {
        if (disposed || entry.disposed) {
          return () => {}
        }
        entry.listeners.add(notify)
        return () => {
          entry.listeners.delete(notify)
        }
      },
      dispose: () => {
        entry.disposed = true
        entry.listeners.clear()
      },
    }
  }
  const hold = (): (() => void) => {
    if (disposed) {
      throw new Error('view group is disposed')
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
      if (holdCount === 0 && pending) {
        // a single flush that jumps straight to the latest state
        scheduleFlush()
      }
    }
  }
  const flush = () => {
    if (disposed) {
      return
    }
    if (delivering) {
      // never publish nested inside a delivery; schedule the next round
      scheduleFlush()
      return
    }
    if (holdCount > 0) {
      // only mark while held
      pending = true
      return
    }
    // cancel a stale microtask so it cannot publish again afterwards
    scheduledToken = undefined
    pending = true
    publish(true)
  }
  const dispose = () => {
    if (disposed) {
      return
    }
    disposed = true
    scheduledToken = undefined
    pending = false
    holdCount = 0
    unsubscribes.forEach((unsubscribe) => unsubscribe())
    views.forEach((entry) => {
      entry.disposed = true
      entry.listeners.clear()
    })
  }
  return { view, hold, flush, dispose }
}
