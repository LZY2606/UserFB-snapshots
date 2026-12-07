/**
 * Data-first navigation entry point for Universal Router.
 *
 * `load(pathname)` resolves the route chain for a pathname and runs each
 * matched route's async `load(context, params)` hook (without ever calling
 * `action`). It returns `{ pathname, matches }`, where `matches` is ordered
 * from the outermost route to the innermost leaf and every item is
 * `{ route, params, data }`.
 *
 * Redirects are produced by returning the value created with `redirect(to)`
 * from a `load` hook. Redirects are re-matched, while a continuous ancestor
 * prefix whose route identities and merged params are unchanged reuses the
 * already resolved `data` and lazily resolved `children` of that prefix.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE.txt file in the root directory of this source tree.
 */

import matchPath from './matchPath.js'

const REDIRECT_BRAND = Symbol('universal-router.redirect')

const MAX_REDIRECTS = 16

/**
 * Create a redirect marker. Only a value created by this function and
 * returned from a route `load` hook changes the navigation destination;
 * ordinary data objects that happen to have a `to` field are treated as data.
 */
export function redirect(to) {
  return { [REDIRECT_BRAND]: true, to }
}

function isRedirect(value) {
  return value !== null && typeof value === 'object' && value[REDIRECT_BRAND] === true
}

const SCHEME_PATTERN = /^[a-z][a-z0-9+.-]*:/i

function assertRedirectTarget(to) {
  if (typeof to !== 'string' || to.length === 0) {
    throw new TypeError('redirect(to) expects a non-empty path string')
  }
  if (SCHEME_PATTERN.test(to)) {
    const error = new Error(`Redirect target must not be a protocol address: ${to}`)
    error.code = 'REDIRECT_INVALID_TARGET'
    throw error
  }
  if (to.indexOf('?') !== -1 || to.indexOf('#') !== -1) {
    const error = new Error(`Redirect target must not include a query string or fragment: ${to}`)
    error.code = 'REDIRECT_INVALID_TARGET'
    throw error
  }
}

/**
 * Resolve a reference against a directory and remove `.`/`..` segments
 * (RFC 3986 remove-dot-segments style). Percent-encoded octets are left
 * untouched so percent-encoding is preserved.
 */
function normalizePath(path) {
  const trailingSlash = path.charAt(path.length - 1) === '/'
  const segments = path.split('/')
  const stack = []
  for (let i = 0; i < segments.length; i++) {
    const segment = segments[i]
    if (segment === '' || segment === '.') {
      continue
    }
    if (segment === '..') {
      stack.pop()
      continue
    }
    stack.push(segment)
  }
  let result = `/${stack.join('/')}`
  if (trailingSlash && stack.length > 0) {
    result += '/'
  }
  return result
}

/**
 * Resolve a redirect target. Absolute targets (leading `/`) are matched from
 * the route-tree root. Relative targets are resolved against the matched
 * path of the route that returned the redirect, treated as a directory by
 * appending a trailing slash.
 */
function resolveRedirectTarget(to, matchedPath) {
  const directory = matchedPath.charAt(matchedPath.length - 1) === '/'
    ? matchedPath
    : `${matchedPath}/`
  const merged = to.charAt(0) === '/' ? to : directory + to
  return normalizePath(merged)
}

const routeIds = new WeakMap()
let routeIdCounter = 0

function getRouteId(route) {
  let id = routeIds.get(route)
  if (id === undefined) {
    id = ++routeIdCounter
    routeIds.set(route, id)
  }
  return id
}

function paramsSignature(params) {
  const keys = Object.keys(params).sort()
  return JSON.stringify(keys.map((key) => [key, params[key]]))
}

function buildPrefixKey(ancestors, route, params) {
  const own = `${getRouteId(route)}|${paramsSignature(params)}`
  let key = own
  for (let i = ancestors.length - 1; i >= 0; i--) {
    key = `${ancestors[i].key}>${key}`
  }
  return key
}

/**
 * A memoized prefix of the matched chain. One entry per
 * (root-to-layer route identities + merged params) signature within a single
 * `load()` call. `data` and resolved lazy `children` travel together so a
 * redirect re-match can reuse a continuous ancestor prefix as a unit.
 */
class PrefixEntry {
  constructor(key, route, params) {
    this.key = key
    this.route = route
    this.params = params
    this.data = undefined
    this.children = null
    this.childrenResolved = false
  }
}

function createSession() {
  return { entries: new Map() }
}

function buildContext(roundPathname, route, baseUrl, path, params, data) {
  return {
    pathname: roundPathname,
    route,
    baseUrl,
    path,
    params,
    data,
  }
}

/**
 * Resolve the children of a matched layer. Static arrays are used as-is;
 * async children factories receive the same context as `load` but with the
 * data array extended by this layer's result. Factory-returned routes are
 * stored on the session entry only and never written back to
 * `route.children`.
 */
async function resolveChildren(entry, route, context) {
  if (entry.childrenResolved) {
    return entry.children
  }

  const children = route.children
  if (children === undefined || children === null) {
    entry.childrenResolved = true
    entry.children = null
    return null
  }

  if (Array.isArray(children)) {
    entry.children = children
    entry.childrenResolved = true
    return children
  }

  if (typeof children === 'function') {
    const resolved = await children(context, entry.params)
    if (!Array.isArray(resolved)) {
      throw new TypeError('Route children function must return an array of routes')
    }
    entry.children = resolved
    entry.childrenResolved = true
    return resolved
  }

  throw new TypeError('Route children must be an array or a function')
}

const MISS = { status: 'miss' }

/**
 * Depth-first search (declaration order) for the first leaf branch that
 * consumes the whole remaining pathname. Returns:
 *  - `{ status: 'complete', chain }` with PrefixEntry objects outer-to-inner;
 *  - `{ status: 'redirect', marker, matchedPath }` to restart navigation;
 *  - `MISS` when this layer/branch cannot yield a complete leaf (siblings may
 *    still be tried by the caller).
 *
 * User side effects from already-run loads/factories are never rolled back;
 * the returned chain only contains the final winning branch.
 */
async function searchRoute(route, location, ancestors, session, round) {
  const match = matchPath(route, location.pathname, location.keys, location.params)
  if (!match) {
    return MISS
  }

  const key = buildPrefixKey(ancestors, route, match.params)
  let entry = session.entries.get(key)
  if (!entry) {
    entry = new PrefixEntry(key, route, match.params)
    session.entries.set(key, entry)

    const loadContext = buildContext(
      round.pathname,
      route,
      location.baseUrl,
      match.path,
      match.params,
      ancestors.map((ancestor) => ancestor.data),
    )

    entry.data = typeof route.load === 'function'
      ? await route.load(loadContext, match.params)
      : undefined
  }

  if (isRedirect(entry.data)) {
    return {
      status: 'redirect',
      marker: entry.data,
      matchedPath: location.baseUrl + match.path,
    }
  }

  const childrenContext = buildContext(
    round.pathname,
    route,
    location.baseUrl,
    match.path,
    match.params,
    ancestors.map((ancestor) => ancestor.data).concat(entry.data),
  )

  const childRoutes = await resolveChildren(entry, route, childrenContext)

  if (childRoutes === null) {
    // No children declared: matchPath used end-anchored matching, so a hit
    // means this leaf consumed the entire remaining pathname.
    return { status: 'complete', chain: [entry] }
  }

  const childLocation = {
    pathname: location.pathname.substr(match.path.length),
    baseUrl: location.baseUrl + match.path,
    keys: match.keys,
    params: match.params,
  }

  for (const childRoute of childRoutes) {
    const childResult = await searchRoute(
      childRoute,
      childLocation,
      ancestors.concat(entry),
      session,
      round,
    )
    if (childResult.status === 'complete') {
      return { status: 'complete', chain: [entry].concat(childResult.chain) }
    }
    if (childResult.status === 'redirect') {
      return childResult
    }
  }

  return MISS
}

async function runRound(router, session, currentPath, baseUrl) {
  const roundPathname = currentPath
  const matchingPathname = currentPath.substr(baseUrl.length)
  const round = { pathname: roundPathname }

  const initialLocation = {
    pathname: matchingPathname,
    baseUrl,
    keys: [],
    params: {},
  }

  for (const topRoute of router.topLevelRoutes) {
    const result = await searchRoute(topRoute, initialLocation, [], session, round)
    if (result.status === 'complete') {
      return {
        found: true,
        matches: result.chain.map((entry) => ({
          route: entry.route,
          params: entry.params,
          data: entry.data,
        })),
      }
    }
    if (result.status === 'redirect') {
      return {
        found: false,
        redirectTo: result.marker.to,
        matchedPath: result.matchedPath,
      }
    }
  }

  return { found: false }
}

/**
 * Load page data for `pathname` and resolve the final matched chain.
 * @returns {Promise<{ pathname: string, matches: Array<{route: object, params: object, data: any}> }>}
 */
export default async function loadNavigation(router, pathnameOrContext) {
  const pathname = typeof pathnameOrContext === 'string'
    ? pathnameOrContext
    : pathnameOrContext && pathnameOrContext.pathname

  if (typeof pathname !== 'string' || pathname.length === 0) {
    throw new TypeError('load(pathname) expects a non-empty pathname string')
  }

  const baseUrl = router.baseUrl || ''
  const session = createSession()
  const visited = new Set([normalizePath(pathname)])
  let redirects = 0
  let currentPath = pathname

  // eslint-disable-next-line no-constant-condition
  while (true) {
    const round = await runRound(router, session, currentPath, baseUrl)

    if (round.redirectTo !== undefined) {
      assertRedirectTarget(round.redirectTo)
      const target = resolveRedirectTarget(round.redirectTo, round.matchedPath)

      if (visited.has(target)) {
        const error = new Error(`Redirect cycle detected at "${target}"`)
        error.code = 'REDIRECT_CYCLE'
        throw error
      }

      redirects += 1
      if (redirects > MAX_REDIRECTS) {
        const error = new Error(`Too many redirects (more than ${MAX_REDIRECTS})`)
        error.code = 'REDIRECT_LIMIT'
        throw error
      }

      visited.add(target)
      currentPath = target
      continue
    }

    if (!round.found) {
      const error = new Error('Route not found')
      error.status = 404
      throw error
    }

    return { pathname: currentPath, matches: round.matches }
  }
}
