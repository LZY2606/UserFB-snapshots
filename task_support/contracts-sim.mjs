/**
 * Node-side continuation contract harness.
 *
 * The real `src/index.ts` is loaded through task_support/loader.mjs and
 * driven against a small but geometrically faithful DOM + Web Animations
 * model: elements carry layout boxes, a scroll container offsets content,
 * and FakeAnimation interpolates the same transform/width/height keyframes
 * the library generates, so getBoundingClientRect() returns the composited
 * rectangle the library and the browser example observe.
 *
 * Every seam is compared with real numbers (position/size error <= 1px),
 * exactly like the browser fixture. The browser pages provide the
 * genuine-Chrome layer invoked from contracts.mjs; this module guarantees
 * the regression itself is executable in plain Node.
 */
import { pathToFileURL } from 'node:url'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')
const TOL = 1

const tick = () => new Promise((resolve) => setImmediate(resolve))
const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

/* ------------------------------------------------------------------ */
/* Minimal DOM model                                                    */
/* ------------------------------------------------------------------ */

const fakeMOInstances = []
const fakeROInstances = []

class FakeDOMMatrix {
  constructor(transform = 'none') {
    this.a = 1; this.b = 0; this.c = 0; this.d = 1; this.e = 0; this.f = 0
    if (transform && transform !== 'none') {
      const m = /matrix(?:3d)?\(([^)]*)\)/.exec(transform)
      if (m) {
        const n = m[1].split(',').map((s) => Number(s.trim()))
        if (n.length === 6) [this.a, this.b, this.c, this.d, this.e, this.f] = n
      }
    }
  }
}

function makeClassList() {
  return {
    _set: new Set(),
    add(...c) { c.forEach((x) => this._set.add(x)) },
    remove(...c) { c.forEach((x) => this._set.delete(x)) },
    contains(c) { return this._set.has(c) },
    toggle(c) { this._set.has(c) ? this._set.delete(c) : this._set.add(c) },
  }
}

class FakeElement {
  constructor(tag = 'div', doc = null) {
    this.tagName = String(tag).toUpperCase()
    this.nodeName = this.tagName
    this.nodeType = 1
    this.ownerDocument = doc
    const kids = []
    kids.item = (i) => kids[i] ?? null
    this.children = kids
    this.childNodes = kids
    this.parentElement = null
    this.parentNode = null
    this.style = {}
    this.classList = makeClassList()
    this.attributes = {}
    this.isConnected = true
    this.clientWidth = 400
    this.clientHeight = 260
    this.offsetWidth = 400
    this.offsetHeight = 260
    // Border-box layout position/size in the parent's coordinate space.
    this.layout = { x: 0, y: 0, w: 100, h: 40 }
    this.scrollLeft = 0
    this.scrollTop = 0
    this._animations = []
    this._listeners = new Map()
    this._moObservers = []
    this.textContent = ''
  }

  get firstElementChild() { return this.children[0] ?? null }
  get lastElementChild() { return this.children[this.children.length - 1] ?? null }

  _record(type, added, removed, prev, next) {
    const record = {
      type,
      target: this,
      addedNodes: added,
      removedNodes: removed,
      previousSibling: prev,
      nextSibling: next,
    }
    this._moObservers.forEach((observer) => observer._queue(record))
    return record
  }

  _detach(child) {
    const idx = this.children.indexOf(child)
    if (idx === -1) return null
    const prev = this.children[idx - 1] ?? null
    const next = this.children[idx + 1] ?? null
    this.children.splice(idx, 1)
    child.parentElement = null
    child.parentNode = null
    child.isConnected = false
    this._record('childList', [], [child], prev, next)
    return { prev, next }
  }

  appendChild(child) {
    return this.insertBefore(child, null)
  }

  insertBefore(child, ref) {
    if (child.parentElement && child.parentElement !== this) {
      child.parentElement._detach(child)
    } else if (child.parentElement === this) {
      this._detach(child)
    }
    let idx = ref ? this.children.indexOf(ref) : -1
    if (idx === -1) idx = this.children.length
    this.children.splice(idx, 0, child)
    child.parentElement = this
    child.parentNode = this
    child.isConnected = this.isConnected
    const prev = this.children[idx - 1] ?? null
    const next = this.children[idx + 1] ?? null
    this._record('childList', [child], [], prev, next)
    return child
  }

  remove() {
    if (this.parentElement) this.parentElement._detach(this)
  }

  addEventListener(type, fn) {
    if (!this._listeners.has(type)) this._listeners.set(type, [])
    this._listeners.get(type).push(fn)
  }

  removeEventListener(type, fn) {
    const list = this._listeners.get(type)
    if (list) {
      const i = list.indexOf(fn)
      if (i >= 0) list.splice(i, 1)
    }
  }

  dispatchEvent(event) {
    ;(this._listeners.get(event.type) ?? []).slice().forEach((fn) => fn(event))
  }

  setAttribute(name, value) { this.attributes[name] = String(value) }
  getAttribute(name) { return name in this.attributes ? this.attributes[name] : null }
  matches() { return false }
  closest() { return null }
  querySelector() { return null }

  animate(keyframes, options) {
    const animation = new FakeAnimation(keyframes, options ?? {})
    animation.target = this
    this._animations.push(animation)
    return animation
  }

  getAnimations() {
    return this._animations.filter((a) => a.target === this && a.playState !== 'idle')
  }

  currentAnimation() {
    for (let i = this._animations.length - 1; i >= 0; i--) {
      if (this._animations[i].playState !== 'idle') return this._animations[i]
    }
    return null
  }

  getBoundingClientRect() {
    return computeRect(this)
  }
}

class FakeDocument {
  constructor() {
    this.documentElement = new FakeElement('html', this)
    this.documentElement.clientWidth = 900
    this.documentElement.clientHeight = 700
    this.documentElement.offsetWidth = 900
    this.documentElement.offsetHeight = 700
    this._listeners = new Map()
  }
  createElement(tag) { return new FakeElement(tag, this) }
  addEventListener(type, fn) {
    if (!this._listeners.has(type)) this._listeners.set(type, [])
    this._listeners.get(type).push(fn)
  }
  removeEventListener() {}
}

class FakeMutationObserver {
  constructor(callback) {
    this.callback = callback
    this.records = []
    this.targets = new Set()
    this.scheduled = false
    this.disconnected = false
    fakeMOInstances.push(this)
  }
  observe(target) {
    this.targets.add(target)
    target._moObservers.push(this)
  }
  disconnect() {
    this.disconnected = true
    this.targets.forEach((target) => {
      const i = target._moObservers.indexOf(this)
      if (i >= 0) target._moObservers.splice(i, 1)
    })
    this.targets.clear()
  }
  _queue(record) {
    this.records.push(record)
    if (this.scheduled) return
    this.scheduled = true
    queueMicrotask(() => {
      this.scheduled = false
      const records = this.records
      this.records = []
      if (!this.disconnected) this.callback(records, this)
    })
  }
}

class FakeResizeObserver {
  constructor(callback) { this.callback = callback; fakeROInstances.push(this) }
  observe() {}
  unobserve() {}
  disconnect() {}
}

class FakeIntersectionObserver {
  constructor(callback, options) { this.callback = callback; this.options = options }
  observe() {}
  unobserve() {}
  disconnect() {}
}

/* ------------------------------------------------------------------ */
/* WAAPI model                                                          */
/* ------------------------------------------------------------------ */

const EASINGS = {
  linear: (p) => p,
  ease: (p) => (p < 0.5 ? 2 * p * p : 1 - Math.pow(-2 * p + 2, 2) / 2),
  'ease-in': (p) => p * p,
  'ease-out': (p) => 1 - (1 - p) * (1 - p),
  'ease-in-out': (p) => (p < 0.5 ? 2 * p * p : 1 - Math.pow(-2 * p + 2, 2) / 2),
}

function parseTranslate(value) {
  const m = /translate\(\s*(-?[\d.]+)px\s*,\s*(-?[\d.]+)px\s*\)/.exec(value ?? '')
  return m ? { tx: Number(m[1]), ty: Number(m[2]) } : { tx: 0, ty: 0 }
}
function parsePx(value) {
  const m = /(-?[\d.]+)px/.exec(value ?? '')
  return m ? Number(m[1]) : null
}
function lerp(a, b, p) { return a + (b - a) * p }

class FakeKeyframeEffect {
  constructor(target, keyframes, options = {}) {
    this.target = target
    this.keyframes = keyframes
    this.options = options
  }
  getKeyframes() { return this.keyframes }
}

class FakeAnimation {
  constructor(effectOrKeyframes, options = {}) {
    if (effectOrKeyframes instanceof FakeKeyframeEffect) {
      this.effect = effectOrKeyframes
    } else {
      this.effect = new FakeKeyframeEffect(null, effectOrKeyframes, options)
    }
    this.target = this.effect.target
    this.keyframes = this.effect.keyframes
    this.duration = Number(this.effect.options.duration ?? 250)
    this.easing = this.effect.options.easing ?? 'linear'
    this.delay = Number(this.effect.options.delay ?? 0)
    this.playState = 'idle'
    this._time = 0
    this._listeners = new Map()
    this.finished = new Promise((resolve, reject) => {
      this._resolveFinish = resolve
      this._rejectFinish = reject
    })
    this._current = { tx: 0, ty: 0, w: null, h: null }
    // Plugin paths construct `new Animation(keyframeEffect)` directly; make
    // such animations discoverable on their effect target (as the browser does
    // via Element.getAnimations()). el.animate() registers itself separately.
    if (this.target && Array.isArray(this.target._animations)) {
      this.target._animations.push(this)
    }
    this._apply()
  }
  play() { this.playState = 'running' }
  pause() { this.playState = 'paused' }
  cancel() {
    if (this.playState === 'idle') return
    this.playState = 'idle'
    this._current = { tx: 0, ty: 0, w: null, h: null }
    this._rejectFinish?.(new Error('The animation was cancelled'))
    this._emit('cancel')
  }
  finish() {
    this._time = this.duration
    this.playState = 'finished'
    this._apply()
    this._resolveFinish?.(this)
    this._emit('finish')
  }
  addEventListener(type, fn, opts) {
    if (!this._listeners.has(type)) this._listeners.set(type, [])
    this._listeners.get(type).push({ fn, once: opts?.once })
  }
  removeEventListener() {}
  _emit(type) {
    const list = this._listeners.get(type) ?? []
    for (const entry of list.slice()) {
      try { entry.fn({ type }) } catch (error) { console.error('sim listener error', error) }
      if (entry.once) {
        const i = list.indexOf(entry)
        if (i >= 0) list.splice(i, 1)
      }
    }
  }
  set currentTime(value) { this._time = Number(value); this._apply() }
  get currentTime() { return this._time }
  _progress() {
    const raw = this.duration > 0 ? (this._time - this.delay) / this.duration : 1
    const p = Math.max(0, Math.min(1, raw))
    return (EASINGS[this.easing] ?? EASINGS.linear)(p)
  }
  _apply() {
    const first = this.keyframes[0] ?? {}
    const last = this.keyframes[this.keyframes.length - 1] ?? first
    const p = this._progress()
    const t0 = parseTranslate(first.transform)
    const t1 = parseTranslate(last.transform)
    const w0 = parsePx(first.width)
    const w1 = parsePx(last.width)
    const h0 = parsePx(first.height)
    const h1 = parsePx(last.height)
    this._current = {
      tx: lerp(t0.tx, t1.tx, p),
      ty: lerp(t0.ty, t1.ty, p),
      w: w0 != null && w1 != null ? lerp(w0, w1, p) : (w0 ?? w1),
      h: h0 != null && h1 != null ? lerp(h0, h1, p) : (h0 ?? h1),
    }
  }
}

/* ------------------------------------------------------------------ */
/* Geometry compositor                                                  */
/* ------------------------------------------------------------------ */

function computeRect(el) {
  const path = []
  let node = el
  while (node) { path.push(node); node = node.parentElement }
  let x = 0
  let y = 0
  for (const n of path) { x += n.layout.x; y += n.layout.y }
  for (const n of path) { x -= n.scrollLeft || 0; y -= n.scrollTop || 0 }
  for (const n of path) {
    const anim = n.currentAnimation ? n.currentAnimation() : null
    if (anim) { x += anim._current.tx; y += anim._current.ty }
  }
  const own = el.currentAnimation ? el.currentAnimation() : null
  const w = own && own._current.w != null ? own._current.w : el.layout.w
  const h = own && own._current.h != null ? own._current.h : el.layout.h
  return { left: x, top: y, right: x + w, bottom: y + h, width: w, height: h }
}

/* ------------------------------------------------------------------ */
/* Browser environment installation                                     */
/* ------------------------------------------------------------------ */

let installed = false
let reducedMotion = false
const rafQueue = []
let rafSeq = 0

function installEnv() {
  if (installed) return
  installed = true

  globalThis.Element = FakeElement
  globalThis.HTMLElement = FakeElement
  globalThis.SVGElement = FakeElement
  // Browser-specific constructors referenced by the removal/table paths.
  // Distinct subclasses so `instanceof` tests do not match every fake node;
  // fixture elements are plain FakeElement instances and the offset-parent
  // walk stops at the auto-animate root (position: relative).
  globalThis.HTMLBodyElement = class HTMLBodyElement extends FakeElement {}
  globalThis.HTMLTableElement = class HTMLTableElement extends FakeElement {}
  globalThis.HTMLTableRowElement = class HTMLTableRowElement extends FakeElement {}
  globalThis.HTMLTableCellElement = class HTMLTableCellElement extends FakeElement {}
  globalThis.Animation = FakeAnimation
  globalThis.KeyframeEffect = FakeKeyframeEffect
  globalThis.MutationObserver = FakeMutationObserver
  globalThis.ResizeObserver = FakeResizeObserver
  globalThis.IntersectionObserver = FakeIntersectionObserver
  globalThis.DOMMatrix = FakeDOMMatrix
  globalThis.requestAnimationFrame = (cb) => {
    const id = ++rafSeq
    rafQueue.push({ id, cb })
    return id
  }
  globalThis.cancelAnimationFrame = (id) => {
    const i = rafQueue.findIndex((f) => f.id === id)
    if (i >= 0) rafQueue.splice(i, 1)
  }
  globalThis.getComputedStyle = (el) => ({
    position: el.style?.position ?? 'static',
    boxSizing: el.style?.boxSizing ?? 'border-box',
    paddingTop: el.style?.paddingTop ?? '0px',
    paddingBottom: el.style?.paddingBottom ?? '0px',
    paddingLeft: el.style?.paddingLeft ?? '0px',
    paddingRight: el.style?.paddingRight ?? '0px',
    borderTopWidth: el.style?.borderTopWidth ?? '0px',
    borderBottomWidth: el.style?.borderBottomWidth ?? '0px',
    borderLeftWidth: el.style?.borderLeftWidth ?? '0px',
    borderRightWidth: el.style?.borderRightWidth ?? '0px',
    transform: el.style?.transform ?? 'none',
    scrollBehavior: 'auto',
    getPropertyValue(prop) {
      const map = { 'box-sizing': this.boxSizing, position: this.position, transform: this.transform }
      return map[prop] ?? ''
    },
  })
  globalThis.matchMedia = (query) => ({
    matches: reducedMotion,
    media: query,
    onchange: null,
    addEventListener() {},
    removeEventListener() {},
    addListener() {},
    removeListener() {},
  })
  globalThis.scrollX = 0
  globalThis.scrollY = 0

  const doc = new FakeDocument()
  globalThis.document = doc
  globalThis.window = globalThis
  globalThis.addEventListener = (type, fn) => doc.addEventListener(type, fn)
  globalThis.removeEventListener = () => {}
}

async function flushFrames(frames = 2) {
  for (let i = 0; i < frames; i++) {
    const queued = rafQueue.splice(0)
    queued.forEach((frame) => frame.cb(16 * (i + 1)))
    await tick()
  }
}

/* ------------------------------------------------------------------ */
/* Fixture: nested parent/child auto-animate roots + scroll container  */
/* ------------------------------------------------------------------ */

function item(doc, id, w, h = 44) {
  const el = doc.createElement('div')
  el.id = id
  el.className = 'row'
  el.layout = { x: 0, y: 0, w, h }
  el.style.width = `${w}px`
  el.style.height = `${h}px`
  return el
}

function createFixture() {
  const doc = globalThis.document
  const html = doc.documentElement
  const body = doc.createElement('body')
  html.appendChild(body)

  const scroller = doc.createElement('div')
  scroller.id = 'scroller'
  scroller.layout = { x: 16, y: 24, w: 420, h: 240 }
  scroller.clientWidth = 420
  scroller.clientHeight = 240
  scroller.style.overflow = 'auto'
  body.appendChild(scroller)

  const parent = doc.createElement('div')
  parent.id = 'parent'
  parent.layout = { x: 0, y: 0, w: 400, h: 300 }
  scroller.appendChild(parent)

  const header = doc.createElement('div')
  header.id = 'parent-header'
  header.layout = { x: 0, y: 0, w: 400, h: 120 }
  header.style.height = '120px'
  parent.appendChild(header)

  const child = doc.createElement('div')
  child.id = 'child'
  child.layout = { x: 0, y: 128, w: 400, h: 56 }
  child.style.display = 'flex'
  parent.appendChild(child)

  const target = item(doc, 'target', 120)
  const b = item(doc, 'item-b', 120)
  const c = item(doc, 'item-c', 120)
  child.appendChild(target)
  child.appendChild(b)
  child.appendChild(c)

  const blockP = doc.createElement('div')
  blockP.id = 'block-p'
  blockP.layout = { x: 0, y: 192, w: 400, h: 120 }
  blockP.style.height = '120px'
  parent.appendChild(blockP)

  const fixture = { doc, html, body, scroller, parent, header, child, target, b, c, blockP }
  layoutTree(fixture)
  return fixture
}

/**
 * Model the fixture's CSS layout: parent is a vertical stack (8px gaps),
 * child is a horizontal flex row (8px gaps) whose item widths come from
 * each element's current layout.w.
 */
function layoutTree(f) {
  let y = 0
  for (const node of f.parent.children) {
    node.layout.x = 0
    node.layout.y = y
    y += node.layout.h + 8
  }
  let x = 0
  for (const row of f.child.children) {
    row.layout.x = x
    row.layout.y = 0
    x += row.layout.w + 8
  }
  f.child.layout.y = f.parent.children.indexOf(f.child) === 1 ? 128 : f.child.layout.y
}

function rectOf(el) {
  const r = el.getBoundingClientRect()
  return { left: r.left, top: r.top, width: r.width, height: r.height }
}

/**
 * Drive every animation in a fixture subtree to its end keyframe. The fake
 * clock does not advance WAAPI time automatically; this models waiting for
 * the whole batch (including ancestor containers) to settle before reading
 * final layout. Seam assertions are always taken at explicit first/mid
 * frames instead.
 */
function finishTree(rootEl) {
  const walk = (el) => {
    for (const animation of el._animations ?? []) {
      if (animation.playState !== 'finished' && animation.playState !== 'idle') {
        try { animation.finish() } catch {}
      }
    }
    ;(el.children ?? []).forEach(walk)
  }
  walk(rootEl)
}

function seamErrors(before, after) {
  return {
    dx: Math.abs(before.left - after.left),
    dy: Math.abs(before.top - after.top),
    dw: Math.abs(before.width - after.width),
    dh: Math.abs(before.height - after.height),
  }
}

function assertSeam({ assert, check, label, before, after }) {
  const e = seamErrors(before, after)
  const max = Math.max(e.dx, e.dy, e.dw, e.dh)
  console.log(
    `  seam[${label}] before=${JSON.stringify(before)} after=${JSON.stringify(after)} ` +
      `err=(${e.dx.toFixed(2)},${e.dy.toFixed(2)},${e.dw.toFixed(2)},${e.dh.toFixed(2)}) max=${max.toFixed(2)}px`,
  )
  assert.ok(
    max <= TOL,
    `${label} seam mismatch > ${TOL}px: ${JSON.stringify(e)} before=${JSON.stringify(before)} after=${JSON.stringify(after)}`,
  )
  check(max <= TOL, `${label} seam position/size within ${TOL}px`)
  return e
}

function parseTranslateOf(anim) {
  return parseTranslate(anim.keyframes[0]?.transform)
}

/* ------------------------------------------------------------------ */
/* Main contract runner                                                 */
/* ------------------------------------------------------------------ */

export async function runNodeContinuationChecks({ assert, check }) {
  installEnv()
  const { default: autoAnimate } = await import(
    pathToFileURL(path.join(root, 'src', 'index.ts')).href
  )

  const controllers = []
  const track = (ctl) => { controllers.push(ctl); return ctl }
  // Dispose the controllers created by one case so the module-global seam
  // sampler and observer state cannot leak into later cases.
  const disposeSince = async (start) => {
    for (const ctl of controllers.slice(start)) {
      try { ctl.destroy() } catch {}
    }
    controllers.splice(start)
    await wait(10)
  }
  const cleanupAll = async () => {
    for (const ctl of controllers) {
      try { ctl.destroy() } catch {}
    }
    controllers.length = 0
    await wait(20)
  }

  try {
    /* -------------------------------------------------------------- */
    /* Case 1: chained continuation with nested AA roots + scroll      */
    /* -------------------------------------------------------------- */
    console.log('CASE 1: chained continuation (move -> width/sort/scroll -> again)')
    {
      const caseStart = controllers.length
      const f = createFixture()
      const onEnd = []
      track(autoAnimate(f.parent, { duration: 200, easing: 'ease-in-out', continueLayout: true }))
      track(autoAnimate(f.child, {
        duration: 200,
        easing: 'ease-in-out',
        continueLayout: true,
        onAnimationEnd: (el, action) => onEnd.push([el.id, action]),
      }))
      // Let init debounced measurements populate coords.
      await wait(260)
      await tick()

      const r0 = rectOf(f.target)
      assert.equal(r0.left, 16, 'initial target left (scroller offset)')
      assert.equal(r0.top, 152, 'initial target top (header + gaps + scroller)')
      console.log(`  R0=${JSON.stringify(r0)}`)

      // Segment 1: reorder the horizontal row so #target moves right.
      f.child.insertBefore(f.target, f.c) // [b, target, c]
      layoutTree(f)
      await tick()
      const a1 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a1, 'segment-1 remain animation created')
      const t1Start = parseTranslateOf(a1)
      assert.equal(t1Start.tx, -128, 'segment-1 FLIP starts from the old layout x (delta -128)')
      console.log(`  segment1 start translate=${JSON.stringify(t1Start)}`)

      // Walk segment 1 to its midpoint (deterministic seek, like the manual
      // example's "advance to mid" step) and let the seam sampler record it.
      a1.pause()
      a1.currentTime = 100
      await flushFrames(3)
      const seamBefore1 = rectOf(f.target)
      assert.ok(seamBefore1.left > r0.left && seamBefore1.left < 144, 'mid-segment-1 rect is between endpoints')
      console.log(`  seam1-before(segment1 mid)=${JSON.stringify(seamBefore1)}`)

      // Scroll container moves between the two changes.
      f.scroller.scrollTop = 48
      await flushFrames(2)
      const seamInterrupt1 = rectOf(f.target)
      assert.equal(seamInterrupt1.top, 104, 'scroll shifts the sampled seam rect')

      // Segment 2: width change + re-sort + more scroll, all in one batch.
      f.target.style.width = '200px'
      f.target.layout.w = 200
      f.child.appendChild(f.target) // [b, c, target]
      layoutTree(f)
      f.scroller.scrollTop = 96
      await tick()

      const a2 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a2 && a2 !== a1, 'segment-2 continuation animation created')
      // The harness/browser would pause the new segment at its first frame.
      a2.pause()
      a2.currentTime = 0
      const seamAfter1 = rectOf(f.target)
      assertSeam({ assert, check, label: 'seam-1', before: seamInterrupt1, after: seamAfter1 })

      // Segment 2 -> segment 3: seek A2 to mid, sample the new seam.
      a2.currentTime = 100
      await flushFrames(3)
      const seamBefore2 = rectOf(f.target)
      console.log(`  seam2-before(segment2 mid)=${JSON.stringify(seamBefore2)}`)
      assert.ok(Math.abs(seamBefore2.width - 160) < 0.01, 'segment-2 mid width is interpolated 160')

      // Segment 3: another width tweak + sort + scroll.
      f.target.style.width = '140px'
      f.target.layout.w = 140
      f.child.insertBefore(f.target, f.b) // [target, b, c]
      layoutTree(f)
      f.scroller.scrollTop = 120
      await tick()

      const a3 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a3 && a3 !== a2, 'segment-3 continuation animation created')
      a3.pause()
      a3.currentTime = 0
      const seamAfter2 = rectOf(f.target)
      assertSeam({ assert, check, label: 'seam-2', before: seamBefore2, after: seamAfter2 })

      // Let every segment in the subtree settle (including the nested
      // container's own continuation) and let completion re-measure.
      finishTree(f.scroller)
      await wait(30)
      const finalRect = rectOf(f.target)
      assert.equal(finalRect.width, 140, 'final width is the newest target width')
      assert.equal(finalRect.left, 16, 'final left matches final sort position')
      assert.equal(finalRect.top, 32, 'final top accounts for scroll 120')
      const stillRunning = f.target.getAnimations().filter((a) => a.playState === 'running' || a.playState === 'paused')
      assert.equal(stillRunning.length, 0, 'no animation left running after completion')

      // Stale finish callbacks from older segments must not run the
      // completion path (the generation guard). The user callback should
      // have fired exactly once, for the current segment's finish.
      const endCallsBeforeStale = onEnd.length
      a1._emit('finish')
      a2._emit('finish')
      await wait(10)
      assert.equal(onEnd.length, endCallsBeforeStale, 'stale finish callbacks do not invoke onAnimationEnd')
      assert.ok(onEnd.some(([id, action]) => id === 'target' && action === 'remain'), 'current finish notified onAnimationEnd')
      console.log(`  onAnimationEnd calls=${JSON.stringify(onEnd)} (stale emits ignored)`)
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 2: continuation-aware coordinate plugin joins the seam      */
    /* -------------------------------------------------------------- */
    console.log('CASE 2: coordinate-driven plugin with continueLayout flag')
    {
      const caseStart = controllers.length
      const f = createFixture()
      const pluginCalls = []
      // A capable FLIP plugin: derives both translate and size keyframes from
      // the coordinate arguments the library hands it.
      const seamPlugin = (el, action, oldCoords, newCoords) => {
        if (action === 'remain') {
          pluginCalls.push({ id: el.id, old: { ...oldCoords }, new: { ...newCoords } })
          const dx = oldCoords.left - newCoords.left
          const dy = oldCoords.top - newCoords.top
          const from = { transform: `translate(${dx}px, ${dy}px)` }
          const to = { transform: 'translate(0px, 0px)' }
          if (Math.round(oldCoords.width) !== Math.round(newCoords.width)) {
            from.width = `${Math.round(oldCoords.width)}px`
            to.width = `${Math.round(newCoords.width)}px`
          }
          if (Math.round(oldCoords.height) !== Math.round(newCoords.height)) {
            from.height = `${Math.round(oldCoords.height)}px`
            to.height = `${Math.round(newCoords.height)}px`
          }
          return new FakeKeyframeEffect(el, [from, to], { duration: 200, easing: 'ease-in-out' })
        }
        return new FakeKeyframeEffect(el, [
          { transform: 'scale(0.98)', opacity: 0 },
          { transform: 'scale(1)', opacity: 1 },
        ], { duration: 200 })
      }
      seamPlugin.continueLayout = true
      track(autoAnimate(f.parent, { duration: 200, continueLayout: true }))
      track(autoAnimate(f.child, seamPlugin))
      await wait(120)

      f.child.insertBefore(f.target, f.c)
      layoutTree(f)
      await tick()
      const a1 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a1, 'segment-1 plugin animation created')
      a1.pause(); a1.currentTime = 100
      await flushFrames(3)
      f.scroller.scrollTop = 48
      await flushFrames(2)
      const seam = rectOf(f.target)

      f.target.style.width = '200px'; f.target.layout.w = 200
      f.child.appendChild(f.target)
      layoutTree(f)
      f.scroller.scrollTop = 96
      await tick()

      const a2 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a2 && a2 !== a1, 'plugin segment-2 animation created')
      // The continuation-aware plugin received the live seam coordinates
      // (seam left=80 / width=120) rather than the stale segment-1 target.
      const targetBatch2 = pluginCalls.filter((c) => c.id === 'target' && c.new.width === 200).pop()
      assert.ok(targetBatch2, 'plugin remain called for target segment 2')
      assert.ok(Math.abs(targetBatch2.old.left - 80) <= TOL, `plugin seam old.left=${targetBatch2.old.left}`)
      assert.ok(Math.abs(targetBatch2.old.width - 120) <= TOL, `plugin seam old.width=${targetBatch2.old.width}`)
      a2.pause(); a2.currentTime = 0
      assertSeam({ assert, check, label: 'plugin-seam', before: seam, after: rectOf(f.target) })
      a2.finish()
      await wait(20)
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 3: plugin that cannot use coordinates degrades stably     */
    /* -------------------------------------------------------------- */
    console.log('CASE 3: coordinate-ignoring plugin -> stable classic behavior')
    {
      const caseStart = controllers.length
      const f = createFixture()
      const fixedPlugin = (el, action) => new FakeKeyframeEffect(el, [
        { transform: 'translate(37px, 0px)' },
        { transform: 'translate(0px, 0px)' },
      ], { duration: 120 })
      // No continueLayout property: default plugin behavior, no seam delivery.
      track(autoAnimate(f.child, fixedPlugin))
      await wait(120)

      f.child.insertBefore(f.target, f.c)
      layoutTree(f)
      await tick()
      const a1 = f.target._animations[f.target._animations.length - 1]
      assert.equal(parseTranslateOf(a1).tx, 37, 'fixed plugin owns its keyframes on segment 1')
      a1.pause(); a1.currentTime = 60
      await flushFrames(2)

      f.child.appendChild(f.target)
      layoutTree(f)
      await tick()
      const a2 = f.target._animations[f.target._animations.length - 1]
      assert.ok(a2 && a2 !== a1, 'fallback starts a new plugin animation')
      finishTree(f.scroller)
      await wait(30)
      const finalRect = rectOf(f.target)
      assert.equal(finalRect.width, 120, 'degraded plugin still settles at the natural size')
      assert.equal(finalRect.left, 272, 'degraded plugin still settles at the new sort position (layout x=256 + scroller 16)')
      assert.ok(!f.target._animations.some((a) => a.playState === 'running'), 'no stuck plugin animation')
      console.log(`  degraded final rect=${JSON.stringify(finalRect)} (stable target reached)`)
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 4: default behavior (flag absent) is unchanged             */
    /* -------------------------------------------------------------- */
    console.log('CASE 4: default config restarts from stored target (legacy path)')
    {
      const caseStart = controllers.length
      const f = createFixture()
      track(autoAnimate(f.child, { duration: 200, easing: 'ease-in-out' }))
      await wait(120)

      f.child.insertBefore(f.target, f.c) // target x 0 -> 128
      layoutTree(f)
      await tick()
      const a1 = f.target._animations[f.target._animations.length - 1]
      assert.equal(parseTranslateOf(a1).tx, -128, 'legacy segment-1 delta')
      a1.pause(); a1.currentTime = 100
      await flushFrames(2)
      f.scroller.scrollTop = 48
      await flushFrames(2)
      const midSeam = rectOf(f.target)

      f.target.style.width = '200px'; f.target.layout.w = 200
      f.child.appendChild(f.target) // target x 256
      layoutTree(f)
      f.scroller.scrollTop = 96
      await tick()
      const a2 = f.target._animations[f.target._animations.length - 1]
      a2.pause(); a2.currentTime = 0
      const start = parseTranslateOf(a2)
      // Legacy math: old stored target (x=16+128=144) vs new (x=16+256=272)
      // => translate(-128, 0); it restarts at the previous segment's target,
      // not at the live mid seam (80,104).
      assert.equal(start.tx, -128, 'legacy second segment starts from stored target delta')
      assert.equal(start.ty, 0, 'legacy second segment has no seam vertical compensation')
      const legacyStartRect = rectOf(f.target)
      assert.ok(Math.abs(legacyStartRect.left - 144) <= TOL, 'legacy start lands on previous target x=144')
      assert.ok(Math.abs(legacyStartRect.left - midSeam.left) > TOL, 'legacy path does NOT continue from the mid seam')
      console.log(`  legacy mid seam=${JSON.stringify(midSeam)}; second start=${JSON.stringify(legacyStartRect)} (jump preserved by design)`)
      a2.finish()
      await wait(20)
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 5: ordinary single add + remove                            */
    /* -------------------------------------------------------------- */
    console.log('CASE 5: ordinary add/remove')
    {
      const caseStart = controllers.length
      const f = createFixture()
      track(autoAnimate(f.child, { duration: 100 }))
      await wait(120)

      const added = f.doc.createElement('div')
      added.id = 'new-row'
      added.layout = { x: 0, y: 0, w: 120, h: 44 }
      added.style.width = '120px'; added.style.height = '44px'
      f.child.appendChild(added)
      layoutTree(f)
      await tick()
      const addAnim = added._animations[added._animations.length - 1]
      assert.ok(addAnim, 'add animation created for inserted node')
      assert.ok(addAnim.keyframes.some((k) => 'opacity' in k), 'add keyframes include entrance opacity')
      addAnim.finish()
      await wait(20)
      assert.ok(f.child.children.includes(added), 'added node stays in the list')

      const victim = f.b
      victim.remove()
      await tick()
      const removeAnim = victim._animations[victim._animations.length - 1]
      assert.ok(removeAnim, 'remove animation created for removed node')
      assert.ok('__aa_del' in victim, 'removed node is signed as deletion')
      removeAnim.finish()
      await wait(30)
      assert.ok(!victim.isConnected, 'removed node is cleaned up after its animation')
      assert.ok(!f.child.children.includes(victim), 'removed node detached from list')
      console.log('  add/remove lifecycle ok')
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 6: destroy stops observation and later mutations do nothing */
    /* -------------------------------------------------------------- */
    console.log('CASE 6: destroy + later DOM changes')
    {
      const caseStart = controllers.length
      const f = createFixture()
      const ctl = autoAnimate(f.child, { duration: 200, continueLayout: true })
      track(ctl)
      await wait(120)
      const mo = f.child._moObservers[0]
      assert.ok(mo, 'mutation observer attached to child root')

      f.child.insertBefore(f.target, f.c)
      layoutTree(f)
      await tick()
      const animCountBeforeDestroy = f.target._animations.length
      assert.ok(animCountBeforeDestroy > 0, 'change before destroy animated')
      const a1 = f.target._animations[f.target._animations.length - 1]

      ctl.destroy()
      assert.equal(ctl.isEnabled(), false, 'controller reports disabled after destroy')
      assert.equal(mo.disconnected, true, 'mutation observer disconnected on destroy')
      assert.equal(a1.playState, 'idle', 'in-flight animation cancelled on destroy')

      // Mutate again after destroy: no new animations, no re-observers.
      f.child.insertBefore(f.target, f.b)
      f.child.appendChild(f.doc.createElement('div'))
      layoutTree(f)
      await tick()
      await flushFrames(3)
      assert.equal(f.target._animations.length, animCountBeforeDestroy, 'no animations after destroy')
      assert.equal(f.child._moObservers.length, 0, 'no mutation observers remain on destroyed root')
      const rafAfterDestroy = rafQueue.length
      await flushFrames(2)
      assert.ok(rafQueue.length <= rafAfterDestroy, 'no continuation frame loop left behind')
      console.log('  destroy cleanup + post-destroy mutations ok')
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 7: disable/enable leaves no sampler task behind            */
    /* -------------------------------------------------------------- */
    console.log('CASE 7: disable then re-enable')
    {
      const caseStart = controllers.length
      const f = createFixture()
      const ctl = autoAnimate(f.child, { duration: 200, continueLayout: true })
      track(ctl)
      await wait(120)

      ctl.disable()
      assert.equal(ctl.isEnabled(), false, 'disable flips enabled state')
      f.child.insertBefore(f.target, f.c)
      layoutTree(f)
      await tick()
      await flushFrames(2)
      const countDisabled = f.target._animations.length
      assert.equal(countDisabled, 0, 'no animation while disabled')

      ctl.enable()
      assert.equal(ctl.isEnabled(), true, 'enable restores enabled state')
      f.child.insertBefore(f.target, f.b)
      layoutTree(f)
      await tick()
      const countEnabled = f.target._animations.length
      assert.ok(countEnabled > countDisabled, 'animations resume after enable')
      const anim = f.target._animations[countEnabled - 1]
      anim.finish()
      await wait(20)
      console.log('  disable/enable lifecycle ok')
      await disposeSince(caseStart)
    }

    /* -------------------------------------------------------------- */
    /* Case 8: prefers-reduced-motion suppresses everything            */
    /* -------------------------------------------------------------- */
    console.log('CASE 8: prefers-reduced-motion')
    {
      const caseStart = controllers.length
      reducedMotion = true
      try {
        const f = createFixture()
        const ctl = autoAnimate(f.child, { duration: 200, continueLayout: true })
        track(ctl)
        assert.equal(ctl.isEnabled(), false, 'reduced motion does not enable the controller')
        assert.equal(f.child._moObservers.length, 0, 'no mutation observer wired under reduced motion')
        await wait(50)
        f.child.insertBefore(f.target, f.c)
        f.target.style.width = '220px'
        f.target.layout.w = 220
        layoutTree(f)
        await tick()
        await flushFrames(3)
        assert.equal(f.target._animations.length, 0, 'no animations run under reduced motion')
        const r = rectOf(f.target)
        assert.equal(r.width, 220, 'DOM change still applies at natural size')

        // The explicit opt-out still honors the config.
        const f2 = createFixture()
        const ctl2 = autoAnimate(f2.child, { duration: 100, disrespectUserMotionPreference: true })
        track(ctl2)
        assert.equal(ctl2.isEnabled(), true, 'disrespectUserMotionPreference overrides reduced motion')
        await wait(200)
        f2.child.insertBefore(f2.target, f2.c)
        layoutTree(f2)
        await tick()
        assert.ok(f2.target._animations.length > 0, 'opt-out config animates under reduced motion')
      } finally {
        reducedMotion = false
      }
      await disposeSince(caseStart)
    }

    console.log('NODE_CONTRACTS_OK')
  } finally {
    await cleanupAll()
  }
}
