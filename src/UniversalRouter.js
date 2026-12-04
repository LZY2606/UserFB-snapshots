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
import loadNavigation from './loadNavigation'
import { redirect } from './redirect'

class UniversalRouter {
  constructor(routes, options = {}) {
    if (!routes || typeof routes !== 'object') {
      throw new TypeError('Invalid routes')
    }

    this.baseUrl = options.baseUrl || ''
    this.errorHandler = options.errorHandler
    this.resolveRoute = options.resolveRoute || resolveRoute
    this.context = { router: this, ...options.context }
    this.virtualRoot = Array.isArray(routes)
    this.root = this.virtualRoot ? { path: '', children: routes, parent: null } : routes
    this.root.parent = null
  }

  /**
   * Load the page data for `pathname` without running route actions.
   *
   * Resolves the first complete leaf branch in declaration-order DFS and
   * runs each layer's optional async `load(context, params)` outer-to-inner.
   * Returns `{ pathname, matches }` where `matches` is outer-to-inner and each
   * item is `{ route, params, data }` (the constructor-generated virtual
   * root is excluded). A `redirect(to)` returned by a load restarts matching
   * at the normalized destination, reusing the identical parameter prefix.
   */
  load(pathname) {
    return loadNavigation(this, pathname)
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
