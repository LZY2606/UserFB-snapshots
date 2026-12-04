import { data } from './data.js'
import { createSub, runSub } from './reactive.js'

const { trackerSymbol } = data

/**
 * @typedef {Object} ComputedArguments - Computed Arguments.
 * @property {(fun: () => void) => void} computeAsync -
 *  Will monitor the dependencies of the function passed as an argument. Useful when dealing with asynchronous computations.
 */

/**
 * @typedef {Object} Options - Computed Options.
 * @property {boolean} [autoRun] -
 *  If false, will not run the function argument when calling computed(function).
 *  The computed function must be called **at least once** to calculate its dependencies.
 * @property {() => void} [callback] -
 *  Specify a callback that will be re-runned each time a dependency changes instead of the computed function.
 */

/**
 * Wraps a function and captures observed properties / structural operations
 * accessed during the function execution. When those dependencies change, the
 * function is called to reflect the changes.
 *
 * Dependency sets are replaced only after a successful execution; a throwing
 * run keeps the previous successful dependencies.
 *
 * @param {(args: ComputedArguments) => void} wrappedFunction
 * @param {Options} options
 */
export function computed(wrappedFunction, { autoRun = true, callback, bind } = {}) {
  const sub = createSub()
  sub.callback = typeof callback === 'function' ? callback : null

  const computeAsyncArg = {
    computeAsync(fun) {
      return runSub(sub, () => (bind ? fun.apply(bind) : fun()))
    }
  }

  const wrapper = (...argsList) => {
    // The computeAsync handle is always appended as the last argument,
    // mirroring the historical calling convention.
    const args = argsList.length > 0 ? [...argsList, computeAsyncArg] : [computeAsyncArg]
    return runSub(sub, () => {
      if (bind) return wrappedFunction.apply(bind, args)
      return wrappedFunction(...args)
    })
  }

  sub.wrapper = wrapper
  // Backwards-compatible marker used by dispose() and older tooling.
  wrapper[trackerSymbol] = sub
  wrapper.__disposed = false

  // If autoRun, then call the function at once
  if (autoRun) {
    wrapper()
  }

  return wrapper
}
