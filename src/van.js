// This file consistently uses `let` keyword instead of `const` for reducing the bundle size.

// Global variables - aliasing some builtin symbols to reduce the bundle size.
let protoOf = Object.getPrototypeOf
let changedStates, derivedStates, curDeps, curNewDerives, alwaysConnectedDom = {isConnected: 1}
let gcCycleInMs = 1000, statesToGc, propSetterCache = {}
let objProto = protoOf(alwaysConnectedDom), funcProto = protoOf(protoOf), _undefined
let curScope, retiredDoms = new WeakSet

let addAndScheduleOnFirst = (set, s, f, waitMs) =>
  (set ?? (waitMs ? setTimeout(f, waitMs) : queueMicrotask(f), new Set)).add(s)

let runAndCaptureDeps = (f, deps, arg) => {
  let prevDeps = curDeps
  curDeps = deps
  try {
    return f(arg)
  } catch (e) {
    console.error(e)
    return arg
  } finally {
    curDeps = prevDeps
  }
}

let withScope = (s, f) => {
  let prevScope = curScope
  curScope = s
  try {
    return f()
  } finally {
    curScope = prevScope
  }
}

// A scope is alive while it has outstanding retainers, or its parent scope is alive.
let scopeAlive = s => s._refs > 0 || !!s._parent && scopeAlive(s._parent)

let keepConnected = l => l.filter(b => {
  let d = b._dom
  // Bindings and listeners owned by a fully released scope are collected, even
  // when their DOM is still connected to the document.
  if (!d || b._scope && !scopeAlive(b._scope)) return false
  if (d.isConnected) return true
  // Scoped bindings and listeners survive disconnection (e.g. the panel is stashed
  // in a `DocumentFragment`), unless the DOM subtree they rendered into was replaced
  // by a later re-render.
  if (!b._scope) return false
  for (let n = d; n; n = n.parentNode) if (retiredDoms.has(n)) return false
  return true
})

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

let bind = (f, dom) => {
  let deps = {_getters: new Set, _setters: new Set}, binding = {f, _scope: curScope}, prevNewDerives = curNewDerives
  curNewDerives = []
  let newDom = runAndCaptureDeps(f, deps, dom)
  newDom = (newDom ?? document).nodeType ? newDom : new Text(newDom)
  for (let d of deps._getters)
    deps._setters.has(d) || (addStatesToGc(d), d._bindings.push(binding))
  for (let l of curNewDerives) l._dom = newDom
  curNewDerives = prevNewDerives
  return binding._dom = newDom
}

let derive = (f, s = state(), dom) => {
  let deps = {_getters: new Set, _setters: new Set}, listener = {f, s, _scope: curScope}
  listener._dom = dom ?? curNewDerives?.push(listener) ?? alwaysConnectedDom
  s.val = runAndCaptureDeps(f, deps, s.rawVal)
  for (let d of deps._getters)
    deps._setters.has(d) || (addStatesToGc(d), d._listeners.push(listener))
  return s
}

let add = (dom, ...children) => {
  for (let c of children.flat(Infinity)) {
    let protoOfC = protoOf(c ?? 0)
    let child = protoOfC === stateProto ? bind(() => c.val) :
      protoOfC === funcProto ? bind(c) : c
    child != _undefined && dom.append(child)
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

let update = (dom, newDom) => newDom ?
  newDom !== dom && (retiredDoms.add(dom), dom.replaceWith(newDom)) :
  (retiredDoms.add(dom), dom.remove())

let updateDoms = () => {
  let iterationsLeft = 100, derivedStatesArray = [...changedStates].filter(s => s.rawVal !== s._oldVal)
  do {
    derivedStates = new Set
    for (let l of new Set(derivedStatesArray.flatMap(s => s._listeners = keepConnected(s._listeners))))
      withScope(l._scope, () => derive(l.f, l.s, l._dom)), l._dom = _undefined
  } while (--iterationsLeft && (derivedStatesArray = [...derivedStates]).length)
  let changedStatesArray = [...changedStates].filter(s => s.rawVal !== s._oldVal)
  changedStates = _undefined
  for (let b of new Set(changedStatesArray.flatMap(s => s._bindings = keepConnected(s._bindings))))
    withScope(b._scope, () => update(b._dom, bind(b.f, b._dom))), b._dom = _undefined
  for (let s of changedStatesArray) s._oldVal = s.rawVal
}

// Creates an explicit keep-alive scope. Bindings and listeners created inside `run`
// (including the ones re-created by later re-renders) belong to the scope: while the
// scope is alive they're kept even when their DOM is disconnected from the document
// (e.g. stashed in a `DocumentFragment`), and once the scope is fully released they
// are garbage-collected and stop reacting to state changes. Scopes can be nested: a
// scope created inside another scope's `run` stays alive while its parent is alive.
// `retain` returns a handle whose `release` is idempotent; the scope is only open to
// GC after the last handle is released.
let scope = () => {
  let s = {_refs: 0, _parent: curScope}
  return {
    run: f => withScope(s, f),
    retain: () => {
      ++s._refs
      let released
      return {release: () => released || (released = 1, --s._refs)}
    },
  }
}

export default {
  tags: new Proxy(ns => new Proxy(tag, handler(ns)), handler()),
  hydrate: (dom, f) => update(dom, bind(f, dom)),
  add, state, derive, scope,
}
