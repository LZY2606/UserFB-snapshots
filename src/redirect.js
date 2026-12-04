/**
 * Redirect support for UniversalRouter#load().
 *
 * `redirect(to)` creates a branded marker. A route `load` result that is
 * such a marker changes the navigation destination; any other value
 * (including a plain object with a `to` field) is treated as layer data.
 */

const REDIRECT_BRAND = Symbol('UniversalRouter.redirect')
export const MAX_REDIRECTS = 16

export function redirect(to) {
  return { [REDIRECT_BRAND]: true, to }
}

export function isRedirectMarker(value) {
  return value !== null && typeof value === 'object' && value[REDIRECT_BRAND] === true
}

function createNavigationError(message, code) {
  const error = new Error(message)
  error.code = code
  return error
}

const PROTOCOL_RE = /^[a-z][a-z0-9+.-]*:/i

export function validateRedirectTarget(to) {
  if (typeof to !== 'string' || to.length === 0) {
    throw createNavigationError('Redirect target must be a non-empty path string', 'REDIRECT_INVALID')
  }
  if (to.indexOf('?') !== -1 || to.indexOf('#') !== -1) {
    throw createNavigationError(
      `Redirect target must not contain a query string or fragment: ${to}`,
      'REDIRECT_INVALID',
    )
  }
  // Protocol addresses (http://..., mailto:...) and protocol-relative
  // addresses (//host/...) are not router-local path destinations.
  if (PROTOCOL_RE.test(to) || to.startsWith('//')) {
    throw createNavigationError(
      `Redirect target must be a path address resolved by the router, not a protocol address: ${to}`,
      'REDIRECT_INVALID',
    )
  }
}

/**
 * Normalize a path by resolving `.`/`..` segments (RFC 3986 dot-segment
 * removal) and collapsing empty segments. Percent-encoded sequences are
 * left untouched, so `%20` / `%2F` keep their original encoding.
 */
export function normalizePath(path) {
  const trailingSlash = path.length > 1 && path.charAt(path.length - 1) === '/'
  const segments = path.split('/')
  const stack = []

  for (const segment of segments) {
    if (segment === '' || segment === '.') {
      continue
    }
    if (segment === '..') {
      if (stack.length > 0) {
        stack.pop()
      }
      continue
    }
    stack.push(segment)
  }

  let result = `/${stack.join('/')}`
  if (trailingSlash) {
    result += '/'
  }
  return result
}

/**
 * Resolve a redirect `to` against the directory of the route that returned
 * the redirect. The route's matched path is treated as a directory by
 * appending a trailing slash (e.g. `/spaces/acme/settings` becomes
 * `/spaces/acme/settings/`), so `../overview` resolves to
 * `/spaces/acme/overview`. Absolute targets (starting with `/`) are
 * resolved from the root.
 */
export function resolveRedirectPath(matchedPath, to) {
  validateRedirectTarget(to)
  if (to.startsWith('/')) {
    return normalizePath(to)
  }
  const directory = matchedPath.charAt(matchedPath.length - 1) === '/' ? matchedPath : `${matchedPath}/`
  return normalizePath(directory + to)
}

export function createRedirectCycleError(pathname) {
  return createNavigationError(`Redirect cycle detected at "${pathname}"`, 'REDIRECT_CYCLE')
}

export function createRedirectLimitError() {
  return createNavigationError(
    `Too many redirects: more than ${MAX_REDIRECTS} jumps are not allowed`,
    'REDIRECT_LIMIT',
  )
}

export function createRouteNotFoundError() {
  const error = new Error('Route not found')
  error.status = 404
  return error
}
