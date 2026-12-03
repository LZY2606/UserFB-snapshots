// Bottom sheet controller for MicroModal.
// Drives a three-stop (content / half / full) dockable sheet using the
// visual viewport as the source of usable height, so the soft keyboard,
// collapsing browser toolbars and orientation changes never push the
// focused input or the submit button out of the visible area.

const SHEET_CLASS = 'micromodal-bottom-sheet'
const CONTENT_CLASS = 'micromodal-sheet__content'
const HANDLE_CLASS = 'micromodal-sheet__handle'

// stop indices, ordered from smallest to largest
export const STOP_CONTENT = 0
export const STOP_HALF = 1
export const STOP_FULL = 2

const clamp = (value, min, max) => Math.min(Math.max(value, min), max)

const STOP_NAMES = { content: STOP_CONTENT, half: STOP_HALF, full: STOP_FULL }

const parseStop = (value) => {
  if (typeof value === 'number') return clamp(value, STOP_CONTENT, STOP_FULL)
  if (typeof value === 'string' && Object.prototype.hasOwnProperty.call(STOP_NAMES, value)) {
    return STOP_NAMES[value]
  }
  return STOP_HALF
}

/**
 * Minimal EventTarget-ish emitter so the controller can be inspected
 * (and tested) without relying on a global EventTarget constructor.
 */
class Emitter {
  constructor () {
    this.listeners = {}
  }

  on (type, handler) {
    if (!this.listeners[type]) this.listeners[type] = []
    this.listeners[type].push(handler)
  }

  off (type, handler) {
    const handlers = this.listeners[type]
    if (!handlers) return
    const index = handlers.indexOf(handler)
    if (index > -1) handlers.splice(index, 1)
  }

  emit (type, detail) {
    (this.listeners[type] || []).forEach(handler => handler(detail))
  }
}

/**
 * Controls a single bottom sheet instance.
 */
export class BottomSheetController extends Emitter {
  /**
   * @param {object} modal the MicroModal Modal instance
   * @param {object} env  injected environment (window/document), keeps the
   *                      controller testable with a controllable viewport
   */
  constructor (modal, env = {}) {
    super()
    this.modal = modal
    this.win = env.window || (typeof window !== 'undefined' ? window : null)
    this.doc = env.document || (typeof document !== 'undefined' ? document : null)

    const config = modal.config.bottomSheet || {}
    this.config = {
      // when false the sheet can never be dragged past the content stop
      // into the close zone; the content stop itself stays reachable
      draggable: config.draggable !== false,
      // fraction of the visible height the sheet must be dragged down to close
      closeThreshold: typeof config.closeThreshold === 'number' ? config.closeThreshold : 0.25,
      halfHeight: typeof config.halfHeight === 'number' ? config.halfHeight : 0.5,
      fullHeight: typeof config.fullHeight === 'number' ? config.fullHeight : 0.92,
      // px of drag past the lowest stop before releasing counts as a close
      closeDragDistance: typeof config.closeDragDistance === 'number' ? config.closeDragDistance : 120,
      initialStop: parseStop(config.initialStop)
    }

    this.root = modal.modal
    this.container = this.root.querySelector('.modal__container')
    this.handle = this.root.querySelector(`.${ HANDLE_CLASS }`)
    this.scrollable = this.container.querySelector(`.${ CONTENT_CLASS }`) || this.container.querySelector('.modal__content') || this.container

    this.active = false
    this.visibleHeight = 0
    this.stops = [] // sheet heights for [content, half, full]
    this.stopIndex = this.config.initialStop
    this.sheetHeight = 0
    this.drag = null
    this.dragMode = null // 'sheet' | 'scroll'
    this.rafId = 0
    this.frameQueued = false

    this.onViewportChange = this.onViewportChange.bind(this)
    this.onContentResize = this.onContentResize.bind(this)
    this.onTouchStart = this.onTouchStart.bind(this)
    this.onTouchMove = this.onTouchMove.bind(this)
    this.onTouchEnd = this.onTouchEnd.bind(this)
    this.onTouchCancel = this.onTouchCancel.bind(this)
    this.onFocusIn = this.onFocusIn.bind(this)

    this.resizeObserver = null
    if (typeof this.win.ResizeObserver === 'function') {
      this.resizeObserver = new this.win.ResizeObserver(this.onContentResize)
    }
  }

  /**
   * The usable height is always derived from the visual viewport. Falling
   * back to innerHeight is only a last resort; the layout viewport height is
   * deliberately never treated as available space.
   */
  getViewportHeight () {
    const vv = this.win.visualViewport
    if (vv && typeof vv.height === 'number' && vv.height > 0) return vv.height
    if (typeof this.win.innerHeight === 'number' && this.win.innerHeight > 0) return this.win.innerHeight
    return this.doc.documentElement.clientHeight || 0
  }

  /**
   * Offset of the visual viewport from the top of the layout viewport.
   * With an on-screen keyboard the visual viewport shrinks and (on some
   * browsers) shifts, so anchoring to its bottom keeps controls visible.
   */
  getViewportOffsetTop () {
    const vv = this.win.visualViewport
    return vv && typeof vv.offsetTop === 'number' ? vv.offsetTop : 0
  }

  /**
   * Natural height of the sheet content, clamped to what the viewport allows.
   */
  measureContentHeight () {
    if (!this.container) return 0
    // measure without the sheet's own max-height constraint by reading
    // scrollHeight of the scroll region plus the fixed (non-scrolling) parts
    const scrollable = this.scrollable
    const content = scrollable === this.container ? this.container.scrollHeight : scrollable.scrollHeight
    const extra = scrollable === this.container ? 0 : this.container.offsetHeight - scrollable.offsetHeight
    return Math.max(0, content + extra)
  }

  /**
   * Re-reads the public options so options changed through
   * MicroModal.config() before a re-open take effect.
   */
  refreshConfig () {
    const config = this.modal.config.bottomSheet || {}
    this.config.draggable = config.draggable !== false
    this.config.closeThreshold = typeof config.closeThreshold === 'number' ? config.closeThreshold : 0.25
    this.config.halfHeight = typeof config.halfHeight === 'number' ? config.halfHeight : 0.5
    this.config.fullHeight = typeof config.fullHeight === 'number' ? config.fullHeight : 0.92
    this.config.closeDragDistance = typeof config.closeDragDistance === 'number' ? config.closeDragDistance : 120
    this.config.initialStop = parseStop(config.initialStop)
  }

  /**
   * Recomputes the three stop heights from the current visible height.
   * Each stop keeps its semantic meaning (content / half / full): the
   * content stop wraps the natural content height, while half and full are
   * fractions of the visible height. The content stop never exceeds the
   * full stop, so a very tall form simply docks at full instead of
   * producing an out-of-order stop.
   */
  recomputeStops () {
    const visible = this.getViewportHeight()
    this.visibleHeight = visible
    const full = clamp(visible * this.config.fullHeight, 0, visible)
    const content = clamp(this.measureContentHeight(), 0, full)
    // half never clips the natural content and never exceeds full; when the
    // content is already taller than the nominal half stop they coincide
    const half = clamp(visible * this.config.halfHeight, content, full)

    this.stops = [
      Math.round(content),
      Math.round(half),
      Math.round(full)
    ]
    return this.stops
  }

  /**
   * Keeps the requested stop index valid for the current stop set.
   */
  clampStopIndex (index) {
    return clamp(index, STOP_CONTENT, STOP_FULL)
  }

  /**
   * Applies a sheet height, anchoring the panel to the bottom of the
   * visual viewport (not the layout viewport).
   */
  applyHeight (height, animated) {
    const visible = this.visibleHeight || this.getViewportHeight()
    const safe = clamp(height, 0, visible)
    this.sheetHeight = safe
    const offsetTop = this.getViewportOffsetTop()
    const top = offsetTop + (visible - safe)

    if (this.container) {
      this.container.style.height = `${ safe }px`
      this.container.style.top = `${ top }px`
      this.container.classList.toggle('is-animating', animated === true)
    }
    this.root.setAttribute('data-sheet-stop', String(this.stopIndex))
    this.root.setAttribute('data-sheet-height', String(Math.round(safe)))
  }

  /**
   * Snaps to one of the three stops. The selected stop level is remembered
   * across viewport changes (keyboard, toolbar, orientation).
   */
  snapTo (index, animated = true) {
    this.stopIndex = this.clampStopIndex(index)
    const height = this.stops[this.stopIndex] || 0
    this.applyHeight(height, animated)
    this.emit('stop', { index: this.stopIndex, height })
  }

  /**
   * Recomputes stops while preserving the user's chosen stop level.
   * While a drag is in progress the sheet follows the finger instead of
   * snapping, but its height is still clamped to the new visible area.
   */
  relayout (animated = false) {
    const previousIndex = this.stopIndex
    this.recomputeStops()
    if (this.drag && this.dragMode === 'sheet') {
      const min = this.config.draggable ? 0 : this.stops[STOP_CONTENT]
      const clamped = clamp(this.sheetHeight, min, this.visibleHeight)
      this.applyHeight(clamped, false)
    } else {
      this.snapTo(previousIndex, animated)
    }
    this.ensureFocusedElementVisible()
  }

  /**
   * Makes sure the element being edited and any submit button stay inside
   * the visible region. Called on viewport changes and after drags.
   */
  ensureFocusedElementVisible () {
    if (!this.active || !this.container) return
    const visibleTop = this.getViewportOffsetTop()
    const visibleBottom = visibleTop + this.visibleHeight

    // Keep a submit/primary action inside the sheet when content grows.
    const submit = this.container.querySelector('button[type="submit"], .modal__btn-primary')
    if (submit) {
      const submitRect = submit.getBoundingClientRect()
      if (submitRect.bottom > visibleBottom && this.stopIndex < STOP_FULL) {
        this.snapTo(STOP_FULL, true)
        return
      }
    }

    const active = this.doc.activeElement
    if (!active || !this.container.contains(active)) return

    const containerRect = this.container.getBoundingClientRect()
    const activeRect = active.getBoundingClientRect()
    const needsLift = activeRect.bottom > visibleBottom || activeRect.top < visibleTop

    // If the focused control would leave the visible area, grow the sheet
    // (up to full) rather than scroll the page. The chosen stop is restored
    // on blur via viewport relayout.
    if (needsLift && this.stopIndex < STOP_FULL) {
      this.snapTo(STOP_FULL, true)
      return
    }

    // Finally, scroll the sheet's own region if the control is still cut.
    if (activeRect.bottom > containerRect.bottom || activeRect.top < containerRect.top) {
      active.scrollIntoView({ block: 'nearest' })
    }
  }

  onViewportChange () {
    if (!this.active) return
    // Coalesce rapid resize events (keyboard + toolbar + orientation).
    if (this.frameQueued) return
    this.frameQueued = true
    this.rafId = this.win.requestAnimationFrame(() => {
      this.frameQueued = false
      this.relayout(true)
    })
  }

  onContentResize () {
    if (!this.active) return
    // Content grew/shrank dynamically: re-measure, keep stop level, and
    // make sure boundaries still hold even while a drag is in progress.
    this.recomputeStops()
    if (this.drag && this.dragMode === 'sheet') {
      const min = this.config.draggable ? 0 : this.stops[STOP_CONTENT]
      const clamped = clamp(this.sheetHeight, min, this.visibleHeight)
      this.applyHeight(clamped, false)
    } else {
      this.snapTo(this.stopIndex, false)
    }
    this.ensureFocusedElementVisible()
  }

  /**
   * Touch handling. Content gestures go to the inner scroll region first;
   * the sheet only takes over when the region is scrolled to the top and
   * the finger moves down. Once handed over, the gesture never flips back.
   */
  onTouchStart (event) {
    if (!this.active) return
    const touch = event.touches[0]
    if (!touch) return

    this.drag = {
      startY: touch.clientY,
      startHeight: this.sheetHeight,
      // decide ownership lazily on the first move so scrolling wins by default
      decided: false
    }
    this.dragMode = null
  }

  onTouchMove (event) {
    if (!this.active || !this.drag) return
    const touch = event.touches[0]
    if (!touch) return
    const deltaY = touch.clientY - this.drag.startY

    if (!this.drag.decided) {
      // Ignore the first few px of jitter while deciding.
      if (Math.abs(deltaY) < 6) return
      this.drag.decided = true

      const atTop = this.scrollable.scrollTop <= 0
      const movingDown = deltaY > 0
      const onHandle = this.handle && this.handle.contains(event.target)

      if (onHandle || (atTop && movingDown)) {
        this.dragMode = 'sheet'
        if (this.container) this.container.classList.add('is-dragging')
      } else {
        // Inner scroll owns the whole gesture; do not fight for it.
        this.dragMode = 'scroll'
        return
      }
    }

    if (this.dragMode !== 'sheet') return

    event.preventDefault()
    const next = this.drag.startHeight - deltaY
    const min = this.config.draggable ? 0 : this.stops[STOP_CONTENT]
    const max = this.visibleHeight
    this.applyHeight(clamp(next, min, max), false)
  }

  nearestStopForHeight (height) {
    let best = STOP_CONTENT
    let bestDistance = Infinity
    for (let i = STOP_CONTENT; i <= STOP_FULL; i++) {
      const distance = Math.abs(this.stops[i] - height)
      if (distance < bestDistance) {
        bestDistance = distance
        best = i
      }
    }
    return best
  }

  onTouchEnd () {
    if (!this.drag) return
    const wasSheetDrag = this.dragMode === 'sheet'
    const currentHeight = this.sheetHeight

    if (wasSheetDrag) {
      if (this.container) this.container.classList.remove('is-dragging')
      const draggedBelowContent = currentHeight < this.stops[STOP_CONTENT]
      const distancePast = this.stops[STOP_CONTENT] - currentHeight
      const thresholdPx = Math.min(
        this.config.closeDragDistance,
        this.visibleHeight * this.config.closeThreshold
      )

      if (
        this.config.draggable &&
        draggedBelowContent &&
        distancePast >= thresholdPx
      ) {
        this.finishDrag()
        this.emit('request-close')
        return
      }

      const target = this.nearestStopForHeight(currentHeight)
      this.snapTo(target, true)
    }

    this.finishDrag()
    this.ensureFocusedElementVisible()
  }

  onTouchCancel () {
    if (!this.drag) return
    // A cancelled gesture always returns to the nearest valid stop.
    if (this.container) this.container.classList.remove('is-dragging')
    const target = this.nearestStopForHeight(this.sheetHeight)
    this.snapTo(target, true)
    this.finishDrag()
  }

  finishDrag () {
    this.drag = null
    this.dragMode = null
  }

  onFocusIn () {
    // The keyboard may appear asynchronously after focus; the viewport
    // resize handler covers relayout, this covers already-open keyboards.
    if (this.win.requestAnimationFrame) {
      this.win.requestAnimationFrame(() => this.ensureFocusedElementVisible())
    }
  }

  attach () {
    if (this.active) return
    this.active = true
    this.refreshConfig()
    this.stopIndex = this.config.initialStop
    this.root.classList.add(SHEET_CLASS)
    this.root.setAttribute('data-sheet', 'true')
    // debugging / testing handle to the live controller
    this.root.__micromodalSheet = this

    this.recomputeStops()
    this.snapTo(this.stopIndex, false)

    const vv = this.win.visualViewport
    if (vv) {
      vv.addEventListener('resize', this.onViewportChange)
      vv.addEventListener('scroll', this.onViewportChange)
    }
    this.win.addEventListener('resize', this.onViewportChange)
    this.win.addEventListener('orientationchange', this.onViewportChange)

    if (this.resizeObserver && this.scrollable) {
      this.resizeObserver.observe(this.scrollable)
      if (this.scrollable !== this.container) this.resizeObserver.observe(this.container)
    }

    this.root.addEventListener('touchstart', this.onTouchStart, { passive: true })
    this.root.addEventListener('touchmove', this.onTouchMove, { passive: false })
    this.root.addEventListener('touchend', this.onTouchEnd)
    this.root.addEventListener('touchcancel', this.onTouchCancel)
    this.container.addEventListener('focusin', this.onFocusIn)
  }

  detach () {
    if (!this.active) return
    this.active = false
    if (this.rafId) this.win.cancelAnimationFrame(this.rafId)
    this.frameQueued = false

    const vv = this.win.visualViewport
    if (vv) {
      vv.removeEventListener('resize', this.onViewportChange)
      vv.removeEventListener('scroll', this.onViewportChange)
    }
    this.win.removeEventListener('resize', this.onViewportChange)
    this.win.removeEventListener('orientationchange', this.onViewportChange)

    // Unobserve rather than disconnect: the same observer instance is
    // reused when the sheet reopens.
    if (this.resizeObserver) {
      this.resizeObserver.unobserve(this.scrollable)
      if (this.scrollable !== this.container) this.resizeObserver.unobserve(this.container)
    }

    this.root.removeEventListener('touchstart', this.onTouchStart)
    this.root.removeEventListener('touchmove', this.onTouchMove)
    this.root.removeEventListener('touchend', this.onTouchEnd)
    this.root.removeEventListener('touchcancel', this.onTouchCancel)
    if (this.container) this.container.removeEventListener('focusin', this.onFocusIn)

    this.root.classList.remove(SHEET_CLASS)
    this.root.removeAttribute('data-sheet')
    this.root.removeAttribute('data-sheet-stop')
    this.root.removeAttribute('data-sheet-height')
    delete this.root.__micromodalSheet
    if (this.container) {
      this.container.style.height = ''
      this.container.style.top = ''
      this.container.classList.remove('is-animating', 'is-dragging')
    }
    this.finishDrag()
  }
}

export default BottomSheetController
