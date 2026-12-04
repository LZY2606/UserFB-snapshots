import { data } from './data.js'
import { disposeSub } from './reactive.js'

/**
 * Will remove the computed function from the reactive dependency sets
 * allowing garbage collection.
 *
 * @param {Function} computedFunction
 */
export function dispose(computedFunction) {
  const sub = computedFunction[data.trackerSymbol]
  if (sub && typeof sub === 'object') {
    disposeSub(sub)
  }
  computedFunction[data.trackerSymbol] = null
  return computedFunction.__disposed = true
}
