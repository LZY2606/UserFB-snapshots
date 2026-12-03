// This file consistently uses `let` keyword instead of `const` for reducing the bundle size.

// Global variables - aliasing some builtin symbols to reduce the bundle size.
let protoOf = Object.getPrototypeOf
let changedStates, derivedStates, curDeps, curNewDerives, alwaysConnectedDom = {isConnected: 1}
let gcCycleInMs = 1000, statesToGc, propSetterCache = {}
let objProto = protoOf(alwaysConnectedDom), funcProto = protoOf(protoOf), _undefined

// Stack of frames governing the bind/derive calls being created or recomputed. A frame pins
// the nearest error boundary (for failure attribution) and the dependency track that new
// bindings/listeners belong to (for teardown). They differ while a boundary builds its
// fallback: errors propagate to the parent boundary, but the subscriptions still belong to
// the failing boundary so a later reset can clean them up.
let frames = []
let curBoundary = () => frames.at(-1)?.boundary
let curTrack = () => frames.at(-1)?.track
let curOwner = () => frames.at(-1)?.owner
let curSource = fallback => frames.at(-1)?.source ?? fallback
// `owner` is the boundary whose track collects new subscriptions. It differs from
// `boundary` while a fallback is built: errors attribute to the parent frame, but a nested
// boundary created inside the fallback must still be torn down with the failing boundary.
let pushFrame = (boundary, track, source, owner = boundary) =>
  frames.push({boundary, track: track ?? boundary?._track, source, owner})
let popFrame = depth => { frames.length = depth }

// Sentinel returned when a boundary took over a synchronous failure.
let BINDING_FAILED = Symbol("bindingFailed")
// Thrown after a boundary fails so the whole render attempt unwinds instead of leaving
// partially-built sibling subscriptions behind. It carries the boundary that owns it.
let ABORT = {_isAbort: 1}
// Failure source categories passed to the error callback alongside the original Error.
let SOURCE_RENDER = "render", SOURCE_BINDING = "binding", SOURCE_DERIVE = "derive"
// Id of the DOM update flush currently running; boundary-owned entries born inside a flush
// already reflect the latest state values and must not be re-run by the same flush.
let curFlushId = 0

let addAndScheduleOnFirst = (set, s, f, waitMs) =>
  (set ?? (waitMs ? setTimeout(f, waitMs) : queueMicrotask(f), new Set)).add(s)

let removeEntry = (arr, entry) => {
  let i = arr.indexOf(entry)
  i >= 0 && arr.splice(i, 1)
}

let runAndCaptureDeps = (f, deps, arg, boundary, source) => {
  let prevDeps = curDeps
  curDeps = deps
  try {
    return f(arg)
  } catch (e) {
    // ABORT is boundary control flow, not a user error: ancestor bind/derive frames must let
    // it travel to the entry point that owns the failing boundary instead of re-reporting it.
    if (e === ABORT) throw e
    // Without a boundary, keep the historical behavior: log and hand back the old value.
    if (!boundary) {
      console.error(e)
      return arg
    }
    // fail() returns false when the fallback itself threw and the failure was propagated
    // to an outer boundary; in that case ABORT already points at the outer boundary.
    if (boundary.fail(e, source)) ABORT._boundary = boundary
    throw ABORT
  } finally {
    curDeps = prevDeps
  }
}

let keepConnected = l => l.filter(b => b._dom?.isConnected)

let addStatesToGc = d => statesToGc = addAndScheduleOnFirst(statesToGc, d, () => {
  for (let s of statesToGc)
    s._bindings = keepConnected(s._bindings),
    s._listeners = keepConnected(s._listeners)
  statesToGc = _undefined
}, gcCycleInMs)

let stateProto = {
  get val() {
    curDeps?._getters?.add(this)
    return this.rawVal
  },

  get oldVal() {
    curDeps?._getters?.add(this)
    return this._oldVal
  },

  set val(v) {
    curDeps?._setters?.add(this)
    if (v !== this.rawVal) {
      this.rawVal = v
      this._bindings.length + this._listeners.length ?
        (derivedStates?.add(this), changedStates = addAndScheduleOnFirst(changedStates, this, updateDoms)) :
        this._oldVal = v
    }
  },
}

let state = initVal => ({
  __proto__: stateProto,
  rawVal: initVal,
  _oldVal: initVal,
  _bindings: [],
  _listeners: [],
})

// Tear down every binding/derive subscription owned by a boundary generation, including
// subscriptions hidden inside nested boundary subtrees, so a failed or superseded attempt
// cannot leave invisible subscribers behind.
let teardownTrack = boundary => {
  for (let child of boundary._children) teardownTrack(child)
  boundary._children.clear()
  for (let b of boundary._track.bindings)
    for (let d of b._deps) removeEntry(d._bindings, b)
  for (let l of boundary._track.listeners)
    for (let d of l._deps) removeEntry(d._listeners, l)
  boundary._track.bindings.clear()
  boundary._track.listeners.clear()
}

let freshTrack = () => ({bindings: new Set, listeners: new Set})

let bind = (f, dom, boundary = curBoundary(), source = curSource(SOURCE_BINDING)) => {
  let deps = {_getters: new Set, _setters: new Set}
  let binding = {
    f, _boundary: boundary, _gen: boundary?._gen,
    _track: curTrack(), _flush: curFlushId, _deps: deps._getters,
  }
  binding._track?.bindings.add(binding)
  let prevNewDerives = curNewDerives
  curNewDerives = []
  try {
    let newDom = runAndCaptureDeps(f, deps, dom, boundary, source)
    newDom = (newDom ?? document).nodeType ? newDom : new Text(newDom)
    for (let d of deps._getters)
      deps._setters.has(d) || (addStatesToGc(d), d._bindings.push(binding))
    for (let l of curNewDerives) l._dom = newDom
    return binding._dom = newDom
  } finally {
    curNewDerives = prevNewDerives
  }
}

let derive = (f, s = state(), dom, boundary = curBoundary(), source = curSource(SOURCE_DERIVE)) => {
  let deps = {_getters: new Set, _setters: new Set}
  let listener = {
    f, s, _boundary: boundary, _gen: boundary?._gen,
    _track: curTrack(), _flush: curFlushId, _deps: deps._getters,
  }
  listener._dom = dom ?? curNewDerives?.push(listener) ?? alwaysConnectedDom
  listener._track?.listeners.add(listener)
  let result = runAndCaptureDeps(f, deps, s.rawVal, boundary, source)
  s.val = result
  for (let d of deps._getters)
    deps._setters.has(d) || (addStatesToGc(d), d._listeners.push(listener))
  return s
}

let add = (dom, ...children) => {
  for (let c of children.flat(Infinity)) {
    let protoOfC = protoOf(c ?? 0)
    let child = protoOfC === stateProto ? bind(() => c.val) :
      protoOfC === funcProto ? bind(c) : c
    child != _undefined && child !== BINDING_FAILED && dom.append(child)
  }
  return dom
}

let tag = (ns, name, ...args) => {
  let [{is, ...props}, ...children] = protoOf(args[0] ?? 0) === objProto ? args : [{}, ...args]
  let dom = ns ? document.createElementNS(ns, name, {is}) : document.createElement(name, {is})
  for (let [k, v] of Object.entries(props)) {
    let getPropDescriptor = proto => proto &&
      (Object.getOwnPropertyDescriptor(proto, k) ?? getPropDescriptor(protoOf(proto)))
    let propSetter = !ns && !is && !name.includes("-") ?
      propSetterCache[name + "," + k] ??= getPropDescriptor(protoOf(dom))?.set ?? 0 :
      getPropDescriptor(protoOf(dom))?.set
    let isEvent = k.startsWith("on")
    let setter = isEvent ?
      (v, oldV) => {
        let event = k.slice(2)
        dom.removeEventListener(event, oldV)
        dom.addEventListener(event, v)
      } :
      propSetter ? propSetter.bind(dom) : dom.setAttribute.bind(dom, k)
    let protoOfV = protoOf(v ?? 0)
    isEvent || protoOfV === funcProto && (v = derive(v, _undefined, dom), protoOfV = stateProto)
    protoOfV === stateProto ? bind(() => (setter(v.val, v._oldVal), dom)) : setter(v)
  }
  return add(dom, children)
}

let handler = ns => ({get: (_, name) => tag.bind(_undefined, ns, name)})

let update = (dom, newDom) => newDom ? newDom !== dom && dom.replaceWith(newDom) : dom.remove()

// Nested error boundary. Synchronous failures thrown by the initial render, a DOM binding
// recomputation or a derive recomputation are attributed to the nearest boundary that was
// active when the binding was created, regardless of which sibling is currently flushing.
// Event handlers and rejected promises are intentionally out of scope.
let errorBoundary = ({render, fallback, resetKey, onError = (e, source) => console.error(e, source)}) => {
  let parent = curBoundary()
  let anchor = document.createTextNode("")
  // Before the boundary is connected, both the anchor and its content live in this fragment
  // so returning it from a tag child inserts the whole subtree, not just the anchor.
  let frag = document.createDocumentFragment()
  frag.append(anchor)
  let boundary = {
    _gen: 0,
    _track: freshTrack(),
    _children: new Set,
    _failed: false,
    _seenConnected: false,
    _onError: onError,
  }
  // Register with the boundary owning the current track (which may be a failing boundary
  // whose fallback we are building), so resets tear this subtree down deterministically.
  let owner = curOwner() ?? parent
  owner && owner._children.add(boundary)

  let mount = node => {
    // If the boundary has already been unmounted while an update was pending, the error
    // report still stands, but the replacement must never be inserted back into the page.
    if (boundary._seenConnected && !anchor.isConnected) return
    anchor.isConnected && (boundary._seenConnected = true)
    // The content always lives immediately after the anchor (inside the document or the
    // pre-connect fragment), so look it up live: a prior reactive update may have replaced
    // the node this boundary used to hold a reference to.
    let old = anchor.nextSibling
    if (old && old !== node) old.replaceWith(node)
    else if (!old) anchor.isConnected ? anchor.after(node) : frag.append(node)
  }

  let renderOnce = () => {
    let depth = frames.length
    pushFrame(boundary, boundary._track, SOURCE_RENDER)
    try {
      return bind(() => render() ?? new Text(""), anchor, boundary, SOURCE_RENDER)
    } catch (abort) {
      if (abort === ABORT && abort._boundary === boundary) return BINDING_FAILED
      throw abort
    } finally {
      popFrame(depth)
    }
  }

  // Returns false if the fallback itself threw and the failure was handed to an outer
  // boundary; otherwise the fallback (or nothing, when detached) was mounted successfully.
  boundary.fail = (e, source) => {
    boundary._onError(e, source)
    if (boundary._failed) return true
    boundary._failed = true
    teardownTrack(boundary)
    boundary._gen++
    boundary._track = freshTrack()
    // Fallback runs with the *parent* boundary on the frame stack so a fallback failure
    // propagates outward exactly once instead of re-entering this boundary. Its
    // subscriptions are still tracked here so the next reset can clean them up.
    let depth = frames.length
    pushFrame(parent, boundary._track, SOURCE_RENDER, boundary)
    let fb
    try {
      fb = bind(() => fallback() ?? new Text(""), anchor, parent, SOURCE_RENDER)
    } catch (abort) {
      popFrame(depth)
      if (abort === ABORT) return false
      throw abort
    }
    popFrame(depth)
    if (fb === BINDING_FAILED) return false
    mount(fb)
    return true
  }

  boundary.reset = () => {
    if (boundary._seenConnected && !anchor.isConnected) return
    anchor.isConnected && (boundary._seenConnected = true)
    teardownTrack(boundary)
    boundary._gen++
    boundary._track = freshTrack()
    boundary._failed = false
    let node = renderOnce()
    if (node !== BINDING_FAILED) mount(node)
  }

  let firstNode = renderOnce()
  if (firstNode === BINDING_FAILED) {
    // fail() already placed a working fallback in the fragment; keep the anchor ahead of it
    // so the content can always be located as anchor.nextSibling. If the fallback also
    // propagated outward, the anchor alone keeps the boundary locatable.
    frag.prepend(anchor)
  } else mount(firstNode)

  // resetKey may be a plain value, a Van state, or a getter function. It is observed by a
  // long-lived derive that outlives subtree rebuilds, so a key change re-executes render
  // against the current state values and builds a brand-new dependency set. The listener
  // is created outside boundary frames, so it is never torn down with a generation.
  let keyGetter = typeof resetKey === "function" ? resetKey :
    protoOf(resetKey ?? 0) === stateProto ? () => resetKey.val : () => resetKey
  let prevKey, keyStarted = false
  derive(() => {
    let key = keyGetter()
    let changed = keyStarted && !Object.is(key, prevKey)
    prevKey = key
    keyStarted = true
    if (changed)
      try { boundary.reset() } catch (abort) { if (abort !== ABORT) throw abort }
    return key
  }, _undefined, anchor)

  return frag
}

let runListener = (l, flushId) => {
  // Stale entries from a torn-down boundary generation must not overwrite a rebuilt subtree;
  // boundary entries born in this flush already ran with the latest values.
  if (l._boundary && (l._flush === flushId || l._gen !== l._boundary._gen)) return
  let depth = frames.length
  pushFrame(l._boundary, l._track, SOURCE_DERIVE, l._boundary)
  try {
    derive(l.f, l.s, l._dom, l._boundary, SOURCE_DERIVE)
  } catch (abort) {
    if (abort !== ABORT) throw abort
  } finally {
    popFrame(depth)
    l._dom = _undefined
  }
  // The recompute registered a fresh listener; the superseded one is now prunable from the
  // state arrays by keepConnected, so drop it from the boundary track as well.
  l._track?.listeners.delete(l)
}

let runBinding = (b, flushId) => {
  if (b._boundary && (b._flush === flushId || b._gen !== b._boundary._gen)) return
  let oldDom = b._dom
  let depth = frames.length
  pushFrame(b._boundary, b._track, SOURCE_BINDING, b._boundary)
  let newDom
  try {
    newDom = bind(b.f, oldDom, b._boundary, SOURCE_BINDING)
  } catch (abort) {
    if (abort !== ABORT) {
      popFrame(depth)
      throw abort
    }
    newDom = BINDING_FAILED
  } finally {
    popFrame(depth)
    b._dom = _undefined
  }
  if (newDom !== BINDING_FAILED) {
    update(oldDom, newDom)
    b._track?.bindings.delete(b)
  }
}

let updateDoms = () => {
  let flushId = ++curFlushId
  let iterationsLeft = 100, derivedStatesArray = [...changedStates].filter(s => s.rawVal !== s._oldVal)
  do {
    derivedStates = new Set
    for (let l of new Set(derivedStatesArray.flatMap(s => s._listeners = keepConnected(s._listeners))))
      runListener(l, flushId)
  } while (--iterationsLeft && (derivedStatesArray = [...derivedStates]).length)
  let changedStatesArray = [...changedStates].filter(s => s.rawVal !== s._oldVal)
  changedStates = _undefined
  for (let b of new Set(changedStatesArray.flatMap(s => s._bindings = keepConnected(s._bindings))))
    runBinding(b, flushId)
  for (let s of changedStatesArray) s._oldVal = s.rawVal
}

export default {
  tags: new Proxy(ns => new Proxy(tag, handler(ns)), handler()),
  hydrate: (dom, f) => update(dom, bind(f, dom)),
  add, state, derive, errorBoundary,
}
