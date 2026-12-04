import {createConsole} from '../task_support/host.mjs'

// test/path-watch.mjs — acceptance groups for Logger.watchPath.
// Every assertion goes through the runner-provided c.check(condition, message).

const tick = (ms = 25) => new Promise(resolve => setTimeout(resolve, ms))

async function newConsole(store) {
  const h = await createConsole()
  store.push(h)
  return h
}

async function closeAll(consoles) {
  for (const h of consoles) {
    try {
      await tick(20) // let throttled viewport timers flush against a live DOM
      h.close()
    } catch (e) {
      // Closing is cleanup; the group's own assertions already ran.
    }
  }
}

function controller(logger, handle) {
  return logger._pathWatch.watches.find(w => w.id === handle.id)
}

function eventsFor(logger, id) {
  const events = []
  logger.on('watchChange', payload => {
    if (payload.id === id) events.push(payload)
  })
  return events
}

function expectThrow(c, fn, ctor, message) {
  let thrown = null
  try {
    fn()
  } catch (e) {
    thrown = e
  }
  c.check(thrown instanceof ctor, `${message} (expected ${ctor.name}, got ${thrown && thrown.constructor.name})`)
  return thrown
}

function dataDescriptor(obj, key) {
  return Object.getOwnPropertyDescriptor(obj, key)
}

/* ------------------------------------------------------------------ */
/* registration                                                        */
/* ------------------------------------------------------------------ */

export async function registration(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger} = h
  try {
    c.check(typeof logger.watchPath === 'function', 'Logger exposes watchPath')

    // --- Invalid arguments -> TypeError ---------------------------------
    const badRoots = [null, undefined, 1, 'root', true, () => {}]
    for (const root of badRoots) {
      expectThrow(c, () => logger.watchPath(root, ['a']), TypeError,
        `root ${String(root)} must be rejected with TypeError`)
    }
    const goodRoot = {}
    const badPaths = [undefined, null, [], 'a', {}, 42, [1], [null], [true], [{}], [['a']], [Symbol]]
    for (const path of badPaths) {
      expectThrow(c, () => logger.watchPath(goodRoot, path), TypeError,
        `path ${JSON.stringify(path)} must be rejected with TypeError`)
    }

    // --- Segment descriptor problems -> RangeError, no leftovers ---------
    const rangeCases = [
      ['missing own property', {}, ['nope'], null],
      ['inherited property', Object.create({a: 1}), ['a'], null],
      ['accessor property', Object.defineProperty({}, 'a', {
        get() { return 1 }, configurable: true, enumerable: true
      }), ['a'], null],
      ['non-writable', Object.defineProperty({}, 'a', {
        value: 1, writable: false, configurable: true, enumerable: true
      }), ['a'], null],
      ['non-configurable', Object.defineProperty({}, 'a', {
        value: 1, writable: true, configurable: false, enumerable: true
      }), ['a'], null],
      ['bad deep segment', {ok: {v: 1}}, ['ok', 'missing'], 'ok']
    ]
    for (const [label, root, path, watchedKey] of rangeCases) {
      const logsBefore = logger._logs.length
      const watchesBefore = logger._pathWatch.watches.length
      const beforeDesc = dataDescriptor(root, path[0])
      const err = expectThrow(c, () => logger.watchPath(root, path), RangeError, label)
      c.check(!!err, `${label}: RangeError raised`)
      c.check(logger._logs.length === logsBefore, `${label}: no observation log left behind`)
      c.check(logger._pathWatch.watches.length === watchesBefore, `${label}: no watch registered`)
      c.check(logger._pathWatch.findUnit(root, path[0]) === null,
        `${label}: no shared interception unit installed`)
      const afterDesc = dataDescriptor(root, path[0])
      const descriptorUnchanged = beforeDesc === undefined
        ? afterDesc === undefined
        : afterDesc && afterDesc.get === beforeDesc.get && afterDesc.set === beforeDesc.set &&
          afterDesc.value === beforeDesc.value && afterDesc.writable === beforeDesc.writable &&
          afterDesc.enumerable === beforeDesc.enumerable &&
          afterDesc.configurable === beforeDesc.configurable
      c.check(descriptorUnchanged, `${label}: original descriptor untouched after failure`)
      if (watchedKey) {
        const d = dataDescriptor(root, watchedKey)
        c.check(!!d && 'value' in d && typeof d.get !== 'function',
          `${label}: earlier segment stays an untouched data property`)
      }
    }

    // --- Successful registration: shape, state, descriptors --------------
    const root = {name: 'r', n: 7}
    const sym = Symbol('symKey')
    root[sym] = 'sym-value'
    const arr = [{k: 1}]
    root.arr = arr

    const wNum = logger.watchPath(root, ['n'])
    c.check(wNum && typeof wNum.id === 'number' && wNum.id > 0, 'handle has numeric id')
    c.check(typeof wNum.getState === 'function' && typeof wNum.refresh === 'function' &&
      typeof wNum.stop === 'function', 'handle exposes getState/refresh/stop')
    c.check(wNum.getState().status === 'value' && wNum.getState().value === 7,
      'initial state is {status:"value", value}')

    const dNum = dataDescriptor(root, 'n')
    c.check(typeof dNum.get === 'function' && typeof dNum.set === 'function',
      'direct-assignment interception installed as accessor')
    c.check(dNum.enumerable === true && dNum.configurable === true,
      'wrapper keeps enumerable/configurable flags')
    c.check(root.n === 7, 'reads still return current value')
    root.n = 11
    c.check(root.n === 11 && wNum.getState().value === 11,
      'direct assignment stores caller value and watch follows')

    const wSym = logger.watchPath(root, [sym])
    c.check(wSym.getState().value === 'sym-value', 'Symbol key path supported')
    root[sym] = 'sym-changed'
    c.check(wSym.getState().value === 'sym-changed', 'Symbol key assignment tracked')

    const wArr = logger.watchPath(root, ['arr', '0', 'k'])
    c.check(wArr.getState().value === 1, 'array index segment path supported')
    arr[0].k = 5
    c.check(wArr.getState().value === 5, 'deep array assignment tracked')
    c.check(Array.isArray(arr) && dataDescriptor(arr, '0') !== undefined, 'array itself untouched as root')

    // Leaf undefined is a real value state, distinct from unavailable.
    const undefRoot = {u: undefined}
    const wUndef = logger.watchPath(undefRoot, ['u'])
    const undefState = wUndef.getState()
    c.check(undefState.status === 'value' && Object.prototype.hasOwnProperty.call(undefState, 'value') &&
      undefState.value === undefined, 'leaf undefined yields value state with value:undefined')

    // getState returns an independent snapshot preserving object identity.
    const leaf = {deep: 1}
    const idRoot = {leaf}
    const wId = logger.watchPath(idRoot, ['leaf'])
    const snap1 = wId.getState()
    snap1.status = 'mutated'
    snap1.value = null
    const snap2 = wId.getState()
    c.check(snap2.status === 'value' && snap2.value === leaf,
      'getState() returns independent state object and preserves value identity')

    // Registration itself publishes no watchChange.
    const regEvents = eventsFor(logger, wId.id)
    const wQuiet = logger.watchPath({q: 1}, ['q'])
    c.check(regEvents.length === 0, 'no watchChange emitted at registration')
    c.check(wQuiet.getState().value === 1, 'quiet watch initial value')

    // One shared log row per watch, attached to the Logger log machinery.
    const watchLogs = logger._logs.filter(l => l.type === 'watchPath')
    c.check(watchLogs.length === 6, 'six watch logs created before the console expression')

    // --- Console expression integration -----------------------------------
    logger.setGlobal('__regRoot', root)
    const fromConsole = logger._evalJs('window.watchPath(window.__regRoot, ["name"])')
    c.check(fromConsole && typeof fromConsole.getState === 'function',
      'watchPath is callable from console expressions via injected global')
    c.check(fromConsole.getState().value === 'r', 'console-created watch reads path')
    c.check(logger._pathWatch.watches.length === 7, 'console watch registered with manager')

    // --- stop restores original data descriptors with latest value --------
    wNum.stop()
    const restoredNum = dataDescriptor(root, 'n')
    c.check('value' in restoredNum && restoredNum.value === 11 &&
      restoredNum.writable === true && restoredNum.enumerable === true &&
      restoredNum.configurable === true, 'stop restores data descriptor with latest business value')

    wSym.stop()
    const restoredSym = dataDescriptor(root, sym)
    c.check('value' in restoredSym && restoredSym.value === 'sym-changed', 'symbol property restored')

    wArr.stop()
    const restoredK = dataDescriptor(arr[0], 'k')
    c.check('value' in restoredK && restoredK.value === 5, 'deep leaf restored with latest value')

    wUndef.stop()
    const restoredU = dataDescriptor(undefRoot, 'u')
    c.check('value' in restoredU && restoredU.value === undefined, 'undefined leaf property restored')

    wId.stop()
    wQuiet.stop()
    fromConsole.stop()

    const finalWatchLogs = logger._logs.filter(l => l.type === 'watchPath')
    c.check(finalWatchLogs.length === 7, 'stopped watch logs are retained for inspection')
  } finally {
    await closeAll(consoles)
  }
}

/* ------------------------------------------------------------------ */
/* rewire                                                              */
/* ------------------------------------------------------------------ */

export async function rewire(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger} = h
  try {
    const events = []
    logger.on('watchChange', p => events.push(p))

    // The canonical example from the spec.
    const a = {value: 7}
    const b = {value: 7}
    const root = {current: a}
    const w = logger.watchPath(root, ['current', 'value'])
    const wc = controller(logger, w)
    c.check(w.getState().status === 'value' && w.getState().value === 7, 'canonical initial leaf 7')

    root.current = b
    c.check(events.length === 0, 'branch swap with same leaf value publishes nothing')
    c.check(w.getState().value === 7, 'state still reads equal leaf')

    const da = dataDescriptor(a, 'value')
    c.check('value' in da && da.value === 7 && da.writable && da.configurable && da.enumerable,
      'old branch leaf subscription torn down and original descriptor restored')
    const db = dataDescriptor(b, 'value')
    c.check(typeof db.get === 'function' && typeof db.set === 'function',
      'new branch leaf is intercepted')
    c.check(root.current === b, 'read follows the new branch object identity')

    a.value = 8
    c.check(events.length === 0, 'write on detached old branch is not observed')
    b.value = 9
    c.check(events.length === 1, 'write on connected new branch produces exactly one event')
    c.check(events[0].id === w.id, 'event carries watch id')
    c.check(events[0].previous.status === 'value' && events[0].previous.value === 7,
      'previous state is 7')
    c.check(events[0].current.status === 'value' && events[0].current.value === 9,
      'current state is 9')

    c.check(wc.history.length === 1, 'one history record appended')
    c.check(wc.history[0].previous.value === 7 && wc.history[0].current.value === 9,
      'history holds the same state transition as the event')
    c.check(wc.ui.historyEl.children.length === 1, 'history rendered one entry inside the same log row')
    c.check(logger._logs.filter(l => l.type === 'watchPath').length === 1,
      'changes update the single observation log instead of inserting rows')

    // --- Invalid new branches: assignment succeeds, watch goes unavailable,
    //     the valid prefix keeps listening and recovery is automatic. ------
    const r2 = {cur: {v: 1}}
    const w2 = logger.watchPath(r2, ['cur', 'v'])
    const w2c = controller(logger, w2)
    const ev2 = eventsFor(logger, w2.id)

    r2.cur = 42 // primitive intermediate
    let st = w2.getState()
    c.check(st.status === 'unavailable' && st.at === 1,
      `primitive branch -> unavailable at first failed segment 1 (got ${JSON.stringify(st)})`)
    c.check(ev2.length === 1 && ev2[0].current.at === 1, 'unavailable transition published')
    c.check(r2.cur === 42, 'the business assignment still stored the caller value')
    c.check(typeof dataDescriptor(r2, 'cur').get === 'function', 'valid prefix segment still intercepted')

    r2.cur = {v: 2}
    st = w2.getState()
    c.check(st.status === 'value' && st.value === 2, 'legal branch restores value automatically')
    c.check(ev2.length === 2, 'recovery transition published')

    r2.cur = {} // missing leaf property
    st = w2.getState()
    c.check(st.status === 'unavailable' && st.at === 1, 'missing property branch -> unavailable at 1')

    r2.cur = {v: 3}
    c.check(w2.getState().value === 3, 'recover after missing-property branch')

    // Unsupported accessor descriptor on the new branch.
    let getterCalls = 0
    const acc = {}
    Object.defineProperty(acc, 'v', {
      get() { getterCalls++; return 1 },
      configurable: true,
      enumerable: true
    })
    r2.cur = acc
    c.check(r2.cur === acc, 'assignment to accessor-bearing branch succeeds')
    st = w2.getState()
    c.check(st.status === 'unavailable' && st.at === 1, 'accessor descriptor -> unavailable at 1')
    c.check(getterCalls === 0, 'rewire never executes an external getter')

    r2.cur = {v: 4}
    c.check(w2.getState().status === 'value' && w2.getState().value === 4,
      'recovery after unsupported descriptor branch')
    c.check(w2c.history.length >= 4, 'all state transitions recorded in history')

    w.stop()
    w2.stop()
  } finally {
    await closeAll(consoles)
  }
}

/* ------------------------------------------------------------------ */
/* alias_cycle                                                         */
/* ------------------------------------------------------------------ */

export async function alias_cycle(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger} = h
  try {
    // Two watches reaching the same leaf through alias routes share one unit.
    const leaf = {n: 0}
    const root = {x: leaf, y: leaf}
    const w1 = logger.watchPath(root, ['x', 'n'])
    const w2 = logger.watchPath(root, ['y', 'n'])
    const c1 = controller(logger, w1)
    const c2 = controller(logger, w2)
    const events = []
    logger.on('watchChange', p => events.push(p))

    leaf.n = 5
    c.check(events.length === 2, 'one shared-leaf assignment notifies both alias watches exactly once')
    c.check(events[0].id === w1.id && events[1].id === w2.id,
      'alias events follow registration order')
    c.check(events[0].current.value === 5 && events[1].current.value === 5, 'both aliases observe 5')

    const leafMap = logger._pathWatch.units.get(leaf)
    const sharedUnit = leafMap && leafMap.get('n')
    c.check(!!sharedUnit, 'one shared interception unit for (leaf, n)')
    c.check(leafMap.size === 1, 'only one unit per identity+key')
    c.check(c1.chain.has(sharedUnit) && c2.chain.has(sharedUnit), 'both watch chains reuse the unit')
    c.check(sharedUnit.watches.size === 2, 'shared unit refcount is two watches')

    // Object.is comparison rules.
    const nanRoot = {n: NaN}
    const wNan = logger.watchPath(nanRoot, ['n'])
    const nanEvents = eventsFor(logger, wNan.id)
    nanRoot.n = NaN
    c.check(nanEvents.length === 0, 'NaN -> NaN is not a change')

    const zeroRoot = {n: 0}
    const wZero = logger.watchPath(zeroRoot, ['n'])
    const zeroEvents = eventsFor(logger, wZero.id)
    zeroRoot.n = -0
    c.check(zeroEvents.length === 1, '0 -> -0 is a change under Object.is')
    c.check(Object.is(zeroEvents[0].current.value, -0), 'event carries -0 identity')

    const numRoot = {n: 0}
    const wNum = logger.watchPath(numRoot, ['n'])
    const numEvents = eventsFor(logger, wNum.id)
    numRoot.n = NaN
    c.check(numEvents.length === 1 && Number.isNaN(numEvents[0].current.value), '0 -> NaN is a change')
    numRoot.n = NaN
    c.check(numEvents.length === 1, 'NaN -> NaN still no further event')

    // A cyclic path where the same (identity,key) unit occurs at two depths.
    const x = {}
    const y = {a: x}
    x.b = y
    const cycleRoot = {a: x}
    const wCycle = logger.watchPath(cycleRoot, ['a', 'b', 'a', 'b'])
    const cc = controller(logger, wCycle)
    const cycleEvents = eventsFor(logger, wCycle.id)
    c.check(wCycle.getState().status === 'value' && wCycle.getState().value === y,
      'cyclic path resolves initial leaf y')

    const uxB = logger._pathWatch.units.get(x).get('b')
    c.check(!!uxB, 'unit for repeated property x.b exists')
    c.check(cc.chain.has(uxB), 'cyclic watch subscribes the repeated unit once as a Set member')

    const y2 = {a: x}
    x.b = y2 // one real assignment hits the repeated unit at two path depths
    c.check(cycleEvents.length === 1, 'cyclic repeated hit records at most one event per watch')
    c.check(cycleEvents[0].previous.value === y && cycleEvents[0].current.value === y2,
      'cyclic event transitions y -> y2')
    c.check(cc.history.length === 1, 'cyclic change appended one history record')
    c.check(logger._pathWatch.units.get(x).get('b') === uxB, 'same shared unit reused after cycle rewire')

    // Break the cycle with a primitive, then restore a legal cyclic branch.
    x.b = 7
    const broken = wCycle.getState()
    c.check(broken.status === 'unavailable' && broken.at === 2,
      `cycle breaks at segment index 2 (got ${JSON.stringify(broken)})`)
    x.b = {a: x}
    const recovered = wCycle.getState()
    c.check(recovered.status === 'value' && !!recovered.value && recovered.value.a === x,
      'cyclic path recovers to a legal branch')

    w1.stop()
    w2.stop()
    wNan.stop()
    wZero.stop()
    wNum.stop()
    wCycle.stop()
    c.check(sharedUnit.watches.size === 0 || !sharedUnit.alive, 'alias units released after stops')
  } finally {
    await closeAll(consoles)
  }
}

/* ------------------------------------------------------------------ */
/* notifications                                                       */
/* ------------------------------------------------------------------ */

export async function notifications(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger} = h
  try {
    // Batch ordering by registration order for one assignment hitting several
    // watches that share the same unit.
    const root = {s: 1}
    const wA = logger.watchPath(root, ['s'])
    const wB = logger.watchPath(root, ['s'])
    const order = []
    logger.on('watchChange', p => order.push({id: p.id, value: p.current.value}))

    root.s = 2
    c.check(order.length === 2 && order[0].id === wA.id && order[1].id === wB.id,
      'one assignment publishes to shared-unit watches in registration order')
    c.check(order[0].value === 2 && order[1].value === 2, 'batch payloads carry new value')

    // Reentrant assignment inside a listener: the current batch finishes first,
    // then queued batches flush in assignment occurrence order, never merged.
    const R = {leaf: {n: 0}, q1: 0, q2: 0, a: 0, b: 0}
    const w1 = logger.watchPath(R, ['leaf', 'n'])
    const w2 = logger.watchPath(R, ['leaf', 'n'])
    const w3 = logger.watchPath(R, ['q1'])
    const w4 = logger.watchPath(R, ['q2'])
    const wA2 = logger.watchPath(R, ['a'])
    const wB2 = logger.watchPath(R, ['b'])
    const bEvents = eventsFor(logger, wB2.id)
    const seq = []
    logger.on('watchChange', p => {
      seq.push(p.id)
      if (p.id === w1.id && p.current.value === 9) R.q1 = 1
      if (p.id === w2.id && p.current.value === 9) R.q2 = 1
      if (p.id === wA2.id && p.current.value === 1) R.b = 2
    })

    R.leaf.n = 9
    c.check(seq.join(',') === [w1.id, w2.id, w3.id, w4.id].join(','),
      'batches flush in registration/assignment order without merging')
    c.check(seq.indexOf(w1.id) < seq.indexOf(w2.id), 'shared batch ordered w1 before w2')
    c.check(seq.indexOf(w2.id) < seq.indexOf(w3.id), 'queued q1 assignment notified after whole current batch')
    c.check(seq.indexOf(w3.id) < seq.indexOf(w4.id), 'queued q2 assignment follows in occurrence order')
    c.check(seq.filter(id => id === w3.id).length === 1 && seq.filter(id => id === w4.id).length === 1,
      'queued changes are published as separate events, not merged')

    R.a = 1
    c.check(seq.slice(-2).join(',') === [wA2.id, wB2.id].join(','),
      'listener-triggered assignment on another path is delivered after its batch')
    c.check(bEvents.length === 1 && bEvents[0].current.value === 2,
      'reentrant assignment value reaches its watch')

    // A watch stopped from inside a callback gets no later queued notification.
    const S = {a: 0, b: 0}
    const s1 = logger.watchPath(S, ['a'])
    const s2 = logger.watchPath(S, ['b'])
    const s2Events = eventsFor(logger, s2.id)
    logger.on('watchChange', p => {
      if (p.id === s1.id && p.current.value === 1) {
        s2.stop()
        S.b = 1
      }
    })
    S.a = 1
    c.check(s2Events.length === 0, 'stopped-mid-callback watch receives no queued notification')
    c.check(dataDescriptor(S, 'b') && 'value' in dataDescriptor(S, 'b'),
      'stopped watch released its property descriptor')
    c.check(S.b === 1, 'assignment after stop still stores value')

    // A watch that stops itself from inside its own listener: the current
    // notification completes and the assignment survives descriptor restore.
    const U = {z: 0}
    const u1 = logger.watchPath(U, ['z'])
    let selfStopEvents = 0
    logger.on('watchChange', p => {
      if (p.id === u1.id) {
        selfStopEvents++
        u1.stop()
      }
    })
    let selfAssignThrew = false
    try {
      U.z = 7
    } catch (e) {
      selfAssignThrew = true
    }
    c.check(selfAssignThrew === false, 'self-stop inside a listener does not break the assignment')
    c.check(selfStopEvents === 1, 'self-stopping watch still receives its current notification')
    const dU = dataDescriptor(U, 'z')
    c.check('value' in dU && dU.value === 7 && dU.writable && dU.configurable,
      'self-stop restores the data descriptor with the assigned latest value')

    // State-change rule for unavailable `at` progression on a 3-segment path.
    const T = {a: {b: {c: 1}}}
    const wT = logger.watchPath(T, ['a', 'b', 'c'])
    const tEvents = eventsFor(logger, wT.id)
    T.a = 123 // fails at segment 1 (key b on primitive)
    c.check(wT.getState().at === 1 && tEvents[0].current.at === 1, 'at=1 when intermediate is primitive')
    T.a = {b: 456} // segment 1 resolves to primitive b; segment 2 fails at 2
    c.check(wT.getState().status === 'unavailable' && wT.getState().at === 2,
      'at advances to 2 when the next leaf parent is primitive')
    c.check(tEvents.length === 2, 'at change publishes')
    T.a = {b: {c: 7}}
    c.check(wT.getState().status === 'value' && wT.getState().value === 7, 'full recovery publishes value')
    c.check(tEvents.length === 3, 'recovery transition published')
    T.a = {b: {c: 7}} // same leaf value, new branch identity but primitive equal
    c.check(tEvents.length === 3, 'equal leaf across branch swap does not publish')

    wA.stop(); wB.stop(); w1.stop(); w2.stop(); w3.stop(); w4.stop()
    wA2.stop(); wB2.stop(); s1.stop(); s2.stop(); wT.stop()
  } finally {
    await closeAll(consoles)
  }

  // Listener isolation and watchError reporting in a fresh console.
  const errConsoles = []
  const h2 = await newConsole(errConsoles)
  const lg = h2.logger
  try {
    const watchErrors = []
    lg.on('watchError', e => watchErrors.push(e))
    lg.on('watchError', () => { throw new Error('watchError listener boom') })

    const changeEvents = []
    const leaf = {n: 0}
    const r = {a: leaf, b: leaf}
    const e1 = lg.watchPath(r, ['a', 'n'])
    const e2 = lg.watchPath(r, ['b', 'n'])
    const cE1 = controller(lg, e1)

    lg.on('watchChange', p => {
      changeEvents.push(p.id)
      if (p.id === e1.id) throw new Error('watchChange listener boom')
    })

    let assignmentThrew = false
    try {
      leaf.n = 1
    } catch (e) {
      assignmentThrew = true
    }
    c.check(assignmentThrew === false, 'a throwing listener does not roll back or escape the assignment')
    c.check(changeEvents.length === 2 && changeEvents[0] === e1.id && changeEvents[1] === e2.id,
      'other watches still receive their notifications after a listener throw')
    c.check(watchErrors.length === 1, 'watchError emitted exactly once for the failing change listener')
    c.check(watchErrors[0].id === e1.id, 'watchError payload carries the failing watch id')
    c.check(watchErrors[0].error && watchErrors[0].error.message === 'watchChange listener boom',
      'watchError carries the original error')
    c.check(cE1.history.length === 1, 'history still records the transition despite listener failure')
    c.check(leaf.n === 1, 'business value was committed')

    leaf.n = 2
    c.check(changeEvents.length === 4, 'subsequent assignments keep notifying all watches')
    c.check(watchErrors.length === 2, 'each failing notification reports watchError once')
    c.check(watchErrors.every(e => e.error && e.error.message === 'watchChange listener boom'),
      'watchError listener throw never escapes or recursively publishes')

    e1.stop()
    e2.stop()
  } finally {
    await closeAll(errConsoles)
  }
}

/* ------------------------------------------------------------------ */
/* ownership                                                           */
/* ------------------------------------------------------------------ */

export async function ownership(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger} = h
  try {
    // Shared subscription: exit one subscriber at a time.
    const obj = {}
    Object.defineProperty(obj, 'k', {
      value: 1, writable: true, configurable: true, enumerable: false
    })
    const root = {obj}
    const w1 = logger.watchPath(root, ['obj', 'k'])
    const w2 = logger.watchPath(root, ['obj', 'k'])
    const unit = logger._pathWatch.units.get(obj).get('k')
    c.check(!!unit && unit.watches.size === 2, 'two watches share one unit with refcount 2')
    c.check(dataDescriptor(obj, 'k').enumerable === false,
      'interceptor preserves non-enumerable flag')

    obj.k = 10
    c.check(w1.getState().value === 10 && w2.getState().value === 10, 'both watches see assigned value')

    w1.stop()
    c.check(unit.watches.size === 1, 'after first stop one subscriber remains')
    let d = dataDescriptor(obj, 'k')
    c.check(typeof d.get === 'function', 'property stays intercepted while another watch uses it')

    obj.k = 20
    c.check(w2.getState().value === 20, 'remaining watch still receives direct assignments')

    let idempotent = true
    try {
      w1.stop()
      w1.stop()
    } catch (e) {
      idempotent = false
    }
    c.check(idempotent, 'stop is idempotent')

    w2.stop()
    d = dataDescriptor(obj, 'k')
    c.check('value' in d && d.value === 20,
      'last subscriber restores latest business value (not first registration value)')
    c.check(d.writable === true && d.configurable === true && d.enumerable === false,
      'restored descriptor keeps original writable/configurable/enumerable flags')
    c.check(logger._pathWatch.units.get(obj)?.get('k') == null, 'unit registry entry removed')

    // External Object.defineProperty replacing the wrapper: stop must not
    // overwrite the new descriptor.
    const target = {v: 1}
    const rr = {t: target}
    const wExt = logger.watchPath(rr, ['t', 'v'])
    Object.defineProperty(target, 'v', {
      value: 42, writable: true, configurable: true, enumerable: true
    })
    wExt.stop()
    const dExt = dataDescriptor(target, 'v')
    c.check('value' in dExt && dExt.value === 42 && dExt.enumerable === true,
      'stop does not overwrite an externally replaced descriptor')

    // refresh(): reconcile against current descriptors, drop lost ownership,
    // rewire, notify by the same rules, and never execute getters.
    const good = {v: 7}
    const rootR = {cur: good}
    const wR = logger.watchPath(rootR, ['cur', 'v'])
    const cR = controller(logger, wR)
    const oldMiddleUnit = logger._pathWatch.units.get(rootR).get('cur')
    const refreshEvents = eventsFor(logger, wR.id)

    let getterCalls = 0
    const bad = {}
    Object.defineProperty(bad, 'v', {
      get() { getterCalls++; throw new Error('getter must not run during refresh') },
      configurable: true,
      enumerable: true
    })
    // Bypass the middle wrapper with an external defineProperty.
    Object.defineProperty(rootR, 'cur', {
      value: bad, writable: true, configurable: true, enumerable: true
    })
    c.check(wR.getState().value === 7, 'stale watch still holds last good state before refresh')

    let refreshThrew = false
    try {
      wR.refresh()
    } catch (e) {
      refreshThrew = true
    }
    c.check(refreshThrew === false, 'refresh does not throw on unsupported descriptor')
    c.check(getterCalls === 0, 'refresh inspects descriptors without executing accessors')
    c.check(wR.getState().status === 'unavailable' && wR.getState().at === 1,
      'refresh reports the unsupported leaf at segment 1')
    c.check(refreshEvents.length === 1 && refreshEvents[0].current.at === 1,
      'refresh publishes the same kind of state change')
    const newMiddleUnit = logger._pathWatch.units.get(rootR).get('cur')
    c.check(newMiddleUnit && newMiddleUnit !== oldMiddleUnit,
      'refresh retires the ownership-lost unit and installs a fresh shared unit')
    c.check(cR.chain.has(newMiddleUnit), 'watch chain rewired to the current property')

    // Re-point to a legal branch via defineProperty and refresh again.
    const good2 = {v: 9}
    Object.defineProperty(rootR, 'cur', {
      value: good2, writable: true, configurable: true, enumerable: true
    })
    wR.refresh()
    c.check(wR.getState().status === 'value' && wR.getState().value === 9,
      'refresh rewires to the current legal branch')
    c.check(refreshEvents.length === 2 && refreshEvents[1].current.value === 9,
      'refresh recovery is published with same rules')

    const liveAfterRefresh = eventsFor(logger, wR.id)
    good2.v = 10
    c.check(liveAfterRefresh.length === 1 && liveAfterRefresh[0].previous.value === 9 &&
      liveAfterRefresh[0].current.value === 10, 'post-refresh direct assignments are observed')

    // refresh on an unchanged-but-externally-swapped equal leaf moves deps
    // without an event.
    const a3 = {v: 7}
    const b3 = {v: 7}
    const root3 = {cur: a3}
    const w3 = logger.watchPath(root3, ['cur', 'v'])
    const ev3 = eventsFor(logger, w3.id)
    Object.defineProperty(root3, 'cur', {
      value: b3, writable: true, configurable: true, enumerable: true
    })
    w3.refresh()
    c.check(ev3.length === 0, 'refresh branch swap with equal leaf publishes nothing')
    b3.v = 11
    c.check(ev3.length === 1 && ev3[0].current.value === 11,
      'refresh moved dependencies to the new branch')

    wR.stop()
    w3.stop()
  } finally {
    await closeAll(consoles)
  }
}

/* ------------------------------------------------------------------ */
/* legacy                                                              */
/* ------------------------------------------------------------------ */

export async function legacy(c) {
  const consoles = []
  const h = await newConsole(consoles)
  const {logger, element} = h
  try {
    // Original Logger/Log behavior keeps working alongside watch logs.
    logger.log('head\na\nb')
    logger.log('middle')
    logger.log('tail\nz')
    c.check(logger._logs.length === 3, 'legacy multiline logs still produced')
    c.check(logger._logs[0].text() === 'head\na\nb', 'full multiline text intact')
    logger.log('tail\nz')
    c.check(logger._logs.length === 3 && logger._logs[2].count === 2, 'duplicate merge still works')

    logger.groupCollapsed('group')
    logger.log('hidden')
    logger.groupEnd()
    const header = logger._logs[3]
    const child = logger._logs[4]
    c.check(child.collapsed === true && !logger._displayLogs.includes(child),
      'collapsed group hides its child')
    logger.toggleGroup(header)
    c.check(!child.collapsed && logger._displayLogs.includes(child), 'group opens as before')

    // Watch log participates in the same Log list and viewport display list.
    const root = {v: 1}
    const w = logger.watchPath(root, ['v'])
    const wc = controller(logger, w)
    const wl = wc.log
    const ui = wc.ui
    c.check(!!wl && wl.type === 'watchPath' && wl.el.log === wl, 'watch log is a real Log instance')
    c.check(logger._logs.includes(wl), 'watch log lives in Logger._logs')
    c.check(logger._displayLogs.includes(wl), 'watch log participates in _displayLogs')
    c.check(!!ui.stopBtn && !!ui.refreshBtn && !!ui.toggle && !!ui.historyEl && !!ui.caret,
      'stop/refresh/history controls rendered')

    c.check(ui.historyEl.classList.contains('eruda-hidden'), 'history starts collapsed')
    ui.toggle.click()
    c.check(!ui.historyEl.classList.contains('eruda-hidden'), 'history expand control opens history')
    ui.toggle.click()
    c.check(ui.historyEl.classList.contains('eruda-hidden'), 'history expand control collapses')

    const chainBeforeRefreshClick = wc.chain.size
    ui.refreshBtn.click()
    c.check(wc.stopped === false && wc.chain.size === chainBeforeRefreshClick,
      'row refresh control re-checks path without stopping or duplicating subscriptions')
    c.check(ui.refreshBtn.disabled === false && ui.stopBtn.disabled === false,
      'active watch controls stay enabled')

    root.v = 2
    c.check(wc.history.length === 1 && ui.historyEl.children.length === 1,
      'change appends history entry to the same row')
    c.check(logger._logs.filter(l => l.type === 'watchPath').length === 1,
      'no extra row inserted on change')

    // Viewport rendering uses the Log size metadata and mounts the watch row.
    for (const row of logger._displayLogs) {
      row.height = 40
      row.width = 320
    }
    // Six 40px rows against an 80px viewport; scroll so the final watch row
    // falls inside the [top, bottom] band of the zero-tolerance algorithm.
    element.scrollTop = 160
    logger._renderViewport({topTolerance: 0, bottomTolerance: 0})
    c.check(logger._el.children.length > 0, 'viewport mounts rows')
    c.check(logger._el.contains(wl.el), 'watch row is mounted by the viewport')

    const chainSize = wc.chain.size
    const refCounts = [...wc.chain].map(u => u.watches.size)

    element.scrollTop = 0
    logger._renderViewport({topTolerance: 0, bottomTolerance: 0})
    c.check(!logger._el.contains(wl.el), 'watch row unmounts when scrolled away')
    element.scrollTop = 160
    logger._renderViewport({topTolerance: 0, bottomTolerance: 0})
    c.check(logger._el.contains(wl.el), 'watch row remounts after scrolling back')
    c.check(wc.chain.size === chainSize, 'scroll round-trip does not re-subscribe')
    c.check([...wc.chain].every((u, i) => u.watches.size === refCounts[i]),
      'unit refcounts unchanged by viewport remount')

    ui.toggle.click()
    c.check(!ui.historyEl.classList.contains('eruda-hidden'), 'history expands after viewport round-trip')
    c.check(wc.chain.size === chainSize, 'expanding history does not create subscriptions')
    ui.toggle.click()

    // Stop keeps the last state and the row for inspection.
    w.stop()
    c.check(wc.stopped === true, 'handle stop marks controller stopped')
    c.check(logger._logs.includes(wl), 'stopped watch log is retained')
    c.check(w.getState().status === 'value' && w.getState().value === 2,
      'last state remains readable after stop')
    c.check(dataDescriptor(root, 'v') && 'value' in dataDescriptor(root, 'v'),
      'stop restored the business property descriptor')

    // The on-row stop control works as well.
    const w2 = logger.watchPath(root, ['v'])
    const wc2 = controller(logger, w2)
    c.check(wc2.stopped === false, 'second watch starts active')
    wc2.ui.stopBtn.click()
    c.check(wc2.stopped === true, 'row stop button stops its own watch')
  } finally {
    await closeAll(consoles)
  }

  // maxNum overflow eviction stops only the evicted watch's observation.
  const maxConsoles = []
  const hm = await newConsole(maxConsoles)
  const lm = hm.logger
  try {
    const R = {a: 1, b: 2}
    const wA = lm.watchPath(R, ['a'])
    const wB = lm.watchPath(R, ['b'])
    const cA = controller(lm, wA)
    const cB = controller(lm, wB)
    const ids = []
    lm.on('watchChange', p => ids.push(p.id))

    lm.maxNum(3)
    lm.log('x1')
    lm.log('x2') // overflow shifts the oldest log = wA's watch row
    c.check(cA.stopped === true, 'maxNum insert-overflow stops the evicted watch')
    c.check(cB.stopped === false, 'other watch survives eviction')
    c.check(!lm._logs.includes(cA.log), 'evicted watch log removed from _logs')

    R.a = 100
    R.b = 200
    c.check(ids.includes(wB.id) && !ids.includes(wA.id),
      'only the surviving watch keeps notifying after eviction')

    // maxNum() slicing path also reconciles stopped watches.
    const wC = lm.watchPath(R, ['a'])
    const cC = controller(lm, wC)
    lm.maxNum(2)
    c.check(cB.stopped === true, 'maxNum() slice stops watches whose logs were trimmed')
    c.check(cC.stopped === false && lm._logs.includes(cC.log), 'trimmed-away watch only is stopped')
    const cEvents = eventsFor(lm, wC.id)
    R.a = 300
    c.check(cEvents.length === 1 && cEvents[0].current.value === 300,
      'watch retained by maxNum slice still observes')
    c.check(lm._logs.length === 2, 'maxNum keeps exactly the requested number of logs')
  } finally {
    await closeAll(maxConsoles)
  }

  // silentClear and clear stop the watches they remove.
  const clearConsoles = []
  const hc = await newConsole(clearConsoles)
  const lc = hc.logger
  try {
    const R3 = {v: 1}
    const w3 = lc.watchPath(R3, ['v'])
    const c3 = controller(lc, w3)
    let count3 = 0
    lc.on('watchChange', () => { count3++ })

    lc.silentClear()
    c.check(c3.stopped === true, 'silentClear stops the belonging watch')
    c.check(lc._logs.length === 0, 'silentClear empties logs')
    R3.v = 2
    c.check(count3 === 0, 'no notifications after silentClear')

    const w4 = lc.watchPath({v: 1}, ['v'])
    const c4 = controller(lc, w4)
    lc.clear()
    c.check(c4.stopped === true, 'clear() stops the belonging watch')
    c.check(lc._logs.length === 1 && lc._logs[0].type === 'log',
      'clear() leaves the "Console was cleared" log')
    c.check(typeof lc.watchPath === 'function', 'watchPath remains available after clear')
  } finally {
    await closeAll(clearConsoles)
  }
}
