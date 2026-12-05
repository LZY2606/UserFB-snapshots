import Panzoom from '../../src/panzoom.js'
import { PanzoomEventDetail, PanzoomObject } from '../../src/types.js'

/**
 * jsdom neither lays out nor transforms elements, so these tests provide
 * the geometry a browser would report. The mock is derived from the live
 * Panzoom state with the same formula the implementation assumes:
 *
 *   client = contentLeft + unit * ((1 - scale) * origin + scale * (pan + c))
 *
 * where `unit` is client pixels per content unit at scale 1 and includes
 * ancestor CSS scale.
 */

interface FrameController {
  flush: (timestamp: number) => void
  pending: () => number
}

const originalRequestAnimationFrame = (globalThis as any).requestAnimationFrame
const originalCancelAnimationFrame = (globalThis as any).cancelAnimationFrame

function installFrameController(): FrameController {
  let queue: Array<{ id: number; callback: (time: number) => void }> = []
  let nextId = 1
  const request = (callback: (time: number) => void) => {
    const id = nextId++
    queue.push({ id, callback })
    return id
  }
  const cancel = (id: number) => {
    queue = queue.filter((entry) => entry.id !== id)
  }
  // Panzoom calls the bare global, so only that needs stubbing.
  ;(globalThis as any).requestAnimationFrame = request
  ;(globalThis as any).cancelAnimationFrame = cancel
  return {
    flush: (timestamp: number) => {
      const current = queue
      queue = []
      for (const entry of current) {
        entry.callback(timestamp)
      }
    },
    pending: () => queue.length
  }
}

function restoreFrameController() {
  ;(globalThis as any).requestAnimationFrame = originalRequestAnimationFrame
  ;(globalThis as any).cancelAnimationFrame = originalCancelAnimationFrame
}

interface Harness {
  parent: HTMLElement
  elem: HTMLElement
  panzoom: PanzoomObject
  panels: ReturnType<typeof installFrameController>
  /** Browser-like rects derived from the current pan/zoom state */
  remeasure: () => void
  /** Resize the container as a mutable side panel would */
  resize: (width: number, height: number) => void
  /** Ancestor CSS scale, e.g. a scaled page or parent wrapper */
  setAncestorScale: (value: number) => void
  destroy: () => void
}

function createHarness(config: {
  contentWidth?: number
  contentHeight?: number
  parentWidth?: number
  parentHeight?: number
  padding?: number
  border?: number
  options?: Record<string, unknown>
}): Harness {
  const contentWidth = config.contentWidth ?? 800
  const contentHeight = config.contentHeight ?? 600
  let parentWidth = config.parentWidth ?? 600
  let parentHeight = config.parentHeight ?? 400
  const padding = config.padding ?? 0
  const border = config.border ?? 0
  let ancestorScale = 1

  const parent = document.createElement('div')
  const elem = document.createElement('div')
  parent.appendChild(elem)
  document.body.appendChild(parent)

  elem.style.width = `${contentWidth}px`
  elem.style.height = `${contentHeight}px`
  parent.style.padding = `${padding}px`
  parent.style.borderStyle = border ? 'solid' : 'none'
  parent.style.borderWidth = `${border}px`
  parent.style.width = `${parentWidth - padding * 2 - border * 2}px`
  parent.style.height = `${parentHeight - padding * 2 - border * 2}px`

  Object.defineProperty(elem, 'offsetWidth', { value: contentWidth, configurable: true })
  Object.defineProperty(elem, 'offsetHeight', { value: contentHeight, configurable: true })
  // jsdom reports zero offset sizes, so supply the layout box for the parent
  // that getBoundingClientRect() would correspond to.
  Object.defineProperty(parent, 'offsetWidth', {
    configurable: true,
    get: () => parentWidth - (ancestorScale < 0 ? 0 : 0)
  })
  Object.defineProperty(parent, 'offsetHeight', {
    configurable: true,
    get: () => parentHeight
  })

  const originX = contentWidth / 2
  const originY = contentHeight / 2

  const panzoom = Panzoom(elem, { noBind: true, ...config.options } as any)

  function remeasure() {
    const scale = panzoom.getScale()
    const pan = panzoom.getPan()
    const unit = ancestorScale
    const contentLeft = (padding + border) * unit
    const contentTop = (padding + border) * unit
    const rectLeft = contentLeft + unit * ((1 - scale) * originX + scale * pan.x)
    const rectTop = contentTop + unit * ((1 - scale) * originY + scale * pan.y)
    const rectWidth = unit * scale * contentWidth
    const rectHeight = unit * scale * contentHeight

    elem.getBoundingClientRect = function () {
      return {
        left: rectLeft,
        top: rectTop,
        width: rectWidth,
        height: rectHeight,
        right: rectLeft + rectWidth,
        bottom: rectTop + rectHeight,
        x: rectLeft,
        y: rectTop,
        toJSON() {
          return this
        }
      } as DOMRect
    }
    parent.getBoundingClientRect = function () {
      const width = parentWidth * unit
      const height = parentHeight * unit
      return {
        left: 0,
        top: 0,
        width,
        height,
        right: width,
        bottom: height,
        x: 0,
        y: 0,
        toJSON() {
          return this
        }
      } as DOMRect
    }
  }

  remeasure()

  return {
    parent,
    elem,
    panzoom: panzoom,
    panels: installFrameController(),
    remeasure,
    resize: (width, height) => {
      parentWidth = width
      parentHeight = height
      parent.style.width = `${width - padding * 2 - border * 2}px`
      parent.style.height = `${height - padding * 2 - border * 2}px`
      remeasure()
    },
    setAncestorScale: (value) => {
      ancestorScale = value
      remeasure()
    },
    destroy: () => {
      panzoom.destroy()
      restoreFrameController()
      document.body.removeChild(parent)
    }
  }
}

function assertClose(assert: Assert, actual: number, expected: number, message: string) {
  assert.ok(Math.abs(actual - expected) < 1e-6, `${message}: expected ${expected}, got ${actual}`)
}

function assertRegionClose(assert: Assert, actual: any, expected: any, message: string) {
  for (const key of ['x', 'y', 'width', 'height']) {
    assertClose(assert, actual[key], expected[key], `${message}.${key}`)
  }
}

function regionOfDetail(event: Event) {
  return (event as CustomEvent<PanzoomEventDetail>).detail
}

QUnit.module('zoomToRegion', () => {
  QUnit.test('exists on the Panzoom object', (assert) => {
    const div = document.createElement('div')
    document.body.appendChild(div)
    const panzoom = Panzoom(div)
    assert.strictEqual(typeof panzoom.zoomToRegion, 'function')
    assert.strictEqual(typeof panzoom.zoomToPoint, 'function', 'zoomToPoint is unchanged')
    document.body.removeChild(div)
  })

  QUnit.test('frames a region without padding, respecting its aspect ratio', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false }
    })
    const result = harness.panzoom.zoomToRegion({ x: 100, y: 50, width: 400, height: 300 })
    harness.remeasure()

    // 600/400 = 1.5, 400/300 = 1.333: height is the limiting dimension.
    assertClose(assert, result.scale, 400 / 300, 'scale')
    assertClose(assert, result.x, 25, 'x')
    assertClose(assert, result.y, 25, 'y')
    assert.strictEqual(result.clipped, false)
    assert.deepEqual(result.clipReasons, [])
    assertRegionClose(
      assert,
      result.visibleRegion,
      { x: 100, y: 50, width: 400, height: 300 },
      'visible'
    )
    assert.strictEqual(result.complete, true)
    harness.destroy()
  })

  QUnit.test('leaves the requested screen-space padding on all sides', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false }
    })
    const result = harness.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { padding: 20 }
    )
    harness.remeasure()

    // Usable area is 560 x 360; height limits: 360/300.
    assertClose(assert, result.scale, 360 / 300, 'scale')
    assertClose(assert, result.x, 140 / 1.2 - 100, 'x')
    assertClose(assert, result.y, 80 / 1.2 - 50, 'y')
    assert.strictEqual(result.clipped, false)

    // Verify the region's actual screen rectangle sits inside the padding.
    const scale = result.scale
    const origin = { x: 400, y: 300 }
    const left = (1 - scale) * origin.x + scale * (result.x + 100)
    const top = (1 - scale) * origin.y + scale * (result.y + 50)
    const right = left + scale * 400
    const bottom = top + scale * 300
    assertClose(assert, left, 60, 'left padding')
    assertClose(assert, top, 20, 'top padding')
    assertClose(assert, 600 - right, 60, 'right padding')
    assertClose(assert, 400 - bottom, 20, 'bottom padding')
    harness.destroy()
  })

  QUnit.test('accepts array and object padding forms', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false }
    })
    const asArray = harness.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { padding: [20, 40, 20, 40] }
    )
    harness.remeasure()
    const asObject = harness.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { padding: { top: 20, right: 40, bottom: 20, left: 40 } }
    )
    assertClose(assert, asArray.scale, asObject.scale, 'same scale')
    assertClose(assert, asArray.x, asObject.x, 'same x')
    assertClose(assert, asArray.y, asObject.y, 'same y')
    assertClose(assert, asArray.scale, 360 / 300, 'height limits scale')
    harness.destroy()
  })

  QUnit.test('honors minScale and reports the visible part when clipped', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 300,
      parentHeight: 200,
      options: { animate: false, minScale: 1, maxScale: 4 }
    })
    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 800, height: 600 })
    harness.remeasure()

    // Fit would be 0.333, but minScale wins.
    assertClose(assert, result.scale, 1, 'scale clamped to minScale')
    assert.strictEqual(result.clipped, true, 'cannot show the whole region')
    assert.strictEqual(result.reason, 'minScale')
    assert.deepEqual(result.clipReasons, ['minScale'])
    // Centered crop: the region is bigger than the viewport on both axes.
    assertRegionClose(
      assert,
      result.visibleRegion,
      { x: 250, y: 200, width: 300, height: 200 },
      'visible region'
    )
    assert.ok(result.visibleRegion.width <= 800 && result.visibleRegion.height <= 600)
    harness.destroy()
  })

  QUnit.test('honors maxScale and stays fully visible when zooming in is capped', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false, minScale: 0.125, maxScale: 2 }
    })
    const result = harness.panzoom.zoomToRegion({ x: 400, y: 300, width: 10, height: 10 })
    harness.remeasure()

    assertClose(assert, result.scale, 2, 'scale capped at maxScale')
    assert.strictEqual(result.clipped, false, 'a smaller scale cannot clip a region')
    assertRegionClose(
      assert,
      result.visibleRegion,
      { x: 400, y: 300, width: 10, height: 10 },
      'visible'
    )
    harness.destroy()
  })

  QUnit.test('reports contain as the reason when containment prevents a fit', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false, contain: 'outside' }
    })
    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 800, height: 600 })
    harness.remeasure()

    // contain: outside requires at least 600/800 and 400/600.
    assertClose(assert, result.scale, 0.75, 'containment floor')
    assert.strictEqual(result.clipped, true)
    assert.strictEqual(result.reason, 'contain')
    assert.ok(result.clipReasons.indexOf('contain') > -1)
    harness.destroy()
  })

  QUnit.test('measures what the user sees through ancestor CSS scale and parent box', (assert) => {
    // Wider parent: height limits the fit, so vertical padding is exact.
    const tall = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      padding: 10,
      border: 5,
      options: { animate: false }
    })
    tall.setAncestorScale(2)
    const result = tall.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { padding: 20 }
    )
    tall.remeasure()

    const unit = 2
    const origin = { x: 400, y: 300 }
    const contentLeft = (10 + 5) * unit
    const viewTop = 5 * unit
    // The visible area is 1180 x 780 client px; usable is 1140 x 740.
    assertClose(assert, result.scale, Math.min(1140 / (unit * 400), 740 / (unit * 300)), 'scale')
    assertClose(assert, result.scale, 740 / 600, 'height limits')
    assert.strictEqual(result.clipped, false)

    const left =
      contentLeft + unit * ((1 - result.scale) * origin.x + result.scale * (result.x + 100))
    const top =
      contentLeft + unit * ((1 - result.scale) * origin.y + result.scale * (result.y + 50))
    assertClose(assert, top - viewTop, 20, 'screen-space top padding')
    assertClose(assert, viewTop + 780 - (top + unit * result.scale * 300), 20, 'bottom padding')
    assert.ok(left - 5 * unit >= 20 - 1e-6, 'at least the requested left padding')
    tall.destroy()

    // Taller parent: width limits the fit, so horizontal padding is exact.
    const wide = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 400,
      parentHeight: 900,
      padding: 10,
      border: 5,
      options: { animate: false }
    })
    wide.setAncestorScale(2)
    const wideResult = wide.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { padding: 20 }
    )
    wide.remeasure()

    const wideLeft =
      (10 + 5) * unit +
      unit * ((1 - wideResult.scale) * origin.x + wideResult.scale * (wideResult.x + 100))
    const wideTop =
      (10 + 5) * unit +
      unit * ((1 - wideResult.scale) * origin.y + wideResult.scale * (wideResult.y + 50))
    // Visible area is 780 x 1780; usable is 740 x 1740.
    assertClose(assert, wideResult.scale, 740 / (unit * 400), 'width limits')
    assertClose(assert, wideLeft - 5 * unit, 20, 'screen-space left padding')
    assertClose(assert, 5 * unit + 780 - (wideLeft + unit * wideResult.scale * 400), 20, 'right')
    assert.ok(wideTop - 5 * unit >= 20 - 1e-6, 'at least the requested top padding')
    wide.destroy()
  })

  QUnit.test('does not mistake screen pixels for content pixels', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false }
    })
    harness.setAncestorScale(2)
    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 800, height: 600 })
    harness.remeasure()

    // With 2x ancestor scale the visible area is 1200 x 800 client px,
    // and each content unit is 2 client px, so the full region fits at
    // 800 / (2 * 600) = 0.667. A naive client-pixel computation would
    // treat 600 client px as 600 content px and give 0.75 instead.
    assertClose(assert, result.scale, 800 / 1200, 'scale uses content units')
    harness.destroy()
  })

  QUnit.test('keeps a disabled axis fixed and reports it', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false, disableYAxis: true }
    })
    const result = harness.panzoom.zoomToRegion({ x: 300, y: 300, width: 100, height: 100 })
    harness.remeasure()

    // The fit scale is 400/100 = 4 (also capped at maxScale).
    // X is centered in 600px: the region's left edge is at 100.
    assertClose(assert, result.scale, 4, 'scale')
    assertClose(assert, result.x, 25, 'X centered')
    assert.strictEqual(result.y, 0, 'Y not changed')
    assert.strictEqual(result.clipped, true, 'region is not vertically visible')
    assert.ok(result.clipReasons.indexOf('axis') > -1, 'axis is reported')
    harness.destroy()
  })

  QUnit.test('respects disableZoom unless forced', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false, disableZoom: true, startScale: 1 }
    })
    // startScale is applied asynchronously on creation; paint it first.
    harness.panzoom.zoom(1, { animate: false, force: true })
    // The region is larger than the viewport, so at the fixed scale of 1
    // it cannot be fully visible.
    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 800, height: 600 })
    harness.remeasure()
    assert.strictEqual(result.scale, 1, 'scale untouched')
    assert.strictEqual(result.clipped, true)
    assert.deepEqual(result.clipReasons, ['disabled'])

    const forced = harness.panzoom.zoomToRegion(
      { x: 100, y: 50, width: 400, height: 300 },
      { force: true }
    )
    harness.remeasure()
    assertClose(assert, forced.scale, 400 / 300, 'force overrides disableZoom')
    harness.destroy()
  })

  QUnit.test('rejects negative and zero-area regions without changing the view', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      options: { animate: false }
    })
    harness.panzoom.pan(11, 12, { force: true })
    harness.panzoom.zoom(1.5, { force: true })
    const before = { pan: harness.panzoom.getPan(), scale: harness.panzoom.getScale() }

    const events: string[] = []
    const listener = (event: Event) => events.push(event.type)
    harness.elem.addEventListener('panzoomregionend', listener)
    harness.elem.addEventListener('panzoomregionstart', listener)

    assert.throws(() => harness.panzoom.zoomToRegion({ x: 0, y: 0, width: -5, height: 10 }))
    assert.throws(() => harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 10, height: -5 }))
    assert.throws(() => harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 0, height: 10 }))
    assert.throws(() => harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 10, height: 0 }))
    assert.throws(() => harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 0, height: 0 }))
    assert.throws(() => harness.panzoom.zoomToRegion({ x: NaN, y: 0, width: 10, height: 10 }))

    const after = { pan: harness.panzoom.getPan(), scale: harness.panzoom.getScale() }
    assert.deepEqual(after, before, 'view unchanged')
    assert.deepEqual(events, [], 'no region events')
    harness.elem.removeEventListener('panzoomregionend', listener)
    harness.elem.removeEventListener('panzoomregionstart', listener)
    harness.destroy()
  })

  QUnit.test('animates through fixed frames', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 300, easing: 'linear' }
    })
    const result = harness.panzoom.zoomToRegion({ x: 100, y: 50, width: 400, height: 300 })
    harness.remeasure()
    assert.strictEqual(result.complete, false, 'not complete while animating')
    assertClose(assert, result.scale, 400 / 300, 'target known up front')

    harness.panels.flush(0)
    harness.remeasure()
    assertClose(assert, harness.panzoom.getScale(), 1, 'starts at the current scale')
    assertClose(assert, harness.panzoom.getPan().x, 0, 'starts at the current pan')

    harness.panels.flush(150)
    harness.remeasure()
    assertClose(assert, harness.panzoom.getScale(), 1 + (400 / 300 - 1) / 2, 'halfway scale')
    assertClose(assert, harness.panzoom.getPan().x, 25 / 2, 'halfway pan')

    harness.panels.flush(300)
    harness.remeasure()
    assertClose(assert, harness.panzoom.getScale(), 400 / 300, 'final scale')
    assertClose(assert, harness.panzoom.getPan().x, 25, 'final pan')
    assert.strictEqual(result.complete, true)
    assert.strictEqual(harness.panels.pending(), 0, 'no frames left')
    harness.destroy()
  })

  QUnit.test('re-solves the same region when the container resizes mid-animation', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 400, easing: 'linear' }
    })
    let ended = 0
    const onEnd = () => ended++
    harness.elem.addEventListener('panzoomregionend', onEnd)
    const result = harness.panzoom.zoomToRegion({ x: 100, y: 50, width: 400, height: 300 })
    harness.remeasure()

    harness.panels.flush(0)
    harness.remeasure()
    harness.panels.flush(100)
    harness.remeasure()
    const xBefore = harness.panzoom.getPan().x
    const scaleBefore = harness.panzoom.getScale()

    // Widen the container as a closing side panel would.
    harness.resize(900, 400)
    harness.panels.flush(120)
    harness.remeasure()
    // The animation continues from the current on-screen position, so the
    // state does not jump when the target is re-solved.
    assertClose(assert, harness.panzoom.getPan().x, xBefore, 'no jump in pan')
    assertClose(assert, harness.panzoom.getScale(), scaleBefore, 'no jump in scale')

    harness.panels.flush(400)
    harness.remeasure()
    // In the wider container the height still limits the fit, so the same
    // scale is expected, now centered horizontally in 900px.
    const finalResult = result
    assertClose(assert, harness.panzoom.getScale(), 400 / 300, 'final scale')
    const screenLeft =
      (1 - finalResult.scale) * 400 + finalResult.scale * (harness.panzoom.getPan().x + 100)
    const screenRight = screenLeft + finalResult.scale * 400
    assertClose(assert, screenLeft, (900 - 400 * finalResult.scale) / 2, 'centered left')
    assertClose(assert, 900 - screenRight, screenLeft, 'centered right')
    assert.strictEqual(ended, 1, 'exactly one end event')
    harness.elem.removeEventListener('panzoomregionend', onEnd)
    harness.destroy()
  })

  QUnit.test(
    'a new zoomToRegion cancels the old framing, leaving one then another end',
    (assert) => {
      const harness = createHarness({
        contentWidth: 800,
        contentHeight: 600,
        parentWidth: 600,
        parentHeight: 400,
        options: { animate: true, duration: 200, easing: 'linear' }
      })
      const events: string[] = []
      const onStart = () => events.push('start')
      const onEnd = () => events.push('end')
      const onCancel = () => events.push('cancel')
      harness.elem.addEventListener('panzoomregionstart', onStart)
      harness.elem.addEventListener('panzoomregionend', onEnd)
      harness.elem.addEventListener('panzoomregioncancel', onCancel)

      const first = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
      harness.remeasure()
      harness.panels.flush(0)
      assert.strictEqual(first.complete, false)

      const second = harness.panzoom.zoomToRegion({ x: 400, y: 300, width: 200, height: 200 })
      harness.remeasure()
      assert.deepEqual(events, ['start', 'cancel', 'start'], 'only the latest start survives')
      assert.strictEqual(first.complete, true, 'cancelled operation is complete')

      harness.panels.flush(0)
      harness.panels.flush(200)
      assert.deepEqual(events, ['start', 'cancel', 'start', 'end'], 'one end for the latest')
      assert.strictEqual(second.complete, true)
      harness.elem.removeEventListener('panzoomregionstart', onStart)
      harness.elem.removeEventListener('panzoomregionend', onEnd)
      harness.elem.removeEventListener('panzoomregioncancel', onCancel)
      harness.destroy()
    }
  )

  QUnit.test('an end event is never emitted twice for one framing', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 100, easing: 'linear' }
    })
    let ends = 0
    const onEnd = () => ends++
    harness.elem.addEventListener('panzoomregionend', onEnd)
    harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
    harness.panels.flush(0)
    harness.panels.flush(50)
    harness.panels.flush(100)
    harness.panels.flush(150)
    assert.strictEqual(ends, 1)
    harness.elem.removeEventListener('panzoomregionend', onEnd)
    harness.destroy()
  })

  QUnit.test('an ordinary pan cancels framing without leaving an end event', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 200, easing: 'linear' }
    })
    const events: string[] = []
    const onEnd = () => events.push('end')
    const onCancel = () => events.push('cancel')
    harness.elem.addEventListener('panzoomregionend', onEnd)
    harness.elem.addEventListener('panzoomregioncancel', onCancel)

    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
    harness.panels.flush(0)
    harness.panzoom.pan(30, 40, { force: true })
    assert.deepEqual(events, ['cancel'])
    assert.strictEqual(result.complete, true)

    harness.panels.flush(200)
    assert.deepEqual(events, ['cancel'], 'stale end never fires')
    harness.elem.removeEventListener('panzoomregionend', onEnd)
    harness.elem.removeEventListener('panzoomregioncancel', onCancel)
    harness.destroy()
  })

  QUnit.test('a user drag cancels framing and keeps only the drag end', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 200, easing: 'linear' }
    })
    const events: string[] = []
    const onEnd = () => events.push('end')
    const onCancel = () => events.push('cancel')
    harness.elem.addEventListener('panzoomregionend', onEnd)
    harness.elem.addEventListener('panzoomregioncancel', onCancel)

    harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
    harness.panels.flush(0)

    const down = new PointerEvent('pointerdown', { clientX: 10, clientY: 10 })
    harness.panzoom.handleDown(down)
    assert.deepEqual(events, ['cancel'], 'framing cancelled on pointer down')

    const move = new PointerEvent('pointermove', { clientX: 30, clientY: 30 })
    harness.panzoom.handleMove(move)
    const up = new PointerEvent('pointerup', { clientX: 30, clientY: 30 })
    harness.panzoom.handleUp(up)

    harness.panels.flush(200)
    assert.deepEqual(events, ['cancel'], 'no region end from the cancelled framing')
    harness.elem.removeEventListener('panzoomregionend', onEnd)
    harness.elem.removeEventListener('panzoomregioncancel', onCancel)
    harness.destroy()
  })

  QUnit.test('cancel() from the public result stops framing and is idempotent', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: true, duration: 200, easing: 'linear' }
    })
    let ends = 0
    let cancels = 0
    const onEnd = () => ends++
    const onCancel = () => cancels++
    harness.elem.addEventListener('panzoomregionend', onEnd)
    harness.elem.addEventListener('panzoomregioncancel', onCancel)

    const result = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
    harness.panels.flush(0)
    result.cancel()
    result.cancel()
    harness.panels.flush(200)
    assert.strictEqual(cancels, 1)
    assert.strictEqual(ends, 0)
    harness.elem.removeEventListener('panzoomregionend', onEnd)
    harness.elem.removeEventListener('panzoomregioncancel', onCancel)
    harness.destroy()
  })

  QUnit.test('keeps working for consecutive framings', (assert) => {
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 600,
      parentHeight: 400,
      options: { animate: false }
    })
    const first = harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 100, height: 100 })
    harness.remeasure()
    assertClose(assert, first.scale, 4, 'first framing hits maxScale')
    const second = harness.panzoom.zoomToRegion({ x: 600, y: 400, width: 200, height: 200 })
    harness.remeasure()
    assertClose(assert, second.scale, 2, 'second framing fits its own region')
    assert.strictEqual(second.clipped, false)
    const screenX = (1 - second.scale) * 400 + second.scale * (harness.panzoom.getPan().x + 600)
    assertClose(assert, screenX, (600 - 400) / 2, 'second region centered')
    harness.destroy()
  })

  QUnit.test('emits region detail with the requested and visible regions', (assert) => {
    const done = assert.async()
    const harness = createHarness({
      contentWidth: 800,
      contentHeight: 600,
      parentWidth: 300,
      parentHeight: 200,
      options: { animate: false, minScale: 1 }
    })
    harness.elem.addEventListener('panzoomregionend', (event) => {
      const detail = regionOfDetail(event)
      assert.deepEqual(detail.region, { x: 0, y: 0, width: 800, height: 600 })
      assert.strictEqual(detail.clipped, true)
      assert.strictEqual(detail.reason, 'minScale')
      assert.deepEqual(detail.clipReasons, ['minScale'])
      assert.deepEqual(detail.visibleRegion, { x: 250, y: 200, width: 300, height: 200 })
      assert.strictEqual(detail.scale, 1)
      harness.destroy()
      done()
    })
    harness.panzoom.zoomToRegion({ x: 0, y: 0, width: 800, height: 600 })
    harness.remeasure()
  })

  QUnit.test('frames regions on SVG content using its own origin', (assert) => {
    const svgNS = 'http://www.w3.org/2000/svg'
    const parent = document.createElement('div')
    const svg = document.createElementNS(svgNS, 'svg') as SVGElement
    parent.appendChild(svg)
    document.body.appendChild(parent)

    // Panzoom treats the <svg> element as HTML-like; use a child <g>
    // so the SVG transform-origin (0 0) path is exercised.
    const group = document.createElementNS(svgNS, 'g') as SVGGElement
    svg.appendChild(group)
    const contentWidth = 800
    const contentHeight = 600
    Object.defineProperty(group, 'getBBox', {
      configurable: true,
      value: () => ({ x: 0, y: 0, width: contentWidth, height: contentHeight })
    })
    Object.defineProperty(group, 'offsetWidth', { value: contentWidth, configurable: true })
    Object.defineProperty(group, 'offsetHeight', { value: contentHeight, configurable: true })
    // Panzoom's parent is the group's actual parent, the <svg> element.
    Object.defineProperty(svg, 'offsetWidth', { value: 600, configurable: true })
    Object.defineProperty(svg, 'offsetHeight', { value: 400, configurable: true })

    const panzoom = Panzoom(group, { noBind: true } as any)

    function remeasure() {
      const scale = panzoom.getScale()
      const pan = panzoom.getPan()
      // SVG origin is 0 0
      group.getBoundingClientRect = () =>
        ({
          left: pan.x * scale,
          top: pan.y * scale,
          width: contentWidth * scale,
          height: contentHeight * scale,
          right: (pan.x + contentWidth) * scale,
          bottom: (pan.y + contentHeight) * scale,
          x: pan.x * scale,
          y: pan.y * scale,
          toJSON() {
            return this
          }
        }) as DOMRect
      svg.getBoundingClientRect = () =>
        ({
          left: 0,
          top: 0,
          width: 600,
          height: 400,
          right: 600,
          bottom: 400,
          x: 0,
          y: 0,
          toJSON() {
            return this
          }
        }) as DOMRect
    }
    remeasure()

    const result = panzoom.zoomToRegion({ x: 100, y: 50, width: 400, height: 300 })
    assertClose(assert, result.scale, 400 / 300, 'scale')
    // With origin 0 0: screen = scale * (pan + c).
    const screenLeft = result.scale * (result.x + 100)
    const screenTop = result.scale * (result.y + 50)
    // The region is 400 * scale wide and centered in the 600px parent.
    assertClose(assert, screenLeft, (600 - 400 * result.scale) / 2, 'centered horizontally')
    assertClose(assert, screenTop, (400 - 300 * result.scale) / 2, 'centered vertically')
    assert.strictEqual(result.clipped, false)

    panzoom.destroy()
    document.body.removeChild(parent)
  })

  QUnit.test('leaves zoomToPoint behavior untouched', (assert) => {
    const div = document.createElement('div')
    document.body.appendChild(div)
    const panzoom = Panzoom(div)
    panzoom.zoomToPoint(2, { clientX: 0, clientY: 0 })
    assert.strictEqual(panzoom.getScale(), 2)
    document.body.removeChild(div)
  })
})
