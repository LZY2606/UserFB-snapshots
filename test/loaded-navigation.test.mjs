/**
 * Acceptance suite for UniversalRouter#load(pathname) and the redirect()
 * marker.
 *
 * The task runner (task_support/run-cases.mjs) imports `cases` and invokes
 * every group with a `check(actual, expected, label)` equality helper.
 * Controllable deferred promises are used to pin down async ordering.
 */

import UniversalRouter, { redirect } from '../src/UniversalRouter.js'

const flush = () => new Promise((resolve) => setImmediate(resolve))

function deferred() {
  let resolve
  let reject
  const promise = new Promise((res, rej) => {
    resolve = res
    reject = rej
  })
  return { promise, resolve, reject }
}

export const cases = {
  /**
   * Ancestor waiting, outer-to-inner matches shape, merged params and the
   * ancestor-only `context.data` array; null/undefined/missing loads still
   * produce a match item.
   */
  async ancestry(check) {
    const events = []
    const parentGate = deferred()
    let parentContext = null
    let childContext = null
    const childDataSeen = []

    const overviewRoute = {
      path: '/overview',
      name: 'overview',
      async load(ctx, params) {
        events.push('overview-load')
        childContext = ctx
        childDataSeen.push(ctx.data)
        check(params.space, 'acme', 'ancestry: child receives merged params')
        return { tab: 'overview' }
      },
    }

    const spaceRoute = {
      path: '/spaces/:space',
      name: 'space',
      async load(ctx, params) {
        events.push(`space-start:${params.space}`)
        await parentGate.promise
        events.push('space-done')
        parentContext = ctx
        return { space: params.space, config: { tabs: ['overview'] } }
      },
      children: [
        overviewRoute,
        { path: '/null-tab', load: () => null },
        { path: '/undef-tab', load: async () => undefined },
        { path: '/plain-tab' },
      ],
    }

    const router = new UniversalRouter([spaceRoute])
    const pending = router.load('/spaces/acme/overview')

    // The parent load is invoked synchronously; the child must not start
    // until the parent's controllable promise settles.
    check(events, ['space-start:acme'], 'ancestry: parent load starts first')
    await flush()
    check(events, ['space-start:acme'], 'ancestry: child load waits for parent')

    parentGate.resolve()
    const result = await pending

    check(result.pathname, '/spaces/acme/overview', 'ancestry: result pathname')
    check(Array.isArray(result.matches), true, 'ancestry: matches is an array')
    check(result.matches.length, 2, 'ancestry: chain has two declared layers (no virtual root)')
    check(
      result.matches.map((item) => item.route),
      [spaceRoute, overviewRoute],
      'ancestry: matches are outer-to-inner with original route identity',
    )
    check(
      result.matches.map((item) => Object.keys(item)),
      [['route', 'params', 'data'], ['route', 'params', 'data']],
      'ancestry: each item has exactly route/params/data',
    )
    check(result.matches[0].params, { space: 'acme' }, 'ancestry: outer merged params')
    check(result.matches[1].params, { space: 'acme' }, 'ancestry: inner merged params include ancestors')
    check(result.matches[0].data, { space: 'acme', config: { tabs: ['overview'] } }, 'ancestry: parent data')
    check(result.matches[1].data, { tab: 'overview' }, 'ancestry: child data')
    check(
      childDataSeen,
      [[{ space: 'acme', config: { tabs: ['overview'] } }]],
      'ancestry: child context.data holds only completed ancestor data',
    )
    check(parentContext.pathname, '/spaces/acme/overview', 'ancestry: parent ctx.pathname')
    check(parentContext.route, spaceRoute, 'ancestry: parent ctx.route is the original object')
    check(parentContext.baseUrl, '', 'ancestry: parent ctx.baseUrl')
    check(parentContext.path, '/spaces/acme', 'ancestry: parent ctx.path')
    check(parentContext.params, { space: 'acme' }, 'ancestry: parent ctx.params')
    check(parentContext.data, [], 'ancestry: outermost ctx.data is empty')
    check(
      Object.keys(parentContext).sort(),
      ['baseUrl', 'data', 'params', 'path', 'pathname', 'route'],
      'ancestry: load context carries exactly the documented fields',
    )
    check(
      Object.keys(childContext).sort(),
      ['baseUrl', 'data', 'params', 'path', 'pathname', 'route'],
      'ancestry: child load context carries exactly the documented fields',
    )
    check(childContext.pathname, '/spaces/acme/overview', 'ancestry: child ctx.pathname')
    check(childContext.route, overviewRoute, 'ancestry: child ctx.route')
    check(childContext.baseUrl, '/spaces/acme', 'ancestry: child ctx.baseUrl is parent matched path')
    check(childContext.path, '/overview', 'ancestry: child ctx.path')
    check(childContext.params, { space: 'acme' }, 'ancestry: child ctx.params')
    check(events, ['space-start:acme', 'space-done', 'overview-load'], 'ancestry: parent fully settles before child load')

    // Every layer keeps an item, including null / undefined / no load.
    const specialRouter = new UniversalRouter([
      {
        path: '/sp',
        children: [
          { path: '/a', load: () => null },
          { path: '/b', load: () => undefined },
          { path: '/c' },
        ],
      },
    ])
    const nullResult = await specialRouter.load('/sp/a')
    check(nullResult.matches.length, 2, 'ancestry: null-load layer retained')
    check(nullResult.matches[1].data, null, 'ancestry: null is valid data')
    const undefinedResult = await specialRouter.load('/sp/b')
    check(undefinedResult.matches[1].data, undefined, 'ancestry: undefined load result is data')
    check(
      Object.prototype.hasOwnProperty.call(undefinedResult.matches[1], 'data'),
      true,
      'ancestry: data key exists even when undefined',
    )
    const missingResult = await specialRouter.load('/sp/c')
    check(missingResult.matches[1].data, undefined, 'ancestry: layer without load has undefined data')
  },

  /**
   * Relative redirect resolution (`../overview` from `/spaces/acme/settings`),
   * and reuse of the unchanged ancestor prefix's data and lazy children.
   * Also covers dot segments and percent-encoding preservation.
   */
  async redirect_reuse(check) {
    check(UniversalRouter.redirect, redirect, 'redirect_reuse: redirect is exported and exposed as UniversalRouter.redirect')
    const calls = { spaceLoad: 0, factory: 0, settingsLoad: 0, overviewLoad: 0 }
    const settingsGate = deferred()
    let factoryContext = null

    const spaceData = { space: 'acme', tabs: ['settings', 'overview'] }
    const settingsRoute = {
      path: '/settings',
      load() {
        calls.settingsLoad += 1
        return settingsGate.promise.then(() => redirect('../overview'))
      },
    }
    const overviewRoute = {
      path: '/overview',
      load() {
        calls.overviewLoad += 1
        return { page: 'overview' }
      },
    }
    const lazyChildren = [settingsRoute, overviewRoute]
    const spaceRoute = {
      path: '/spaces/:space',
      load(_ctx, params) {
        calls.spaceLoad += 1
        return params.space === 'acme' ? spaceData : { space: params.space }
      },
      children: async (ctx) => {
        calls.factory += 1
        factoryContext = ctx
        return lazyChildren
      },
    }

    const router = new UniversalRouter([spaceRoute])
    const pending = router.load('/spaces/acme/settings')
    await flush()

    check(
      calls,
      { spaceLoad: 1, factory: 1, settingsLoad: 1, overviewLoad: 0 },
      'redirect_reuse: first round ran the ancestor prefix and the redirecting layer',
    )
    check(factoryContext.data, [spaceData], 'redirect_reuse: lazy children factory data includes parent result')

    settingsGate.resolve()
    const result = await pending

    check(result.pathname, '/spaces/acme/overview', 'redirect_reuse: ../overview resolves to /spaces/acme/overview')
    check(
      result.matches.map((item) => item.route),
      [spaceRoute, overviewRoute],
      'redirect_reuse: final chain is the overview branch',
    )
    check(result.matches[0].params, { space: 'acme' }, 'redirect_reuse: ancestor params unchanged')
    check(result.matches[1].params, { space: 'acme' }, 'redirect_reuse: leaf params merged')
    check(result.matches[0].data, spaceData, 'redirect_reuse: ancestor data reused by identity')
    check(result.matches[1].data, { page: 'overview' }, 'redirect_reuse: new leaf data loaded')
    check(
      calls,
      { spaceLoad: 1, factory: 1, settingsLoad: 1, overviewLoad: 1 },
      'redirect_reuse: prefix data and lazy children reused; only the new leaf loads',
    )
    check(typeof spaceRoute.children, 'function', 'redirect_reuse: public route.children is not rewritten')
    check(lazyChildren[0], settingsRoute, 'redirect_reuse: factory-returned routes stay call-local')

    // Dot segments and preserved percent-encoding.
    const pathRouter = new UniversalRouter([
      { path: '/a/b/c', load: () => redirect('../../d') },
      { path: '/a/d', load: () => 'dot-ok' },
      { path: '/u/:user/profile', load: () => redirect('../%E4%BB%8B%E7%BB%8D') },
      { path: '/u/:user/:page', load: (ctx) => ({ page: ctx.params.page }) },
    ])

    const dotResult = await pathRouter.load('/a/b/c')
    check(dotResult.pathname, '/a/d', 'redirect_reuse: dot segments are processed')
    check(dotResult.matches[0].data, 'dot-ok', 'redirect_reuse: dot redirect reaches the leaf')

    const encodedResult = await pathRouter.load('/u/alice/profile')
    check(
      encodedResult.pathname,
      '/u/alice/%E4%BB%8B%E7%BB%8D',
      'redirect_reuse: percent-encoding is preserved in the normalized pathname',
    )
    check(encodedResult.matches[0].params.page, '介绍', 'redirect_reuse: matched params are decoded')
  },

  /**
   * A redirect that changes the `:space` parameter breaks the prefix: the new
   * space's load and lazy children are freshly resolved. Independent load
   * calls never share session results.
   */
  async parameter_change(check) {
    const events = []
    const betaGate = deferred()
    const spaceLoads = []
    let factoryCalls = 0

    const acmeSettings = { path: '/settings', load: () => redirect('/spaces/beta/overview') }
    const betaOverview = { path: '/overview', load: () => ({ page: 'beta-overview' }) }

    const spaceRoute = {
      path: '/spaces/:space',
      load(_ctx, params) {
        spaceLoads.push(params.space)
        events.push(`space-load:${params.space}`)
        if (params.space === 'beta') {
          return betaGate.promise.then(() => ({ space: 'beta', config: 'beta-config' }))
        }
        return { space: 'acme', config: 'acme-config' }
      },
      children: async (_ctx, params) => {
        factoryCalls += 1
        events.push(`factory:${params.space}`)
        return params.space === 'acme' ? [acmeSettings] : [betaOverview]
      },
    }

    const router = new UniversalRouter([spaceRoute])
    const pending = router.load('/spaces/acme/settings')
    await flush()

    check(spaceLoads, ['acme', 'beta'], 'parameter_change: redirect re-matching starts the beta prefix')
    check(factoryCalls, 1, 'parameter_change: only the acme lazy children were resolved before beta settles')
    check(
      events,
      ['space-load:acme', 'factory:acme', 'space-load:beta'],
      'parameter_change: beta parent load waits behind the redirect restart; beta factory waits for beta load',
    )

    betaGate.resolve()
    const result = await pending

    check(result.pathname, '/spaces/beta/overview', 'parameter_change: destination carries the new space')
    check(
      result.matches.map((item) => item.route),
      [spaceRoute, betaOverview],
      'parameter_change: final chain uses the beta lazy child route',
    )
    check(result.matches[0].params, { space: 'beta' }, 'parameter_change: params switched to beta')
    check(
      result.matches[0].data,
      { space: 'beta', config: 'beta-config' },
      'parameter_change: beta config is freshly loaded, not acme config',
    )
    check(result.matches[1].data, { page: 'beta-overview' }, 'parameter_change: beta child data')
    check(spaceLoads, ['acme', 'beta'], 'parameter_change: each space prefix loaded once in this call')
    check(factoryCalls, 2, 'parameter_change: lazy children re-resolved once the prefix breaks')
    check(typeof spaceRoute.children, 'function', 'parameter_change: public children stays the original factory')

    // Two independent load calls against the same router do not share results.
    let sharedLoads = 0
    const isolatedRouter = new UniversalRouter([
      {
        path: '/spaces/:space',
        load: (_ctx, params) => {
          sharedLoads += 1
          return { space: params.space, call: sharedLoads }
        },
        children: [{ path: '/overview' }],
      },
    ])
    const acme = await isolatedRouter.load('/spaces/acme/overview')
    const gamma = await isolatedRouter.load('/spaces/gamma/overview')
    check(acme.matches[0].data, { space: 'acme', call: 1 }, 'parameter_change: independent call acme data')
    check(gamma.matches[0].data, { space: 'gamma', call: 2 }, 'parameter_change: independent call gamma data is fresh')
    check(sharedLoads, 2, 'parameter_change: separate load sessions never share cached prefixes')
  },

  /**
   * Depth-first declaration-order fallback: a branch that matches a prefix
   * but has no complete leaf is abandoned while its already-run side effects
   * remain; the next sibling branch wins.
   */
  async fallback(check) {
    const events = []
    const winGate = deferred()

    const advancedRoute = {
      path: '/advanced',
      load() {
        events.push('advanced-load')
        return 'advanced'
      },
    }
    const firstSettings = {
      path: '/settings',
      load() {
        events.push('settings-first-load')
        return { branch: 'first' }
      },
      children: [advancedRoute],
    }
    const winningSettings = {
      path: '/settings',
      load() {
        events.push('settings-second-load')
        return winGate.promise.then(() => ({ branch: 'second' }))
      },
    }
    const spaceRoute = {
      path: '/spaces/:space',
      children: [firstSettings, winningSettings],
    }

    const router = new UniversalRouter([spaceRoute])
    const pending = router.load('/spaces/acme/settings')
    await flush()

    // The first branch's load has run (side effect not rolled back), its
    // child never matched, and the second sibling is parked on its gate.
    check(
      events,
      ['settings-first-load', 'settings-second-load'],
      'fallback: failed branch side effects ran and search continued to the sibling',
    )

    winGate.resolve()
    const result = await pending

    check(result.pathname, '/spaces/acme/settings', 'fallback: pathname unchanged')
    check(result.matches.length, 2, 'fallback: only the winning chain is returned')
    check(
      result.matches.map((item) => item.route),
      [spaceRoute, winningSettings],
      'fallback: winning sibling route identity is returned, not the abandoned branch',
    )
    check(result.matches[0].params, { space: 'acme' }, 'fallback: ancestor params merged')
    check(result.matches[1].params, { space: 'acme' }, 'fallback: winning leaf params merged')
    check(result.matches[1].data, { branch: 'second' }, 'fallback: winning leaf data')
    check(events, ['settings-first-load', 'settings-second-load'], 'fallback: non-matching child load never runs; side effects stay')

    // A matched prefix with no complete leaf anywhere yields 404 after all
    // siblings are exhausted.
    const missingRouter = new UniversalRouter([
      { path: '/s', children: [{ path: '/only-child' }] },
      { path: '/other', load: () => 'other' },
    ])
    const missingError = await missingRouter.load('/s').then(
      () => null,
      (error) => error,
    )
    check(missingError !== null, true, 'fallback: incomplete branch rejects')
    check(missingError.status, 404, 'fallback: no complete leaf -> status 404')

    const otherResult = await missingRouter.load('/other')
    check(otherResult.matches[0].data, 'other', 'fallback: later top-level sibling still reachable')
  },

  /**
   * Error propagation and redirect guards: 404, loader/children exception
   * identity, REDIRECT_CYCLE and REDIRECT_LIMIT (16 hops allowed).
   */
  async errors(check) {
    const notFound = await new UniversalRouter([{ path: '/a' }])
      .load('/missing')
      .then(() => null, (error) => error)
    check(notFound && notFound.status, 404, 'errors: missing path -> 404')
    check(notFound.message, 'Route not found', 'errors: 404 message matches resolve')

    const branchNotFound = await new UniversalRouter([{ path: '/s', children: [{ path: '/x' }] }])
      .load('/s')
      .then(() => null, (error) => error)
    check(branchNotFound.status, 404, 'errors: prefix without leaf -> 404')

    const syncBoom = new Error('sync loader boom')
    const syncLoaderError = await new UniversalRouter([
      { path: '/boom', load() { throw syncBoom } },
    ]).load('/boom').then(() => null, (error) => error)
    check(syncLoaderError, syncBoom, 'errors: synchronous loader exception keeps original object')

    const asyncBoom = new Error('async loader boom')
    const asyncLoaderError = await new UniversalRouter([
      { path: '/boom2', async load() { await flush(); throw asyncBoom } },
    ]).load('/boom2').then(() => null, (error) => error)
    check(asyncLoaderError, asyncBoom, 'errors: rejected loader keeps original object')

    const childrenBoom = new Error('children factory boom')
    const childrenError = await new UniversalRouter([
      { path: '/s', children: async () => { throw childrenBoom } },
    ]).load('/s/any').then(() => null, (error) => error)
    check(childrenError, childrenBoom, 'errors: children factory exception keeps original object')

    const selfCycle = await new UniversalRouter([
      { path: '/loop', load: () => redirect('/loop') },
    ]).load('/loop').then(() => null, (error) => error)
    check(selfCycle.code, 'REDIRECT_CYCLE', 'errors: self redirect raises REDIRECT_CYCLE')

    const twoHopCycle = await new UniversalRouter([
      { path: '/a', load: () => redirect('/b') },
      { path: '/b', load: () => redirect('/a') },
    ]).load('/a').then(() => null, (error) => error)
    check(twoHopCycle.code, 'REDIRECT_CYCLE', 'errors: two-hop cycle raises REDIRECT_CYCLE')

    const overLimitRoutes = []
    for (let i = 0; i < 17; i++) {
      overLimitRoutes.push({ path: `/r${i}`, load: () => redirect(`/r${i + 1}`) })
    }
    overLimitRoutes.push({ path: '/r17', load: () => 'end' })
    const limitError = await new UniversalRouter(overLimitRoutes)
      .load('/r0')
      .then(() => null, (error) => error)
    check(limitError.code, 'REDIRECT_LIMIT', 'errors: 17 redirects raises REDIRECT_LIMIT')

    const sixteenRoutes = []
    for (let i = 0; i < 16; i++) {
      sixteenRoutes.push({ path: `/s${i}`, load: () => redirect(`/s${i + 1}`) })
    }
    sixteenRoutes.push({ path: '/s16', load: () => 'done' })
    const sixteenResult = await new UniversalRouter(sixteenRoutes).load('/s0')
    check(sixteenResult.pathname, '/s16', 'errors: exactly 16 redirects are allowed')
    check(sixteenResult.matches[0].data, 'done', 'errors: 16-hop chain reaches the leaf data')

    for (const [target, label] of [
      ['https://example.com/path', 'protocol address'],
      ['/path?query=1', 'query string'],
      ['/path#fragment', 'fragment'],
    ]) {
      const invalidError = await new UniversalRouter([
        { path: '/x', load: () => redirect(target) },
      ]).load('/x').then(() => null, (error) => error)
      check(invalidError.code, 'REDIRECT_INVALID_TARGET', `errors: ${label} is rejected`)
    }

    // A plain data object carrying a `to` field is not a redirect.
    const dataWithTo = await new UniversalRouter([
      { path: '/x', load: () => ({ to: '/somewhere', ok: true }), children: [{ path: '/y' }] },
    ]).load('/x/y')
    check(dataWithTo.pathname, '/x/y', 'errors: data with a to field stays data and does not redirect')
    check(dataWithTo.matches[0].data, { to: '/somewhere', ok: true }, 'errors: data.to is preserved as data')
  },

  /**
   * Two concurrent `load` calls for different spaces with independently
   * controlled promises: neither shares the other's prefix data or routes.
   */
  async parallel(check) {
    const gates = new Map()
    const starts = []
    let sequence = 0

    const makeGate = (space) => {
      const gate = deferred()
      gates.set(space, gate)
      return gate.promise
    }

    const router = new UniversalRouter([
      {
        path: '/spaces/:space',
        load(_ctx, params) {
          starts.push(params.space)
          const order = ++sequence
          return makeGate(params.space).then(() => ({ space: params.space, order }))
        },
        children: [{ path: '/overview', load: () => ({ page: 'overview' }) }],
      },
    ])

    const acmeNavigation = router.load('/spaces/acme/overview')
    const betaNavigation = router.load('/spaces/beta/overview')
    await flush()

    check(starts, ['acme', 'beta'], 'parallel: both space loads started')
    check(gates.size, 2, 'parallel: each space has its own controllable promise')

    let acmeSettled = false
    acmeNavigation.then(
      () => { acmeSettled = true },
      () => { acmeSettled = 'rejected' },
    )
    await flush()
    check(acmeSettled, false, 'parallel: acme remains blocked on its own gate')

    // Release beta first; its navigation must complete with beta data only.
    gates.get('beta').resolve()
    const betaResult = await betaNavigation
    check(betaResult.pathname, '/spaces/beta/overview', 'parallel: beta pathname')
    check(betaResult.matches[0].params.space, 'beta', 'parallel: beta params')
    check(betaResult.matches[0].data, { space: 'beta', order: 2 }, 'parallel: beta data is independent')
    check(betaResult.matches[1].data, { page: 'overview' }, 'parallel: beta child loaded')
    check(acmeSettled, false, 'parallel: completing beta does not settle acme')

    gates.get('acme').resolve()
    const acmeResult = await acmeNavigation
    check(acmeResult.pathname, '/spaces/acme/overview', 'parallel: acme pathname')
    check(acmeResult.matches[0].params.space, 'acme', 'parallel: acme params')
    check(acmeResult.matches[0].data, { space: 'acme', order: 1 }, 'parallel: acme data is independent')
    check(acmeResult.matches[1].data, { page: 'overview' }, 'parallel: acme child loaded')
    check(starts, ['acme', 'beta'], 'parallel: no results shared between the two load calls')
  },
}

export default cases
