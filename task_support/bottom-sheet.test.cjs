/*
 * DOM-level tests for the optional bottom sheet mode.
 *
 * Runs under jsdom with an injected, controllable visualViewport and
 * layout metrics so docking math, touch handoff and cancellation can be
 * exercised deterministically. Ordinary centered modals are asserted to
 * keep their original behavior.
 *
 * Run: node task_support/bottom-sheet.test.cjs
 */
const assert = require('assert')
const path = require('path')
const fs = require('fs')
const { JSDOM } = require('../.runtime-tools/node_modules/jsdom')
const esbuild = require('../.runtime-tools/node_modules/esbuild')

const html = fs.readFileSync(path.join(__dirname, '..', 'tests', 'examples', 'bottom-sheet.html'), 'utf8')
const dom = new JSDOM(html, {
  url: 'https://example.test/tests/examples/bottom-sheet.html',
  pretendToBeVisual: true,
  runScripts: 'outside-only'
})
const { window } = dom
const { document } = window

// ---- environment plumbing -------------------------------------------------

for (const k of ['window', 'document', 'navigator', 'Element', 'HTMLElement', 'Node', 'Event', 'CustomEvent', 'MutationObserver', 'NodeList', 'HTMLCollection', 'addEventListener', 'removeEventListener']) {
  if (window[k]) {
    Object.defineProperty(globalThis, k, {
      value: typeof window[k] === 'function' && ['addEventListener', 'removeEventListener'].includes(k)
        ? window[k].bind(window)
        : window[k],
      configurable: true
    })
  }
}

// Controllable visual viewport (jsdom does not implement one).
class FakeVisualViewport {
  constructor () {
    this.height = 600
    this.width = 400
    this.offsetTop = 0
    this.offsetLeft = 0
    this.pageTop = 0
    this.pageLeft = 0
    this.scale = 1
    this.listeners = new Map()
  }

  addEventListener (type, fn) {
    if (!this.listeners.has(type)) this.listeners.set(type, new Set())
    this.listeners.get(type).add(fn)
  }

  removeEventListener (type, fn) {
    if (this.listeners.has(type)) this.listeners.get(type).delete(fn)
  }

  dispatch (type) {
    ;(this.listeners.get(type) || []).forEach(fn => fn({ type, target: this }))
  }
}
const visualViewport = new FakeVisualViewport()
Object.defineProperty(window, 'visualViewport', { value: visualViewport, configurable: true })
Object.defineProperty(globalThis, 'visualViewport', { value: visualViewport, configurable: true })

// Layout viewport deliberately larger than the visual viewport.
Object.defineProperty(window, 'innerHeight', { value: 900, configurable: true })
Object.defineProperty(window, 'innerWidth', { value: 400, configurable: true })

const resizeObservers = new Set()
window.ResizeObserver = class {
  constructor (cb) { this.callback = cb; resizeObservers.add(this) }
  observe () {}
  unobserve () {}
  disconnect () { resizeObservers.delete(this) }
}
global.ResizeObserver = window.ResizeObserver
const triggerContentResize = () => resizeObservers.forEach(observer => observer.callback())

// ---- metric helpers -------------------------------------------------------

const setMetrics = (el, { offsetHeight, scrollHeight, rect, scrollTop = 0 }) => {
  if (offsetHeight !== undefined) Object.defineProperty(el, 'offsetHeight', { value: offsetHeight, configurable: true })
  if (scrollHeight !== undefined) Object.defineProperty(el, 'scrollHeight', { value: scrollHeight, configurable: true })
  if (rect !== undefined) el.getBoundingClientRect = () => ({ ...rect, width: rect.width || 400, height: rect.height || rect.bottom - rect.top })
  let top = scrollTop
  Object.defineProperty(el, 'scrollTop', {
    configurable: true,
    get: () => top,
    set: value => { top = value }
  })
}

const touch = (el, type, touches, target) => {
  const event = new window.Event(type, { bubbles: true, cancelable: true })
  Object.defineProperty(event, 'touches', { value: touches.map(t => ({ clientY: t, clientX: 0 })) })
  Object.defineProperty(event, 'target', { value: target || el })
  el.dispatchEvent(event)
  return event
}

const nextFrame = () => new Promise(resolve => window.requestAnimationFrame(() => resolve()))

// ---- bundle the library exactly like the runtime smoke test does ---------

const built = esbuild.buildSync({
  entryPoints: ['src/index.js'],
  bundle: true,
  platform: 'node',
  format: 'cjs',
  write: false,
  nodePaths: [path.resolve('.runtime-tools/node_modules')],
  loader: { '.css': 'empty' },
  target: 'es2018'
})
const moduleRef = { exports: {} }
new Function('module', 'exports', 'window', 'document', 'visualViewport', built.outputFiles[0].text)(
  moduleRef, moduleRef.exports, window, document, visualViewport
)
const MicroModal = moduleRef.exports.default

// ---- test runner ----------------------------------------------------------

let passed = 0
const test = async (name, fn) => {
  try {
    resetEnvironment()
    await fn()
    passed += 1
    console.log(`  ✓ ${ name }`)
  } catch (err) {
    console.error(`  ✗ ${ name }\n    ${ err.stack.split('\n').slice(0, 3).join('\n    ') }`)
    process.exitCode = 1
  }
}

const resetEnvironment = () => {
  visualViewport.height = 600
  visualViewport.offsetTop = 0
  setMetrics(container, { offsetHeight: 300, scrollHeight: 300, rect: { top: 600, bottom: 900, height: 300 } })
  setMetrics(content, { offsetHeight: 220, scrollHeight: 120, rect: { top: 660, bottom: 880, height: 220 }, scrollTop: 0 })
}

const STOP = { content: 0, half: 1, full: 2 }

const sheet = document.getElementById('sheet-1')
const centered = document.getElementById('modal-centered')
const container = sheet.querySelector('.modal__container')
const content = sheet.querySelector('.micromodal-sheet__content')
const handle = sheet.querySelector('.micromodal-sheet__handle')
const submit = document.getElementById('sheet-submit')
const firstName = document.getElementById('field-first-name')

// Layout metrics: content naturally wants ~200px (distinct from half=300).
setMetrics(container, { offsetHeight: 300, scrollHeight: 300, rect: { top: 600, bottom: 900, height: 300 } })
setMetrics(content, { offsetHeight: 220, scrollHeight: 120, rect: { top: 660, bottom: 880, height: 220 }, scrollTop: 0 })

const openSheet = (config) => {
  MicroModal.show('sheet-1', Object.assign({
    disableFocus: true,
    openClass: 'open',
    bottomSheet: { draggable: true, initialStop: 'half' }
  }, config))
}
const closeSheet = () => MicroModal.close('sheet-1')

;(async () => {
  console.log('Centered modal regressions')

  await test('ordinary centered modal gets no sheet behavior', () => {
    MicroModal.show('modal-centered', { disableFocus: true, openClass: 'open' })
    assert.equal(centered.getAttribute('aria-hidden'), 'false')
    assert.ok(!centered.classList.contains('micromodal-bottom-sheet'))
    assert.equal(centered.hasAttribute('data-sheet'), false)
    assert.equal(centered.querySelector('.modal__container').style.height, '')
    MicroModal.close('modal-centered')
    assert.equal(centered.getAttribute('aria-hidden'), 'true')
  })

  await test('centered modal does not attach touch handlers', () => {
    MicroModal.show('modal-centered', { disableFocus: true, openClass: 'open' })
    const event = touch(centered, 'touchstart', [100], centered)
    assert.equal(event.defaultPrevented, false)
    MicroModal.close('modal-centered')
  })

  console.log('Docking against the visual viewport')

  await test('stops are computed from visualViewport height, not layout viewport', () => {
    openSheet()
    assert.equal(sheet.classList.contains('micromodal-bottom-sheet'), true)
    assert.ok(sheet.__micromodalSheet, 'controller exposes a live handle')
    // vv.height = 600 while window.innerHeight = 900
    // half = 300, full = 552 (0.92 * 600)
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    assert.equal(sheet.getAttribute('data-sheet-height'), '300')
    assert.equal(container.style.height, '300px')
    closeSheet()
  })

  await test('panel is anchored to the bottom of the visual viewport (incl. offsetTop)', () => {
    visualViewport.offsetTop = 40
    openSheet()
    // visible 600, half height 300 -> top = 40 + 300 = 340
    assert.equal(container.style.top, '340px')
    visualViewport.offsetTop = 0
    closeSheet()
  })

  await test('keyboard shrink keeps the user-selected stop level and re-docks inside the visible area', async () => {
    openSheet()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    visualViewport.height = 350 // soft keyboard opens
    visualViewport.offsetTop = 0
    visualViewport.dispatch('resize')
    await nextFrame()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half)) // level preserved
    // nominal half would be 175 but the 200px content must not be clipped,
    // so the stop lifts to 200 — still entirely inside the 350px visible area
    assert.equal(sheet.getAttribute('data-sheet-height'), '200')
    assert.equal(container.style.top, '150px') // 350 - 200
    assert.equal(parseInt(container.style.height, 10) <= 350, true)
    visualViewport.height = 600
    visualViewport.dispatch('resize')
    await nextFrame()
    closeSheet()
  })

  await test('orientation change relayouts while preserving stop level', async () => {
    openSheet()
    visualViewport.height = 700
    window.dispatchEvent(new window.Event('orientationchange'))
    await nextFrame()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    assert.equal(sheet.getAttribute('data-sheet-height'), '350')
    visualViewport.height = 600
    closeSheet()
  })

  await test('dynamic content growth re-measures without escaping viewport bounds', () => {
    openSheet()
    // content grows taller than the visible area while sheet is at half
    setMetrics(content, { offsetHeight: 220, scrollHeight: 1200, rect: { top: 660, bottom: 880, height: 220 } })
    setMetrics(container, { offsetHeight: 300, scrollHeight: 1260, rect: { top: 600, bottom: 900, height: 300 } })
    resizeObservers.size && triggerContentResize()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    assert.equal(parseInt(container.style.height, 10) <= 600, true)
    // the content stop clamps the 1260px natural height down to the full stop
    const stops = sheet.__micromodalSheet.stops
    assert.equal(stops[STOP.content], stops[STOP.full])
    assert.equal(stops[STOP.full], 552)
    closeSheet()
  })

  console.log('Touch handoff and drag behavior')

  await test('content growth, keyboard resize and drag together keep boundaries valid', async () => {
    openSheet()
    touch(sheet, 'touchstart', [500], handle)
    touch(sheet, 'touchmove', [560], handle) // active drag, height now 240

    // While the finger is down: keyboard shrinks the viewport AND content grows.
    visualViewport.height = 380
    visualViewport.dispatch('resize')
    await nextFrame()
    setMetrics(content, { offsetHeight: 220, scrollHeight: 1500, rect: { top: 660, bottom: 880, height: 220 } })
    setMetrics(container, { offsetHeight: 300, scrollHeight: 1560, rect: { top: 600, bottom: 900, height: 300 } })
    triggerContentResize()

    const heightMidDrag = parseInt(container.style.height, 10)
    assert.ok(heightMidDrag >= 0 && heightMidDrag <= 380, `height ${ heightMidDrag } must stay inside the visible area`)
    // the drag is still owned by the sheet and continues to track movement
    const move = touch(sheet, 'touchmove', [520], handle)
    assert.equal(move.defaultPrevented, true)
    assert.ok(parseInt(container.style.height, 10) <= 380)

    touch(sheet, 'touchend', [520], handle)
    const finalHeight = parseInt(container.style.height, 10)
    const stops = sheet.__micromodalSheet.stops
    assert.ok(stops.includes(finalHeight), `release snaps to a stop (${ finalHeight } in ${ JSON.stringify(stops) })`)
    assert.ok(finalHeight <= 380)
    assert.equal(sheet.getAttribute('aria-hidden'), 'false', 'sub-threshold release must not close mid-gesture')

    // restore the environment for later tests
    visualViewport.height = 600
    visualViewport.dispatch('resize')
    await nextFrame()
    closeSheet()
  })

  await test('inner scrolling owns the gesture when content is not at the top', () => {
    openSheet()
    content.scrollTop = 120
    const start = touch(sheet, 'touchstart', [500], content)
    const move = touch(sheet, 'touchmove', [560], content) // 60px downward
    assert.equal(move.defaultPrevented, false, 'scroll gesture must not be prevented')
    touch(sheet, 'touchend', [560], content)
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    content.scrollTop = 0
    closeSheet()
  })

  await test('sheet takes over only at scroll top + downward drag, and never hands back', () => {
    openSheet()
    content.scrollTop = 0
    touch(sheet, 'touchstart', [500], content)
    const firstMove = touch(sheet, 'touchmove', [520], content) // 20px down -> sheet drag
    assert.equal(firstMove.defaultPrevented, true)
    const heightAfterTakeover = parseInt(container.style.height, 10)
    // reversing direction mid-gesture must not return the gesture to scrolling
    const reverse = touch(sheet, 'touchmove', [440], content)
    assert.equal(reverse.defaultPrevented, true)
    assert.notEqual(parseInt(container.style.height, 10), heightAfterTakeover)
    touch(sheet, 'touchend', [440], content)
    closeSheet()
  })

  await test('handle always starts a sheet drag regardless of scroll position', () => {
    openSheet()
    content.scrollTop = 300
    touch(sheet, 'touchstart', [500], handle)
    const move = touch(sheet, 'touchmove', [540], handle)
    assert.equal(move.defaultPrevented, true)
    touch(sheet, 'touchend', [540], handle)
    closeSheet()
  })

  await test('touchcancel snaps back to the nearest stop without closing', () => {
    openSheet()
    touch(sheet, 'touchstart', [500], handle)
    touch(sheet, 'touchmove', [760], handle) // dragged well down, past close threshold
    assert.equal(sheet.getAttribute('aria-hidden'), 'false')
    touch(sheet, 'touchcancel', [760], handle)
    assert.equal(sheet.getAttribute('aria-hidden'), 'false')
    assert.ok(['0', '1', '2'].includes(sheet.getAttribute('data-sheet-stop')))
    assert.equal(container.classList.contains('is-dragging'), false)
    closeSheet()
  })

  await test('dragging past the close threshold triggers the existing close flow', () => {
    openSheet()
    assert.equal(sheet.getAttribute('aria-hidden'), 'false')
    touch(sheet, 'touchstart', [500], handle)
    touch(sheet, 'touchmove', [760], handle) // 260px down; half(300) -> 40px height
    touch(sheet, 'touchend', [760], handle)
    assert.equal(sheet.getAttribute('aria-hidden'), 'true')
    assert.equal(sheet.classList.contains('micromodal-bottom-sheet'), false)
  })

  await test('drag-to-close disabled: sheet cannot leave the content stop but can still reach it', () => {
    openSheet({ bottomSheet: { draggable: false, initialStop: 'full' } })
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.full))
    touch(sheet, 'touchstart', [200], handle)
    touch(sheet, 'touchmove', [900], handle) // huge downward pull
    const clamped = parseInt(container.style.height, 10)
    const contentStop = parseInt(sheet.getAttribute('data-sheet-height'), 10)
    assert.equal(clamped, contentStop)
    touch(sheet, 'touchend', [900], handle)
    assert.equal(sheet.getAttribute('aria-hidden'), 'false', 'must not close')
    // content (minimum) stop is reachable
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.content))
    closeSheet()
  })

  console.log('Focused control visibility')

  await test('focused input below the visible region grows the sheet toward full', () => {
    openSheet()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.half))
    Object.defineProperty(document, 'activeElement', { value: firstName, configurable: true })
    // input sits below the visible bottom (vv top 0 + height 600)
    firstName.getBoundingClientRect = () => ({ top: 640, bottom: 700, height: 48, width: 300 })
    sheet.__micromodalSheet.ensureFocusedElementVisible()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.full))
    Object.defineProperty(document, 'activeElement', { value: document.body, configurable: true })
    closeSheet()
  })

  await test('submit button is kept within the visible area', () => {
    openSheet()
    Object.defineProperty(document, 'activeElement', { value: document.body, configurable: true })
    submit.getBoundingClientRect = () => ({ top: 700, bottom: 760, height: 48, width: 200 })
    sheet.__micromodalSheet.ensureFocusedElementVisible()
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.full))
    closeSheet()
  })

  await test('detach removes sheet classes, attributes and inline styles', () => {
    openSheet()
    assert.ok(sheet.classList.contains('micromodal-bottom-sheet'))
    closeSheet()
    assert.equal(sheet.classList.contains('micromodal-bottom-sheet'), false)
    assert.equal(sheet.hasAttribute('data-sheet-stop'), false)
    assert.equal(container.style.height, '')
    assert.equal(container.style.top, '')
  })

  console.log('Public option and existing close flows')

  await test('opens through a registered trigger with the bottomSheet option', () => {
    // reset to the first-load state where init() owns trigger registration
    MicroModal.removeModal('sheet-1')
    MicroModal.init({
      openClass: 'open',
      disableFocus: true
    })
    MicroModal.config('sheet-1', { bottomSheet: { initialStop: 'full' } })
    document.getElementById('trigger-sheet').click()
    assert.equal(sheet.getAttribute('aria-hidden'), 'false')
    assert.equal(sheet.classList.contains('micromodal-bottom-sheet'), true)
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.full))
    closeSheet()
  })

  await test('initialStop content and full are honored', () => {
    openSheet({ bottomSheet: { initialStop: 'content' } })
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.content))
    closeSheet()
    openSheet({ bottomSheet: { initialStop: 'full' } })
    assert.equal(sheet.getAttribute('data-sheet-stop'), String(STOP.full))
    closeSheet()
  })

  await test('existing close triggers still work inside a sheet', () => {
    openSheet()
    sheet.querySelector('.modal__close').click()
    assert.equal(sheet.getAttribute('aria-hidden'), 'true')

    openSheet()
    sheet.dispatchEvent(new window.KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))
    assert.equal(sheet.getAttribute('aria-hidden'), 'true')

    openSheet()
    const overlay = sheet.querySelector('.modal__overlay')
    overlay.dispatchEvent(new window.MouseEvent('click', { bubbles: true }))
    assert.equal(sheet.getAttribute('aria-hidden'), 'true')
    assert.equal(sheet.classList.contains('micromodal-bottom-sheet'), false)
  })

  await test('disableScroll keeps body touch gestures available for sheet scrolling', () => {
    openSheet({ disableScroll: true })
    assert.equal(document.body.style.overflow, 'hidden')
    assert.equal(document.body.style.touchAction, '')
    closeSheet()
    assert.equal(document.body.style.overflow, '')
    assert.equal(document.body.style.touchAction, '')

    // centered modals retain the original stricter scroll lock
    MicroModal.show('modal-centered', { disableFocus: true, openClass: 'open', disableScroll: true })
    assert.equal(document.body.style.touchAction, 'none')
    MicroModal.close('modal-centered')
    assert.equal(document.body.style.touchAction, '')
  })

  console.log(`\n${ passed } bottom-sheet assertions passed`)
  if (process.exitCode) process.exit(process.exitCode)
  dom.window.close()
})()
