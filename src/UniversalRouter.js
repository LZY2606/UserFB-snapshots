/**
 * Universal Router (https://www.kriasoft.com/universal-router/)
 *
 * Copyright (c) 2015-present Kriasoft.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE.txt file in the root directory of this source tree.
 */

import pathToRegexp from 'path-to-regexp'
import matchRoute from './matchRoute'
import resolveRoute from './resolveRoute'
import isChildRoute from './isChildRoute'
import loadNavigation, { redirect } from './loadNavigation'

class UniversalRouter {
  constructor(routes, options = {}) {
    if (!routes || typeof routes !== 'object') {
      throw new TypeError('Invalid routes')
    }

    this.baseUrl = options.baseUrl || ''
    this.errorHandler = options.errorHandler
    this.resolveRoute = options.resolveRoute || resolveRoute
    this.context = { router: this, ...options.context }
    this.root = Array.isArray(routes) ? { path: '', children: routes, parent: null } : routes
    this.root.parent = null
    // Routes actually declared by the caller; the array form gets a
    // constructor-generated virtual root (`this.root`) that is never part
    // of `load()` matches.
    this.topLevelRoutes = Array.isArray(routes) ? routes : [routes]
  }

  /**
   * Resolve page data for a pathname without invoking any `action`.
   * Returns `{ pathname, matches }`; see loadNavigation for the full contract
   * (async `load` hooks, async `children` factories and `redirect()`).
   */
  load(pathnameOrContext) {
    return loadNavigation(this, pathnameOrContext)
  }

  resolve(pathnameOrContext) {
    const context = {
      ...this.context,
      ...(typeof pathnameOrContext === 'string'
        ? { pathname: pathnameOrContext }
        : pathnameOrContext),
    }
    const match = matchRoute(
      this.root,
      this.baseUrl,
      context.pathname.substr(this.baseUrl.length),
      [],
      null,
    )
    const resolve = this.resolveRoute
    let matches = null
    let nextMatches = null
    let currentContext = context

    function next(resume, parent = matches.value.route, prevResult) {
      const routeToSkip = prevResult === null && !matches.done && matches.value.route
      matches = nextMatches || match.next(routeToSkip)
      nextMatches = null

      if (!resume) {
        if (matches.done || !isChildRoute(parent, matches.value.route)) {
          nextMatches = matches
          return Promise.resolve(null)
        }
      }

      if (matches.done) {
        const error = new Error('Route not found')
        error.status = 404
        return Promise.reject(error)
      }

      currentContext = { ...context, ...matches.value }

      return Promise.resolve(resolve(currentContext, matches.value.params)).then((result) => {
        if (result !== null && result !== undefined) {
          return result
        }
        return next(resume, parent, result)
      })
    }

    context.next = next

    return Promise.resolve()
      .then(() => next(true, this.root))
      .catch((error) => {
        if (this.errorHandler) {
          return this.errorHandler(error, currentContext)
        }
        throw error
      })
  }
}

UniversalRouter.pathToRegexp = pathToRegexp
UniversalRouter.redirect = redirect

export { redirect }
export default UniversalRouter
