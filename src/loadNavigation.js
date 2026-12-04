/**
 * Data-loading navigation for UniversalRouter#load().
 *
 * Unlike `resolve()`, this entry only runs route `load` hooks (and resolves
 * lazy `children` factories); it never invokes route `action`. It performs a
 * depth-first search in declaration order for the first leaf branch that
 * consumes the whole pathname, runs every layer's load outer-to-inner, and
 * supports `redirect()` markers with prefix reuse across redirect hops within
 * a single `load()` call.
 */

import matchPath from './matchPath'
import {
  MAX_REDIRECTS,
  isRedirectMarker,
  normalizePath,
  resolveRedirectPath,
  createRedirectCycleError,
  createRedirectLimitError,
  createRouteNotFoundError,
} from './redirect'

function paramsEqual(a, b) {
  if (Object.is(a, b)) {
    return true
  }
  if (!a || !b || typeof a !== 'object' || typeof b !== 'object') {
    return false
  }
  const keysA = Object.keys(a)
  const keysB = Object.keys(b)
  if (keysA.length !== keysB.length) {
    return false
  }
  for (const key of keysA) {
    if (!Object.prototype.hasOwnProperty.call(b, key)) {
      return false
    }
    const valueA = a[key]
    const valueB = b[key]
    if (Array.isArray(valueA) || Array.isArray(valueB)) {
      if (!Array.isArray(valueA) || !Array.isArray(valueB) || valueA.length !== valueB.length) {
        return false
      }
      for (let i = 0; i < valueA.length; i++) {
        if (!Object.is(valueA[i], valueB[i])) {
          return false
        }
      }
    } else if (!Object.is(valueA, valueB)) {
      return false
    }
  }
  return true
}

function createContext(router, fields) {
  return { ...router.context, ...fields }
}

/**
 * Resolve the effective children of a route. `children` may be the usual
 * array or an async function receiving the load context whose `data` array
 * already contains this layer's result. The returned routes belong to this
 * load call; the public `route.children` is never rewritten.
 */
async function resolveChildren(route, context) {
  let children = route.children
  if (children === null || children === undefined) {
    return []
  }
  if (typeof children === 'function') {
    children = await children(context, context.params)
  }
  if (!Array.isArray(children)) {
    throw new TypeError('Route children must be an array of routes or an async function returning an array of routes')
  }
  return children
}

/**
 * Explore one route node. Returns:
 *   { ok: true, chain }                 - a complete leaf branch was found
 *   { redirect, chain }                 - a load returned a redirect marker
 *   null                                - this branch does not fully match
 *
 * `state` carries the unmatched tail of the hop pathname, the accumulated
 * `baseUrl` (same convention as matchRoute), merged params/keys, the current
 * chain of completed frames, and `reuseChain` (the previous hop's winning
 * chain used for prefix reuse).
 */
async function exploreNode(router, route, state) {
  const { hopPathname, remaining, baseUrl, parentKeys, parentParams, depth, chain, reuseChain } = state

  const match = matchPath(route, remaining, parentKeys, parentParams)
  if (!match) {
    return null
  }

  const params = match.params
  const matchedPath = match.path
  const matchedFullPath = `${baseUrl}${matchedPath}`

  // Reuse the previous hop's frame at this depth only while the continuous
  // root-to-this-layer prefix is identical: same original route identity and
  // same merged params. A frame whose data is a redirect marker was the
  // redirect source itself and never carries reusable data/children.
  const previous = reuseChain ? reuseChain[depth] : null
  let frame
  if (
    previous &&
    previous.route === route &&
    paramsEqual(previous.params, params) &&
    !isRedirectMarker(previous.data)
  ) {
    frame = previous
  } else {
    const ancestorData = chain.map((item) => item.data)
    const context = createContext(router, {
      pathname: hopPathname,
      route,
      baseUrl,
      path: matchedPath,
      keys: match.keys,
      params,
      data: ancestorData,
    })

    let data
    if (typeof route.load === 'function') {
      data = await route.load(context, params)
    } else {
      data = undefined
    }

    if (isRedirectMarker(data)) {
      const redirectFrame = {
        route,
        params,
        data,
        depth,
        matchedPath,
        matchedFullPath,
        children: null,
      }
      return { redirect: data, chain: chain.concat(redirectFrame) }
    }

    const childContext = createContext(router, { ...context, data: ancestorData.concat(data) })
    const children = await resolveChildren(route, childContext)

    frame = {
      route,
      params,
      data,
      depth,
      matchedPath,
      matchedFullPath,
      children,
    }
  }

  const nextChain = chain.concat(frame)
  const childState = {
    hopPathname,
    remaining: remaining.substr(matchedPath.length),
    baseUrl: `${baseUrl}${matchedPath}`,
    parentKeys: match.keys,
    parentParams: params,
    depth: depth + 1,
    chain: nextChain,
    // A broken prefix means every descendant is reloaded; a reused frame
    // keeps the reuse chain alive for the next depth.
    reuseChain: frame === previous ? reuseChain : null,
  }

  if (frame.children.length === 0) {
    // A leaf is a complete hit only when its match consumed the whole tail.
    if (childState.remaining === '') {
      return { ok: true, chain: nextChain }
    }
    return null
  }

  for (let index = 0; index < frame.children.length; index++) {
    const childRoute = frame.children[index]
    const result = await exploreNode(router, childRoute, childState)
    if (result && (result.ok || result.redirect)) {
      return result
    }
  }

  return null
}

async function exploreBranch(router, pathname, reuseChain) {
  const baseUrl = router.baseUrl || ''
  // Keep the same baseUrl stripping convention as UniversalRouter#resolve.
  const matchPathname = pathname.substr(baseUrl.length)

  const initialState = {
    hopPathname: pathname,
    remaining: matchPathname,
    baseUrl,
    parentKeys: [],
    parentParams: null,
    depth: 0,
    chain: [],
    reuseChain,
  }

  if (router.virtualRoot) {
    // The constructor-generated `{ path: '', children: routes }` wrapper is
    // transparent and never appears in matches; its empty path consumes
    // nothing, so the declared top-level routes start at depth 0.
    const rootChildren = router.root.children
    if (!Array.isArray(rootChildren)) {
      return null
    }
    for (let index = 0; index < rootChildren.length; index++) {
      const result = await exploreNode(router, rootChildren[index], initialState)
      if (result && (result.ok || result.redirect)) {
        return result
      }
    }
    return null
  }

  // A single route object was passed to the constructor: it is a real first
  // layer and is matched against the whole (baseUrl-stripped) pathname.
  return exploreNode(router, router.root, initialState)
}

export default async function loadNavigation(router, pathnameOrContext) {
  const inputPathname =
    typeof pathnameOrContext === 'string'
      ? pathnameOrContext
      : pathnameOrContext && typeof pathnameOrContext.pathname === 'string'
        ? pathnameOrContext.pathname
        : undefined

  if (typeof inputPathname !== 'string' || inputPathname.length === 0) {
    throw new TypeError('router.load(pathname) expects a pathname string')
  }

  let pathname = normalizePath(inputPathname)
  const visited = new Set([pathname])
  let redirects = 0
  let reuseChain = null

  for (;;) {
    const result = await exploreBranch(router, pathname, reuseChain)

    if (result && result.ok) {
      return {
        pathname,
        matches: result.chain.map((frame) => ({
          route: frame.route,
          params: frame.params,
          data: frame.data,
        })),
      }
    }

    if (result && result.redirect) {
      const sourceFrame = result.chain[result.chain.length - 1]
      const nextPathname = resolveRedirectPath(sourceFrame.matchedFullPath, result.redirect.to)

      if (visited.has(nextPathname)) {
        throw createRedirectCycleError(nextPathname)
      }
      if (redirects >= MAX_REDIRECTS) {
        throw createRedirectLimitError()
      }

      visited.add(nextPathname)
      redirects += 1
      pathname = nextPathname
      // The chain up to and including the redirecting layer is the prefix
      // candidate for the next matching pass.
      reuseChain = result.chain
      continue
    }

    throw createRouteNotFoundError()
  }
}
