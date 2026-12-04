/**
 * Tests for UniversalRouter#load(pathname) and the redirect() marker.
 *
 * The task runner (task_support/run-target.mjs -> run-cases.mjs) imports the
 * `cases` object below and invokes every group with a `check(actual, expected,
 * label)` assertion function. Each group uses controllable deferred promises
 * where ordering / concurrency needs to be deterministic.
 */

import UniversalRouter, { redirect } from '../src/UniversalRouter.js'

const tick = () => new Promise((resolve) => setImmediate(resolve))

function deferred() {
  let resolve
  let reject
  const promise = new Promise((res, rej) => {
    resolve = res
    reject = rej
  })
  return { promise, resolve, reject }
}

async function catchError(fn) {
  try {
    await fn()
    return null
  } catch (error) {
    return error
  }
}

export const cases = {
  // -------------------------------------------------------------------------
  // ancestry: result shape, outer-to-inner chain, ordered ancestor waiting,
  // context.data semantics, null/undefined data and load-less layers.
  // -------------------------------------------------------------------------
  async ancestry(check) {
    const order = []
    const parentGate = deferred()
    let factoryContext = null

    const spaceRoute = {
      path: '/spaces/:space',
      name: 'space',
      load(context, params) {
        order.push(`parent-load:${params.space}:ancestors=${context.data.length}`)
        return parentGate.promise.then((value) => {
          order.push('parent-resolved')
          return value
        })
      },
      children(context) {
        factoryContext = context
        order.push(`children-factory:${JSON.stringify(context.data)}`)
        return [
          {
            path: '/overview',
            name: 'overview',
            load(ctx) {
              order.push('child-load')
              return { page: 'overview', ancestorData: ctx.data }
            },
          },
        ]
      },
    }

    const router = new UniversalRouter([spaceRoute])
    const navigation = router.load('/spaces/acme/overview')

    await tick()
    await tick()
    check(order, ['parent-load:acme:ancestors=0'], 'parent load starts before any child work')
    check(order.indexOf('child-load'), -1, 'child load waits for the parent load')
    check(order.indexOf('children-factory'), -1, 'lazy children wait for the parent load')

    parentGate.resolve({ label: 'acme-config' })
    const result = await navigation

    check(
      order,
      [
        'parent-load:acme:ancestors=0',
        'parent-resolved',
        'children-factory:[{"label":"acme-config"}]',
        'child-load',
      ],
      'loads run outer-to-inner and children start only after parent data',
    )

    check(result.pathname, '/spaces/acme/overview', 'result carries the final pathname')
    check(Array.isArray(result.matches), true, 'result.matches is an array')
    check(result.matches.length, 2, 'one match per real layer, virtual root excluded')
    check(Object.keys(result.matches[0]).sort(), ['data', 'params', 'route'], 'match item exposes route/params/data')
    check(result.matches[0].route, spaceRoute, 'match item keeps the original route object identity')
    check(result.matches[1].route.name, 'overview', 'inner match is the leaf route')
    check(
      result.matches.some((match) => match.route === router.root),
      false,
      'constructor-generated virtual root is not in matches',
    )
    check(result.matches[0].params, { space: 'acme' }, 'outer layer has merged params')
    check(result.matches[1].params, { space: 'acme' }, 'inner layer has the merged ancestor params')
    check(result.matches[0].data, { label: 'acme-config' }, 'outer layer data is the load return value')
    check(
      result.matches[1].data,
      { page: 'overview', ancestorData: [{ label: 'acme-config' }] },
      'child context.data contains only completed ancestor data',
    )
    check(factoryContext.data, [{ label: 'acme-config' }], 'children context.data includes this layer result')
    check(factoryContext.pathname, '/spaces/acme/overview', 'context.pathname')
    check(factoryContext.route, spaceRoute, 'context.route is the current route')
    check(factoryContext.baseUrl, '', 'context.baseUrl')
    check(factoryContext.path, '/spaces/acme', 'context.path is the matched path substring')
    check(factoryContext.route.path, '/spaces/:space', 'the route declares the parameter pattern')
    check(factoryContext.params.space, 'acme', 'context.params')
    check(typeof redirect, 'function', 'redirect is exported as a function')
    check(redirect('/x').to, '/x', 'redirect marker carries the destination')
    check(redirect('/x').to === '/x' && redirect('/x').to !== undefined, true, 'redirect marker is a distinct branded value')

    // null / undefined returns and layers without load still produce an item.
    const sparseRouter = new UniversalRouter([
      {
        path: '/a',
        load: () => null,
        children: [
          {
            path: '/b',
            children: [{ path: '/c', load: () => undefined }],
          },
        ],
      },
    ])
    const sparse = await sparseRouter.load('/a/b/c')
    check(sparse.matches.length, 3, 'load-less and null/undefined layers all keep an item')
    check(sparse.matches.map((match) => match.data), [null, undefined, undefined], 'null and undefined data are preserved')
    check(sparse.matches[1].route.path, '/b', 'load-less middle layer is present')

    // A plain object with a `to` field is data, never a redirect.
    const plainRouter = new UniversalRouter([{ path: '/plain', load: () => ({ to: '/somewhere', value: 42 }) }])
    const plain = await plainRouter.load('/plain')
    check(plain.pathname, '/plain', 'plain data with to field does not change destination')
    check(plain.matches[0].data, { to: '/somewhere', value: 42 }, 'ordinary to-field object stays layer data')
  },

  // -------------------------------------------------------------------------
  // redirect_reuse: relative redirect resolution and prefix reuse of data
  // plus lazy children across redirect hops in one load call.
  // -------------------------------------------------------------------------
  async redirect_reuse(check) {
    const events = []
    const spaceGate = deferred()
    const spaceData = { id: 'acme-config', items: ['overview', 'settings'] }
    let spaceLoads = 0
    let factoryCalls = 0
    let settingsLoads = 0
    let overviewLoads = 0

    const factory = async (context) => {
      factoryCalls += 1
      events.push(`factory:${context.params.space}:${context.data.map((item) => item.id).join(',')}`)
      return [
        {
          path: '/settings',
          name: 'settings',
          load: () => {
            settingsLoads += 1
            events.push('settings-load')
            return redirect('../overview')
          },
        },
        {
          path: '/overview',
          name: 'overview',
          load: (ctx) => {
            overviewLoads += 1
            events.push(`overview-load:${ctx.params.space}`)
            return { page: 'overview', space: ctx.params.space, ancestors: ctx.data }
          },
        },
      ]
    }

    const spaceRoute = {
      path: '/spaces/:space',
      name: 'space',
      load: (context) => {
        spaceLoads += 1
        events.push(`space-load:${context.params.space}`)
        return spaceGate.promise.then(() => spaceData)
      },
      children: factory,
    }

    const router = new UniversalRouter([spaceRoute])
    const navigation = router.load('/spaces/acme/settings')
    await tick()
    check(spaceLoads, 1, 'space load starts')
    check(factoryCalls, 0, 'lazy children wait for the gated ancestor load')

    spaceGate.resolve()
    const result = await navigation

    check(result.pathname, '/spaces/acme/overview', '../overview from .../settings resolves to .../overview')
    check(spaceLoads, 1, 'identical ancestor prefix data is reused (load not re-run)')
    check(factoryCalls, 1, 'identical ancestor lazy children are reused (factory not re-run)')
    check(settingsLoads, 1, 'redirecting leaf load ran exactly once')
    check(overviewLoads, 1, 'destination leaf load runs after re-match')
    check(result.matches.map((match) => match.route.name), ['space', 'overview'], 'final matches are the winning chain only')
    check(result.matches[0].route, spaceRoute, 'reused prefix keeps original route identity')
    check(result.matches[0].data === spaceData, true, 'reused ancestor data keeps object identity')
    check(result.matches[0].data, spaceData, 'reused ancestor data value')
    check(
      result.matches[1].data,
      { page: 'overview', space: 'acme', ancestors: [spaceData] },
      'new leaf receives reused ancestor data',
    )
    check(
      events,
      ['space-load:acme', 'factory:acme:acme-config', 'settings-load', 'overview-load:acme'],
      'cross-redirect event order',
    )
    check(spaceRoute.children, factory, 'public route.children function is never replaced by factory result')

    // Absolute targets are root-relative and dot segments are normalized.
    const dotRouter = new UniversalRouter([
      { path: '/go', load: () => redirect('/spaces/acme/../acme/overview') },
      { path: '/spaces/:space', children: [{ path: '/overview', load: () => ({ ok: true }) }] },
    ])
    const dot = await dotRouter.load('/go')
    check(dot.pathname, '/spaces/acme/overview', 'absolute redirect dot segments are normalized')
    check(dot.matches[1].data, { ok: true }, 'normalized absolute destination loads')

    // Percent-encoding is preserved in the returned pathname.
    const percentRouter = new UniversalRouter([
      { path: '/go', load: () => redirect('/spaces/a%20b/overview') },
      { path: '/spaces/:space', load: () => ({ loaded: true }), children: [{ path: '/overview', load: () => ({}) }] },
    ])
    const percent = await percentRouter.load('/go')
    check(percent.pathname, '/spaces/a%20b/overview', 'percent-encoding is preserved')
    check(percent.matches[0].params.space, 'a b', 'path params are decoded as usual')
  },

  // -------------------------------------------------------------------------
  // parameter_change: a different :space breaks the reused prefix; the new
  // space's data and lazy children are loaded fresh. Independent load calls
  // never share session results.
  // -------------------------------------------------------------------------
  async parameter_change(check) {
    const events = []
    const childBatches = []

    const router = new UniversalRouter([
      {
        path: '/spaces/:space',
        name: 'space',
        load: (context) => {
          events.push(`space:${context.params.space}`)
          return { space: context.params.space, cfg: `config-${context.params.space}` }
        },
        children: async (context) => {
          events.push(`factory:${context.params.space}`)
          const batch = [
            {
              path: '/settings',
              name: 'settings',
              load: () => {
                events.push(`settings:${context.params.space}`)
                return redirect(context.params.space === 'acme' ? '../../beta/overview' : '/spaces/beta/overview')
              },
            },
            {
              path: '/overview',
              name: 'overview',
              load: (ctx) => {
                events.push(`overview:${ctx.params.space}`)
                return { page: 'overview', space: ctx.params.space }
              },
            },
          ]
          childBatches.push(batch)
          return batch
        },
      },
    ])

    const result = await router.load('/spaces/acme/settings')

    check(result.pathname, '/spaces/beta/overview', 'relative dot-segment redirect switches space parameter')
    check(
      events,
      ['space:acme', 'factory:acme', 'settings:acme', 'space:beta', 'factory:beta', 'overview:beta'],
      'parameter change breaks the prefix: space load and children factory reload for beta',
    )
    check(result.matches[0].params.space, 'beta', 'final chain params use beta')
    check(result.matches[0].data, { space: 'beta', cfg: 'config-beta' }, 'beta space config is loaded, not acme')
    check(result.matches[0].data.cfg !== 'config-acme', true, 'acme config does not leak into the new prefix')
    check(result.matches[1].route, childBatches[1][1], 'winning child route comes from the beta factory batch')
    check(result.matches[1].data, { page: 'overview', space: 'beta' }, 'beta leaf data')
    check(childBatches.length, 2, 'lazy children were resolved once per space parameter')

    // Separate load calls are independent: no cross-call data/children cache.
    let spaceCalls = 0
    let factoryCalls = 0
    const isolated = new UniversalRouter([
      {
        path: '/spaces/:space',
        load: (context) => {
          spaceCalls += 1
          return { space: context.params.space, call: spaceCalls }
        },
        children: () => {
          factoryCalls += 1
          return [{ path: '/overview', load: (ctx) => ({ space: ctx.params.space, parentCall: ctx.data[0].call }) }]
        },
      },
    ])

    const first = await isolated.load('/spaces/acme/overview')
    const second = await isolated.load('/spaces/beta/overview')
    const third = await isolated.load('/spaces/acme/overview')

    check([spaceCalls, factoryCalls], [3, 3], 'each independent load re-runs ancestor load and children factory')
    check(first.matches[0].data, { space: 'acme', call: 1 }, 'first acme call data')
    check(second.matches[0].data, { space: 'beta', call: 2 }, 'beta call data is isolated')
    check(third.matches[0].data, { space: 'acme', call: 3 }, 'second acme call reloads instead of reusing call one')
    check(first.matches[0].data !== third.matches[0].data, true, 'data objects are not shared between load calls')
    check(third.matches[1].data, { space: 'acme', parentCall: 3 }, 'leaf sees the fresh ancestor data')
  },

  // -------------------------------------------------------------------------
  // fallback: declaration-order DFS skips branches that match only a prefix
  // and finds the first complete leaf sibling; side effects already run are
  // not rolled back, but matches contain only the winning chain.
  // -------------------------------------------------------------------------
  async fallback(check) {
    const events = []
    let wrapSideEffects = 0

    const router = new UniversalRouter([
      {
        path: '/spaces/:space',
        load: (context) => {
          events.push(`space:${context.params.space}`)
          return { space: context.params.space }
        },
        children: [
          {
            path: '/settings',
            load: () => {
              wrapSideEffects += 1
              events.push('settings-wrap-load')
              return 'wrap-data'
            },
            children: [{ path: '/panel', load: () => events.push('panel-load') || 'panel-data' }],
          },
          {
            path: '/settings/:tab',
            load: (context) => {
              events.push(`tab:${context.params.tab}`)
              return { tab: context.params.tab }
            },
          },
        ],
      },
    ])

    const result = await router.load('/spaces/acme/settings/extra')

    check(result.pathname, '/spaces/acme/settings/extra', 'fallback keeps the requested pathname')
    check(result.matches.length, 2, 'matches contain only the final winning chain')
    check(
      result.matches.map((match) => match.route.path),
      ['/spaces/:space', '/settings/:tab'],
      'incomplete first child branch is skipped in favor of the next sibling',
    )
    check(result.matches[1].params, { space: 'acme', tab: 'extra' }, 'winner has merged params from root to leaf')
    check(result.matches[1].data, { tab: 'extra' }, 'winner layer data')
    check(
      events,
      ['space:acme', 'settings-wrap-load', 'tab:extra'],
      'loads on the incomplete branch already ran and are not rolled back',
    )
    check(wrapSideEffects, 1, 'failed branch user side effect executed once')
    check(result.matches.some((match) => match.data === 'wrap-data'), false, 'failed branch data is excluded from matches')
    check(events.indexOf('panel-load'), -1, 'non-matching grandchild load never runs')

    // Root-level sibling fallback: first `/alpha` branch matches the prefix
    // but its child cannot consume the tail; the later `/alpha` leaf wins.
    const rootEvents = []
    const rootRouter = new UniversalRouter([
      {
        path: '/alpha',
        name: 'alpha-incomplete',
        load: () => {
          rootEvents.push('alpha-branch-load')
          return 'branch'
        },
        children: [{ path: '/deep', load: () => rootEvents.push('deep-load') }],
      },
      {
        path: '/alpha',
        name: 'alpha-complete',
        load: () => {
          rootEvents.push('alpha-win-load')
          return 'win'
        },
      },
    ])

    const rootResult = await rootRouter.load('/alpha')
    check(rootResult.matches.map((match) => match.route.name), ['alpha-complete'], 'later root sibling complete leaf wins')
    check(rootResult.matches[0].data, 'win', 'root sibling winner data')
    check(rootEvents, ['alpha-branch-load', 'alpha-win-load'], 'root-level failed branch side effects retained')
  },

  // -------------------------------------------------------------------------
  // errors: 404, original error identity from load/children, cycle and limit
  // codes/boundary, and rejected protocol/query/fragment redirect targets.
  // -------------------------------------------------------------------------
  async errors(check) {
    const missing = await catchError(() => new UniversalRouter([{ path: '/found', load: () => ({}) }]).load('/missing'))
    check(missing !== null, true, 'path without a complete leaf rejects')
    check(missing && missing.status, 404, 'not-found error has status 404')
    check(missing && missing.message, 'Route not found', 'not-found error message')

    const syncBoom = new Error('sync loader boom')
    const syncError = await catchError(() =>
      new UniversalRouter([{ path: '/boom', load: () => { throw syncBoom } }]).load('/boom'),
    )
    check(syncError === syncBoom, true, 'synchronous loader exception propagates as the same object')

    const asyncBoom = new Error('async loader boom')
    const asyncError = await catchError(() =>
      new UniversalRouter([{ path: '/aboom', load: async () => { throw asyncBoom } }]).load('/aboom'),
    )
    check(asyncError === asyncBoom, true, 'asynchronous loader rejection propagates as the same object')

    const childrenBoom = new Error('children factory boom')
    const childrenError = await catchError(() =>
      new UniversalRouter([{ path: '/c', children: async () => { throw childrenBoom } }]).load('/c'),
    )
    check(childrenError === childrenBoom, true, 'lazy children exception propagates as the same object')

    const branchBoom = new Error('explored branch boom')
    const branchError = await catchError(() =>
      new UniversalRouter([
        { path: '/a', load: () => { throw branchBoom } },
        { path: '/b', load: () => ({ ok: true }) },
      ]).load('/a'),
    )
    check(branchError === branchBoom, true, 'exception in an explored branch is not swallowed by fallback')

    const selfCycle = await catchError(() =>
      new UniversalRouter([{ path: '/loop', load: () => redirect('/loop') }]).load('/loop'),
    )
    check(selfCycle && selfCycle.code, 'REDIRECT_CYCLE', 'self redirect raises REDIRECT_CYCLE')

    const twoHopCycle = await catchError(() =>
      new UniversalRouter([
        { path: '/a', load: () => redirect('/b') },
        { path: '/b', load: () => redirect('/a') },
      ]).load('/a'),
    )
    check(twoHopCycle && twoHopCycle.code, 'REDIRECT_CYCLE', 'two-hop redirect cycle raises REDIRECT_CYCLE')

    const limitRoutes = []
    for (let i = 0; i <= 16; i += 1) {
      limitRoutes.push({ path: `/r${i}`, load: () => redirect(`/r${i + 1}`) })
    }
    limitRoutes.push({ path: '/r17', load: () => ({ terminal: true }) })
    const limitError = await catchError(() => new UniversalRouter(limitRoutes).load('/r0'))
    check(limitError && limitError.code, 'REDIRECT_LIMIT', 'seventeenth jump raises REDIRECT_LIMIT')

    const boundaryRoutes = []
    for (let i = 0; i < 16; i += 1) {
      boundaryRoutes.push({ path: `/q${i}`, load: () => redirect(`/q${i + 1}`) })
    }
    boundaryRoutes.push({ path: '/q16', load: () => ({ terminal: true }) })
    const boundary = await new UniversalRouter(boundaryRoutes).load('/q0')
    check(boundary.pathname, '/q16', 'exactly 16 redirect jumps are allowed')
    check(boundary.matches[0].data, { terminal: true }, 'terminal data reached at the jump boundary')

    const badTargets = [
      'https://example.com/path',
      '//example.com/path',
      '/path?x=1',
      '/path#frag',
      'mailto:foo@example.com',
    ]
    for (const target of badTargets) {
      const badError = await catchError(() =>
        new UniversalRouter([{ path: '/go', load: () => redirect(target) }]).load('/go'),
      )
      check(badError !== null, true, `protocol/query/fragment target is rejected: ${target}`)
    }
    const protocolError = await catchError(() =>
      new UniversalRouter([{ path: '/go', load: () => redirect('https://example.com') }]).load('/go'),
    )
    check(protocolError && protocolError.code, 'REDIRECT_INVALID', 'invalid redirect target gets a stable error code')
  },

  // -------------------------------------------------------------------------
  // parallel: two space loads run concurrently with independent gates; each
  // keeps its own params, config and lazy children without cross-talk.
  // -------------------------------------------------------------------------
  async parallel(check) {
    const gates = { acme: deferred(), beta: deferred() }
    const calls = []

    const router = new UniversalRouter([
      {
        path: '/spaces/:space',
        load: async (context) => {
          calls.push(`load:${context.params.space}`)
          await gates[context.params.space].promise
          return { space: context.params.space, config: `cfg-${context.params.space}` }
        },
        children: (context) => {
          calls.push(`children:${context.params.space}:${context.data.map((item) => item.config).join('|')}`)
          return [
            {
              path: '/overview',
              load: (ctx) => ({ page: 'overview', space: ctx.params.space, config: ctx.data[0].config }),
            },
          ]
        },
      },
    ])

    const acmePromise = router.load('/spaces/acme/overview')
    const betaPromise = router.load('/spaces/beta/overview')

    let acmeSettled = false
    let betaSettled = false
    acmePromise.then(() => {
      acmeSettled = true
    })
    betaPromise.then(() => {
      betaSettled = true
    })

    await tick()
    await tick()
    check(calls, ['load:acme', 'load:beta'], 'both parallel space loads start')
    check(acmeSettled, false, 'acme navigation is blocked on its own gate')
    check(betaSettled, false, 'beta navigation is blocked on its own gate')

    gates.beta.resolve()
    const betaResult = await betaPromise
    await tick()
    check(betaSettled, true, 'beta completes after its gate opens')
    check(acmeSettled, false, 'acme remains pending while beta finishes')
    check(betaResult.pathname, '/spaces/beta/overview', 'beta result pathname')
    check(betaResult.matches[0].params.space, 'beta', 'beta params isolated')
    check(betaResult.matches[0].data, { space: 'beta', config: 'cfg-beta' }, 'beta space data isolated')
    check(
      betaResult.matches[1].data,
      { page: 'overview', space: 'beta', config: 'cfg-beta' },
      'beta leaf data sees only beta ancestor data',
    )
    check(calls.indexOf('children:beta:cfg-beta'), 2, 'beta lazy children resolved with beta data')
    check(
      calls.some((call) => call.startsWith('children:acme')),
      false,
      'acme children stay unresolved until the acme gate',
    )

    gates.acme.resolve()
    const acmeResult = await acmePromise
    check(acmeSettled, true, 'acme completes after its gate opens')
    check(acmeResult.pathname, '/spaces/acme/overview', 'acme result pathname')
    check(acmeResult.matches[0].params.space, 'acme', 'acme params isolated')
    check(acmeResult.matches[0].data, { space: 'acme', config: 'cfg-acme' }, 'acme space data isolated')
    check(
      acmeResult.matches[1].data,
      { page: 'overview', space: 'acme', config: 'cfg-acme' },
      'acme leaf data sees only acme ancestor data',
    )
    check(
      calls,
      [
        'load:acme',
        'load:beta',
        'children:beta:cfg-beta',
        'children:acme:cfg-acme',
      ],
      'parallel interleaving keeps each space chain separate',
    )

    // A later independent call on the same router does not reuse the parallel
    // sessions' results.
    const again = await router.load('/spaces/acme/overview')
    check(calls.filter((call) => call === 'load:acme').length, 2, 'subsequent independent acme load runs again')
    check(again.matches[0].data, { space: 'acme', config: 'cfg-acme' }, 'later call returns fresh data')
    check(again.matches[0].data !== acmeResult.matches[0].data, true, 'parallel session data is not shared')
  },
}

export default cases
