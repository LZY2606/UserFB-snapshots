/* global define, module */
(function (root, factory) {
  if (typeof define === 'function' && define.amd) {
    define(factory)
  } else if (typeof exports === 'object') {
    module.exports = factory()
  } else {
    root.tingle = factory()
  }
}(this, function () {
  /* ----------------------------------------------------------- */
  /* == modal */
  /* ----------------------------------------------------------- */

  var isBusy = false

  /* ----------------------------------------------------------- */
  /* == stack support (opt-in via `stack: true`) */
  /* ----------------------------------------------------------- */

  var STACK_Z_BASE = 1000

  function clampNumber (value, min, max) {
    value = Number(value) || 0
    if (value < min) return min
    if (value > max) return max
    return value
  }

  function readPageScrollY () {
    if (typeof window.pageYOffset === 'number') return window.pageYOffset
    return (document.documentElement && document.documentElement.scrollTop) ||
      (document.body && document.body.scrollTop) || 0
  }

  function restoreInlineDeclaration (style, prop, value, priority) {
    if (value) {
      style.setProperty(prop, value, priority || '')
    } else {
      style.removeProperty(prop)
    }
  }

  /* A control is usable when it is connected, enabled and not hidden
     (attribute, inline or cascaded). The walk covers ancestors so a
     control inside a hidden container is excluded as well. */
  function isUsableControl (el) {
    if (!el || el.nodeType !== 1) return false
    if (el.tagName === 'INPUT' && el.type === 'hidden') return false
    if (el.disabled === true || el.hasAttribute('disabled')) return false
    if (el.hasAttribute('hidden') || el.hidden === true) return false
    if (typeof el.closest === 'function' && el.closest('fieldset[disabled]')) return false

    var node = el
    while (node && node.nodeType === 1) {
      if (node.hasAttribute && node.hasAttribute('hidden')) return false

      var inlineDisplay = node.style && node.style.display
      var inlineVisibility = node.style && node.style.visibility
      if (inlineDisplay === 'none') return false
      if (inlineVisibility === 'hidden' || inlineVisibility === 'collapse') return false

      var computed = null
      try {
        computed = window.getComputedStyle ? window.getComputedStyle(node) : null
      } catch (err) {
        computed = null
      }
      if (computed) {
        if (computed.display === 'none') return false
        if (computed.visibility === 'hidden' || computed.visibility === 'collapse') return false
      }

      if (node === document.documentElement) break
      node = node.parentElement
    }
    return true
  }

  var FOCUSABLE_SELECTOR = [
    'a[href]',
    'area[href]',
    'button',
    'input',
    'select',
    'textarea',
    '[tabindex]',
    '[contenteditable]'
  ].join(',')

  function getFocusables (rootEl) {
    var nodes = rootEl.querySelectorAll(FOCUSABLE_SELECTOR)
    var result = []
    for (var i = 0; i < nodes.length; i++) {
      var el = nodes[i]
      if (el.getAttribute && el.getAttribute('contenteditable') === 'false') continue
      if (isUsableControl(el)) result.push(el)
    }
    return result
  }

  /* The modal root itself always counts as a scroll area; every node
     carrying `data-tingle-scroll` is an independent scroll region. */
  function collectScrollAreas (modal) {
    var rootEl = modal.modal
    var areas = [rootEl]
    var marked = rootEl.querySelectorAll('[data-tingle-scroll]')
    var seen = new Set([rootEl])
    for (var i = 0; i < marked.length; i++) {
      if (!seen.has(marked[i])) {
        seen.add(marked[i])
        areas.push(marked[i])
      }
    }
    return areas
  }

  function safeRect (el) {
    try {
      if (el && typeof el.getBoundingClientRect === 'function') return el.getBoundingClientRect()
    } catch (err) { /* no layout engine */ }
    return { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0 }
  }

  /* Minimal axis-aligned reveal of `target` inside one scroll area.
     Returns the scroll offsets that bring the target rect into the
     visible rectangle with the smallest displacement. A target larger
     than the area aligns its start edge; the result is then clamped to
     the current valid scroll range. */
  function minimalScrollOffsets (area, target) {
    var areaRect = safeRect(area)
    var targetRect = safeRect(target)

    var borderLeft = area.clientLeft || 0
    var borderTop = area.clientTop || 0
    var viewWidth = area.clientWidth || 0
    var viewHeight = area.clientHeight || 0

    var offsetX = (targetRect.left - areaRect.left) - borderLeft + (area.scrollLeft || 0)
    var offsetY = (targetRect.top - areaRect.top) - borderTop + (area.scrollTop || 0)

    var targetWidth = targetRect.width || 0
    var targetHeight = targetRect.height || 0

    var maxLeft = Math.max(0, (area.scrollWidth || 0) - viewWidth)
    var maxTop = Math.max(0, (area.scrollHeight || 0) - viewHeight)

    var currentLeft = area.scrollLeft || 0
    var currentTop = area.scrollTop || 0
    var wantedLeft = currentLeft
    var wantedTop = currentTop

    if (targetHeight >= viewHeight) {
      wantedTop = offsetY
    } else if (offsetY < currentTop) {
      wantedTop = offsetY
    } else if (offsetY + targetHeight > currentTop + viewHeight) {
      wantedTop = offsetY + targetHeight - viewHeight
    }

    if (targetWidth >= viewWidth) {
      wantedLeft = offsetX
    } else if (offsetX < currentLeft) {
      wantedLeft = offsetX
    } else if (offsetX + targetWidth > currentLeft + viewWidth) {
      wantedLeft = offsetX + targetWidth - viewWidth
    }

    return {
      top: clampNumber(wantedTop, 0, maxTop),
      left: clampNumber(wantedLeft, 0, maxLeft)
    }
  }

  function depthWithin (rootEl, el) {
    var depth = 0
    var node = el
    while (node && node !== rootEl) {
      depth++
      node = node.parentElement
    }
    return depth
  }

  /* Reveal a target only through the scroll areas that belong to this
     layer, innermost first. Never calls scrollIntoView and never touches
     the page or another stack layer. */
  function revealWithinLayer (modal, target) {
    if (!target || !modal.modal || !modal.modal.contains(target)) return

    var chain = []
    var areas = collectScrollAreas(modal)
    for (var i = 0; i < areas.length; i++) {
      var area = areas[i]
      if (area === target || area.contains(target)) chain.push(area)
    }
    // document order is outer-first; process deepest containers first
    chain.sort(function (a, b) {
      return depthWithin(modal.modal, b) - depthWithin(modal.modal, a)
    })

    for (var j = 0; j < chain.length; j++) {
      var scrollArea = chain[j]
      var next = minimalScrollOffsets(scrollArea, target)
      if (Number(scrollArea.scrollTop) !== next.top) scrollArea.scrollTop = next.top
      if (Number(scrollArea.scrollLeft) !== next.left) scrollArea.scrollLeft = next.left
    }
  }

  function focusInLayer (modal, el) {
    if (!el) return
    modal._stackFocusEl = el
    try {
      el.focus({ preventScroll: true })
    } catch (err) {
      try { el.focus() } catch (err2) { /* ignore */ }
    }
    if (document.activeElement !== el) {
      try { el.focus() } catch (err) { /* ignore */ }
    }
    if (el !== modal.modal) revealWithinLayer(modal, el)
  }

  /* Per-layer scroll freeze controller. While a layer is covered it
     snapshots every marked area (plus the window root), locks their
     inline overflow, and rolls scroll events back to the snapshot. */
  function createScrollController (modal) {
    var rootEl = modal.modal
    var records = new Map()
    var observer = null
    var scrollListener = null
    var wheelListener = null
    var frozen = false
    var microtaskQueued = false

    function snapshotNode (node) {
      var style = node.style
      return {
        node: node,
        top: Number(node.scrollTop) || 0,
        left: Number(node.scrollLeft) || 0,
        overflowX: style.getPropertyValue('overflow-x'),
        overflowXPriority: style.getPropertyPriority('overflow-x'),
        overflowY: style.getPropertyValue('overflow-y'),
        overflowYPriority: style.getPropertyPriority('overflow-y'),
        frozen: true
      }
    }

    function applyFreeze (rec) {
      rec.node.style.setProperty('overflow-x', 'hidden', 'important')
      rec.node.style.setProperty('overflow-y', 'hidden', 'important')
      if (rec.node.classList) rec.node.classList.add('tingle-scroll-frozen')
      rec.frozen = true
    }

    function restoreOverflow (rec) {
      var style = rec.node.style
      restoreInlineDeclaration(style, 'overflow-x', rec.overflowX, rec.overflowXPriority)
      restoreInlineDeclaration(style, 'overflow-y', rec.overflowY, rec.overflowYPriority)
      if (rec.node.classList) rec.node.classList.remove('tingle-scroll-frozen')
    }

    function restoreOffsetsClipped (rec) {
      var maxTop = Math.max(0, (rec.node.scrollHeight || 0) - (rec.node.clientHeight || 0))
      var maxLeft = Math.max(0, (rec.node.scrollWidth || 0) - (rec.node.clientWidth || 0))
      rec.node.scrollTop = clampNumber(rec.top, 0, maxTop)
      rec.node.scrollLeft = clampNumber(rec.left, 0, maxLeft)
      rec.frozen = false
    }

    function onScrollCapture (event) {
      var rec = records.get(event.target)
      if (rec && rec.frozen) {
        if (Number(rec.node.scrollTop) !== rec.top) rec.node.scrollTop = rec.top
        if (Number(rec.node.scrollLeft) !== rec.left) rec.node.scrollLeft = rec.left
      }
    }

    function blockUserScroll (event) {
      // Covered layers never receive real input, but keep synthetic /
      // programmatic wheel and touch scrolling from moving frozen nodes.
      if (event.cancelable) event.preventDefault()
    }

    /* Reconcile the tracked node set with the current DOM after
       setContent, node replacement or marker changes. Newly added
       regions are frozen within the observer round (plus one
       microtask checkpoint). */
    function reconcile () {
      if (!frozen) return
      var current = collectScrollAreas(modal)
      var alive = new Set(current)

      records.forEach(function (rec, node) {
        if (!alive.has(node)) {
          // marker removed or node replaced/removed: hand the node back
          if (document.contains(node)) {
            restoreOverflow(rec)
            rec.frozen = false
          }
          records.delete(node)
        }
      })

      for (var j = 0; j < current.length; j++) {
        var node = current[j]
        if (!records.has(node)) {
          var rec = snapshotNode(node)
          records.set(node, rec)
          applyFreeze(rec)
        }
      }
    }

    function scheduleReconcile () {
      reconcile()
      if (microtaskQueued || typeof Promise === 'undefined') return
      microtaskQueued = true
      Promise.resolve().then(function () {
        microtaskQueued = false
        reconcile()
      })
    }

    var controller = {
      isFrozen: function () { return frozen },

      freeze: function () {
        if (frozen) return
        frozen = true

        var areas = collectScrollAreas(modal)
        for (var i = 0; i < areas.length; i++) {
          var rec = snapshotNode(areas[i])
          records.set(areas[i], rec)
          applyFreeze(rec)
        }

        scrollListener = onScrollCapture
        rootEl.addEventListener('scroll', scrollListener, true)

        wheelListener = blockUserScroll
        rootEl.addEventListener('wheel', wheelListener, { capture: true, passive: false })
        rootEl.addEventListener('touchmove', wheelListener, { capture: true, passive: false })

        if (typeof MutationObserver !== 'undefined') {
          observer = new MutationObserver(scheduleReconcile)
          observer.observe(rootEl, {
            childList: true,
            subtree: true,
            attributes: true,
            attributeFilter: ['data-tingle-scroll']
          })
        }
      },

      resume: function () {
        if (!frozen) return
        frozen = false

        if (observer) {
          try { observer.disconnect() } catch (err) { /* ignore */ }
          observer = null
        }
        if (scrollListener) {
          rootEl.removeEventListener('scroll', scrollListener, true)
          scrollListener = null
        }
        if (wheelListener) {
          rootEl.removeEventListener('wheel', wheelListener, { capture: true })
          rootEl.removeEventListener('touchmove', wheelListener, { capture: true })
          wheelListener = null
        }

        // Only the exact same nodes still inside this layer are restored.
        records.forEach(function (rec) {
          var node = rec.node
          if (node === rootEl || rootEl.contains(node)) {
            restoreOverflow(rec)
            restoreOffsetsClipped(rec)
          }
        })
        records.clear()
      },

      /* Layer is being removed. `restore` also hands inline overflow
         back when the layer stays in the document (plain close). */
      dispose: function (restore) {
        if (observer) {
          try { observer.disconnect() } catch (err) { /* ignore */ }
          observer = null
        }
        if (scrollListener) {
          rootEl.removeEventListener('scroll', scrollListener, true)
          scrollListener = null
        }
        if (wheelListener) {
          rootEl.removeEventListener('wheel', wheelListener, { capture: true })
          rootEl.removeEventListener('touchmove', wheelListener, { capture: true })
          wheelListener = null
        }
        if (restore) {
          records.forEach(function (rec) {
            if (document.contains(rec.node)) restoreOverflow(rec)
          })
        }
        records.clear()
        frozen = false
      },

      contentChanged: function () {
        if (frozen) scheduleReconcile()
      }
    }

    return controller
  }

  /* One stack registry per evaluated document closure. Stack instances
     are ordered by the moment their open() succeeded. */
  function createStackRegistry () {
    var layers = []
    var entry = null
    var bodyLock = null
    var guardInstalled = false

    function top () {
      return layers.length ? layers[layers.length - 1] : null
    }

    function syncPresentation () {
      for (var i = 0; i < layers.length; i++) {
        var layer = layers[i]
        if (!layer.modal) continue
        layer.modal.style.zIndex = String(STACK_Z_BASE + i + 1)
        if (layer === top()) {
          layer.modal.classList.add('tingle-modal--stack-top')
          layer.modal.classList.remove('tingle-modal--stack-paused')
        } else {
          layer.modal.classList.remove('tingle-modal--stack-top')
          layer.modal.classList.add('tingle-modal--stack-paused')
        }
      }
    }

    function installFocusGuard () {
      if (guardInstalled || typeof document.addEventListener !== 'function') return
      guardInstalled = true
      // `focus` does not bubble, but a capture listener on document still
      // observes every focus move inside this document.
      document.addEventListener('focus', onDocumentFocusCapture, true)
    }

    function onDocumentFocusCapture (event) {
      var currentTop = top()
      if (!currentTop || !currentTop.modal) return
      var target = event.target

      if (target && currentTop.modal.contains(target)) {
        // Remember where the top layer's focus actually landed (including
        // direct script / click focus on one of its controls).
        if (isUsableControl(target) || target === currentTop.modal) {
          currentTop._stackFocusEl = target
        }
        return
      }

      // Focus was moved to the background page or a paused layer: pull
      // it back to the top layer's last target.
      var fallback = currentTop._stackFocusEl
      if (!fallback || !currentTop.modal.contains(fallback) || !isUsableControl(fallback)) {
        var candidates = getFocusables(currentTop.modal)
        fallback = candidates.length ? candidates[0] : currentTop.modal
      }
      focusInLayer(currentTop, fallback)
    }

    function captureBodyLock () {
      var body = document.body
      bodyLock = {
        scrollY: readPageScrollY(),
        top: body.style.getPropertyValue('top'),
        topPriority: body.style.getPropertyPriority('top'),
        overflow: body.style.getPropertyValue('overflow'),
        overflowPriority: body.style.getPropertyPriority('overflow'),
        position: body.style.getPropertyValue('position'),
        positionPriority: body.style.getPropertyPriority('position')
      }
      body.classList.add('tingle-enabled')
      body.style.setProperty('position', 'fixed')
      body.style.setProperty('top', '-' + bodyLock.scrollY + 'px')
      body.style.setProperty('overflow', 'hidden')
    }

    function releaseBodyLock () {
      var body = document.body
      var snapshot = bodyLock
      bodyLock = null
      body.classList.remove('tingle-enabled')
      if (snapshot) {
        restoreInlineDeclaration(body.style, 'top', snapshot.top, snapshot.topPriority)
        restoreInlineDeclaration(body.style, 'overflow', snapshot.overflow, snapshot.overflowPriority)
        restoreInlineDeclaration(body.style, 'position', snapshot.position, snapshot.positionPriority)
        if (typeof window.scrollTo === 'function') {
          window.scrollTo({ top: snapshot.scrollY, behavior: 'instant' })
        }
      }
    }

    function restoreEntryFocus () {
      var savedEntry = entry
      entry = null
      if (savedEntry && savedEntry.el && document.contains(savedEntry.el) && isUsableControl(savedEntry.el)) {
        try {
          savedEntry.el.focus({ preventScroll: true })
        } catch (err) {
          try { savedEntry.el.focus() } catch (err2) { /* ignore */ }
        }
        return
      }
      // Entry disappeared or became unusable: land on body.
      try {
        document.body.focus({ preventScroll: true })
      } catch (err) {
        try { document.body.focus() } catch (err2) { /* ignore */ }
      }
    }

    function pauseLayer (layer) {
      if (!layer._scrollCtrl) layer._scrollCtrl = createScrollController(layer)
      layer._scrollCtrl.freeze()
    }

    function resumeLayer (layer) {
      if (layer._scrollCtrl) layer._scrollCtrl.resume()
    }

    function focusInitial (layer) {
      var candidates = getFocusables(layer.modal)
      focusInLayer(layer, candidates.length ? candidates[0] : layer.modal)
    }

    function restoreFocusToLayer (layer) {
      var saved = layer._stackSavedFocus
      var target = null
      if (saved && layer.modal.contains(saved)) {
        if (saved === layer.modal || isUsableControl(saved)) target = saved
      }
      if (!target) {
        var candidates = getFocusables(layer.modal)
        target = candidates.length ? candidates[0] : layer.modal
      }
      layer._stackSavedFocus = null
      focusInLayer(layer, target)
    }

    function hideLayer (layer) {
      layer.modal.classList.remove('tingle-modal--visible')
      layer.modal.style.display = 'none'
      if (typeof layer.opts.onClose === 'function') {
        layer.opts.onClose.call(layer)
      }
    }

    var registry = {
      top: top,
      getLayers: function () { return layers.slice() },

      /* Called from Modal.open before the new layer is shown. */
      beforeOpenLayer: function (layer) {
        installFocusGuard()
        if (layers.length === 0) {
          var active = document.activeElement
          var entryEl = (active && active.nodeType === 1 &&
            active !== document.body && active !== document.documentElement) ? active : null
          entry = { el: entryEl }
          captureBodyLock()
        } else {
          var previous = top()
          if (previous && previous !== layer) {
            var currentActive = document.activeElement
            previous._stackSavedFocus =
              (currentActive && previous.modal.contains(currentActive)) ? currentActive : null
          }
        }
      },

      /* Called from Modal.open after the visible class / onOpen. */
      afterOpenLayer: function (layer) {
        if (layers.indexOf(layer) === -1) layers.push(layer)
        syncPresentation()

        for (var i = 0; i < layers.length; i++) {
          var other = layers[i]
          if (other === layer) continue
          pauseLayer(other)
        }

        focusInitial(layer)
      },

      /* Called from Modal.close once beforeClose has passed (or force). */
      closeLayer: function (layer) {
        var index = layers.indexOf(layer)
        var closingWasTop = index === layers.length - 1

        if (index !== -1) layers.splice(index, 1)

        hideLayer(layer)

        if (layer._scrollCtrl) {
          // A closing top layer was never frozen; a removed non-top layer
          // is handed its inline overflow back before it hides / is removed.
          layer._scrollCtrl.dispose(!closingWasTop)
        }

        if (layers.length === 0) {
          syncPresentation()
          releaseBodyLock()
          restoreEntryFocus()
        } else if (closingWasTop) {
          var next = top()
          resumeLayer(next)
          syncPresentation()
          restoreFocusToLayer(next)
        } else {
          // Removing a non-top layer: current focus and the page lock are
          // untouched; the remaining stack presentation is still consistent.
          syncPresentation()
        }
      },

      onDocumentKeydown: function (layer, event) {
        if (top() !== layer || !layer.modal || !layer.isOpen()) return

        var key = event.key
        var isEscape = key === 'Escape' || key === 'Esc' ||
          event.which === 27 || event.keyCode === 27
        if (isEscape) {
          if (layer.opts.closeMethods.indexOf('escape') !== -1) {
            if (typeof event.preventDefault === 'function') event.preventDefault()
            layer.close()
          }
          return
        }

        var isTab = key === 'Tab' || event.keyCode === 9 || event.which === 9
        if (isTab) {
          if (typeof event.preventDefault === 'function') event.preventDefault()
          cycleFocus(layer, !!event.shiftKey)
        }
      },

      /* Close button / overlay entry points use this so only the top
         layer can react to pointer interaction. */
      canReceivePointer: function (layer) {
        return top() === layer
      }
    }

    function cycleFocus (layer, backward) {
      var candidates = getFocusables(layer.modal)
      var active = document.activeElement
      var currentIndex = -1

      if (active && layer.modal.contains(active)) {
        for (var i = 0; i < candidates.length; i++) {
          if (candidates[i] === active) {
            currentIndex = i
            break
          }
        }
      }

      if (candidates.length === 0) {
        focusInLayer(layer, layer.modal)
        return
      }

      var next
      if (currentIndex === -1) {
        next = backward ? candidates[candidates.length - 1] : candidates[0]
      } else {
        var count = candidates.length
        next = candidates[(currentIndex + (backward ? -1 : 1) + count) % count]
      }
      focusInLayer(layer, next)
    }

    return registry
  }

  var stackRegistry = createStackRegistry()

  function Modal (options) {
    var defaults = {
      onClose: null,
      onOpen: null,
      beforeOpen: null,
      beforeClose: null,
      stickyFooter: false,
      footer: false,
      cssClass: [],
      closeLabel: 'Close',
      closeMethods: ['overlay', 'button', 'escape'],
      stack: false
    }

    // extends config
    this.opts = extend({}, defaults, options)

    // init modal
    this.init()
  }

  Modal.prototype.init = function () {
    if (this.modal) {
      return
    }

    _build.call(this)
    _bindEvents.call(this)

    // insert modal in dom
    document.body.appendChild(this.modal, document.body.firstChild)

    this._scrollCtrl = createScrollController(this)

    if (this.opts.stack) {
      this.modal.classList.add('tingle-modal--stack')
    }

    if (this.opts.footer) {
      this.addFooter()
    }

    return this
  }

  Modal.prototype._busy = function (state) {
    isBusy = state
  }

  Modal.prototype._isBusy = function () {
    return isBusy
  }

  Modal.prototype.destroy = function () {
    if (this.modal === null) {
      return
    }

    // destroy is forceful: beforeClose cannot veto it
    if (this.isOpen()) {
      this.close(true)
    }

    // unbind all events
    _unbindEvents.call(this)

    if (this._scrollCtrl) {
      this._scrollCtrl.dispose(true)
      this._scrollCtrl = null
    }

    // remove modal from dom
    if (this.modal.parentNode) {
      this.modal.parentNode.removeChild(this.modal)
    }

    this.modal = null
  }

  Modal.prototype.isOpen = function () {
    return !!this.modal && this.modal.classList.contains('tingle-modal--visible')
  }

  Modal.prototype.open = function () {
    if (this._isBusy()) return
    this._busy(true)

    var self = this

    // before open callback
    if (typeof self.opts.beforeOpen === 'function') {
      self.opts.beforeOpen()
    }

    // An already-open stack layer keeps its position and snapshots:
    // repeated open() never raises it in the stack.
    if (self.opts.stack && self.isOpen()) {
      self._busy(false)
      return self
    }

    if (this.modal.style.removeProperty) {
      this.modal.style.removeProperty('display')
    } else {
      this.modal.style.removeAttribute('display')
    }

    // prevent text selection when opening multiple times
    document.getSelection().removeAllRanges()

    if (self.opts.stack) {
      // Captures entry focus / page lock on first entry and remembers
      // the current top layer's focus before covering it.
      stackRegistry.beforeOpenLayer(self)
    } else {
      // prevent double scroll (legacy single-modal behaviour)
      this._scrollPosition = window.pageYOffset
      document.body.classList.add('tingle-enabled')
      document.body.style.top = -this._scrollPosition + 'px'
    }

    // sticky footer
    this.setStickyFooter(this.opts.stickyFooter)

    // show modal
    this.modal.classList.add('tingle-modal--visible')

    // onOpen callback
    if (typeof self.opts.onOpen === 'function') {
      self.opts.onOpen.call(self)
    }

    self._busy(false)

    // check if modal is bigger than screen height
    this.checkOverflow()

    if (self.opts.stack) {
      stackRegistry.afterOpenLayer(self)
    }

    return this
  }

  Modal.prototype.close = function (force) {
    if (this._isBusy()) return
    this._busy(true)
    force = force || false

    try {
      //  before close (a synchronous falsy result vetoes the whole close;
      //  stack order, focus and every scroll snapshot stay untouched)
      if (!force && typeof this.opts.beforeClose === 'function') {
        var close = this.opts.beforeClose.call(this)
        if (!close) {
          return
        }
      }

      if (this.opts.stack) {
        stackRegistry.closeLayer(this)
      } else {
        _closeLegacy.call(this)
      }
    } finally {
      // release modal
      this._busy(false)
    }
  }

  Modal.prototype.setContent = function (content) {
    // check type of content : String or Node
    if (typeof content === 'string') {
      this.modalBoxContent.innerHTML = content
    } else {
      this.modalBoxContent.innerHTML = ''
      this.modalBoxContent.appendChild(content)
    }

    // A replacement can add/remove/move marked scroll regions; the
    // freeze controller reconciles immediately (and via MutationObserver).
    if (this._scrollCtrl) {
      this._scrollCtrl.contentChanged()
    }

    if (this.isOpen()) {
      // check if modal is bigger than screen height
      this.checkOverflow()
    }

    return this
  }

  Modal.prototype.getContent = function () {
    return this.modalBoxContent
  }

  Modal.prototype.addFooter = function () {
    // add footer to modal
    _buildFooter.call(this)

    return this
  }

  Modal.prototype.setFooterContent = function (content) {
    // set footer content
    this.modalBoxFooter.innerHTML = content

    return this
  }

  Modal.prototype.getFooterContent = function () {
    return this.modalBoxFooter
  }

  Modal.prototype.setStickyFooter = function (isSticky) {
    // if the modal is smaller than the viewport height, we don't need sticky
    if (!this.isOverflow()) {
      isSticky = false
    }

    if (isSticky) {
      if (this.modalBox.contains(this.modalBoxFooter)) {
        this.modalBox.removeChild(this.modalBoxFooter)
        this.modal.appendChild(this.modalBoxFooter)
        this.modalBoxFooter.classList.add('tingle-modal-box__footer--sticky')
        _recalculateFooterPosition.call(this)
      }
      this.modalBoxContent.style['padding-bottom'] = this.modalBoxFooter.clientHeight + 20 + 'px'
    } else if (this.modalBoxFooter) {
      if (!this.modalBox.contains(this.modalBoxFooter)) {
        this.modal.removeChild(this.modalBoxFooter)
        this.modalBox.appendChild(this.modalBoxFooter)
        this.modalBoxFooter.style.width = 'auto'
        this.modalBoxFooter.style.left = ''
        this.modalBoxContent.style['padding-bottom'] = ''
        this.modalBoxFooter.classList.remove('tingle-modal-box__footer--sticky')
      }
    }

    return this
  }

  Modal.prototype.addFooterBtn = function (label, cssClass, callback) {
    var btn = document.createElement('button')

    // set label
    btn.innerHTML = label

    // bind callback
    btn.addEventListener('click', callback)

    if (typeof cssClass === 'string' && cssClass.length) {
      // add classes to btn
      cssClass.split(' ').forEach(function (item) {
        btn.classList.add(item)
      })
    }

    this.modalBoxFooter.appendChild(btn)

    return btn
  }

  Modal.prototype.resize = function () {
    // eslint-disable-next-line no-console
    console.warn('Resize is deprecated and will be removed in version 1.0')
  }

  Modal.prototype.isOverflow = function () {
    var viewportHeight = window.innerHeight
    var modalHeight = this.modalBox.clientHeight

    return modalHeight >= viewportHeight
  }

  Modal.prototype.checkOverflow = function () {
    // only if the modal is currently shown
    if (this.modal.classList.contains('tingle-modal--visible')) {
      if (this.isOverflow()) {
        this.modal.classList.add('tingle-modal--overflow')
      } else {
        this.modal.classList.remove('tingle-modal--overflow')
      }

      if (!this.isOverflow() && this.opts.stickyFooter) {
        this.setStickyFooter(false)
      } else if (this.isOverflow() && this.opts.stickyFooter) {
        _recalculateFooterPosition.call(this)
        this.setStickyFooter(true)
      }
    }
  }

  /* ----------------------------------------------------------- */
  /* == private methods */
  /* ----------------------------------------------------------- */

  function closeIcon () {
    return '<svg viewBox="0 0 10 10" xmlns="http://www.w3.org/2000/svg"><path d="M.3 9.7c.2.2.4.3.7.3.3 0 .5-.1.7-.3L5 6.4l3.3 3.3c.2.2.5.3.7.3.2 0 .5-.1.7-.3.4-.4.4-1 0-1.4L6.4 5l3.3-3.3c.4-.4.4-1 0-1.4-.4-.4-1-.4-1.4 0L5 3.6 1.7.3C1.3-.1.7-.1.3.3c-.4.4-.4 1 0 1.4L3.6 5 .3 8.3c-.4.4-.4 1 0 1.4z" fill="#000" fill-rule="nonzero"/></svg>'
  }

  function _recalculateFooterPosition () {
    if (!this.modalBoxFooter) {
      return
    }
    this.modalBoxFooter.style.width = this.modalBox.clientWidth + 'px'
    this.modalBoxFooter.style.left = this.modalBox.offsetLeft + 'px'
  }

  function _build () {
    // wrapper
    this.modal = document.createElement('div')
    this.modal.classList.add('tingle-modal')

    // the window root is the focus landing point when a layer has no
    // usable controls (and is itself a scroll area)
    this.modal.setAttribute('tabindex', '-1')

    // remove cusor if no overlay close method
    if (this.opts.closeMethods.length === 0 || this.opts.closeMethods.indexOf('overlay') === -1) {
      this.modal.classList.add('tingle-modal--noOverlayClose')
    }

    this.modal.style.display = 'none'

    // custom class
    this.opts.cssClass.forEach(function (item) {
      if (typeof item === 'string') {
        this.modal.classList.add(item)
      }
    }, this)

    // close btn
    if (this.opts.closeMethods.indexOf('button') !== -1) {
      this.modalCloseBtn = document.createElement('button')
      this.modalCloseBtn.type = 'button'
      this.modalCloseBtn.classList.add('tingle-modal__close')

      this.modalCloseBtnIcon = document.createElement('span')
      this.modalCloseBtnIcon.classList.add('tingle-modal__closeIcon')
      this.modalCloseBtnIcon.innerHTML = closeIcon()

      this.modalCloseBtnLabel = document.createElement('span')
      this.modalCloseBtnLabel.classList.add('tingle-modal__closeLabel')
      this.modalCloseBtnLabel.innerHTML = this.opts.closeLabel

      this.modalCloseBtn.appendChild(this.modalCloseBtnIcon)
      this.modalCloseBtn.appendChild(this.modalCloseBtnLabel)
    }

    // modal
    this.modalBox = document.createElement('div')
    this.modalBox.classList.add('tingle-modal-box')

    // modal box content
    this.modalBoxContent = document.createElement('div')
    this.modalBoxContent.classList.add('tingle-modal-box__content')

    this.modalBox.appendChild(this.modalBoxContent)

    if (this.opts.closeMethods.indexOf('button') !== -1) {
      this.modal.appendChild(this.modalCloseBtn)
    }

    this.modal.appendChild(this.modalBox)
  }

  function _buildFooter () {
    this.modalBoxFooter = document.createElement('div')
    this.modalBoxFooter.classList.add('tingle-modal-box__footer')
    this.modalBox.appendChild(this.modalBoxFooter)
  }

  function _bindEvents () {
    this._events = {
      clickCloseBtn: _handleCloseButton.bind(this),
      clickOverlay: _handleClickOutside.bind(this),
      resize: this.checkOverflow.bind(this),
      keyboardNav: _handleKeyboardNav.bind(this)
    }

    if (this.opts.closeMethods.indexOf('button') !== -1) {
      this.modalCloseBtn.addEventListener('click', this._events.clickCloseBtn)
    }

    this.modal.addEventListener('mousedown', this._events.clickOverlay)
    window.addEventListener('resize', this._events.resize)
    document.addEventListener('keydown', this._events.keyboardNav)
  }

  function _handleCloseButton () {
    // In a stack only the top layer owns its close button.
    if (this.opts.stack && !stackRegistry.canReceivePointer(this)) return
    this.close()
  }

  function _handleKeyboardNav (event) {
    // stack layers delegate to the registry: the top layer alone reacts
    // to Escape and owns the Tab cycle for its own controls.
    if (this.opts.stack) {
      stackRegistry.onDocumentKeydown(this, event)
      return
    }

    // escape key
    if (this.opts.closeMethods.indexOf('escape') !== -1 && event.which === 27 && this.isOpen()) {
      this.close()
    }
  }

  function _handleClickOutside (event) {
    // In a stack only the top layer owns overlay clicks.
    if (this.opts.stack && !stackRegistry.canReceivePointer(this)) return

    // on macOS, click on scrollbar (hidden mode) will trigger close event so we need to bypass this behavior by detecting scrollbar mode
    var scrollbarWidth = this.modal.offsetWidth - this.modal.clientWidth
    var clickedOnScrollbar = event.clientX >= this.modal.offsetWidth - 15 // 15px is macOS scrollbar default width
    var isScrollable = this.modal.scrollHeight !== this.modal.offsetHeight
    if (navigator.platform === 'MacIntel' && scrollbarWidth === 0 && clickedOnScrollbar && isScrollable) {
      return
    }

    // if click is outside the modal
    if (this.opts.closeMethods.indexOf('overlay') !== -1 && !_findAncestor(event.target, 'tingle-modal') &&
        event.clientX < this.modal.clientWidth) {
      this.close()
    }
  }

  function _findAncestor (el, cls) {
    while ((el = el.parentElement) && !el.classList.contains(cls));
    return el
  }

  function _unbindEvents () {
    if (this.opts.closeMethods.indexOf('button') !== -1 && this.modalCloseBtn) {
      this.modalCloseBtn.removeEventListener('click', this._events.clickCloseBtn)
    }
    if (this.modal) {
      this.modal.removeEventListener('mousedown', this._events.clickOverlay)
    }
    window.removeEventListener('resize', this._events.resize)
    document.removeEventListener('keydown', this._events.keyboardNav)
  }

  /* Legacy single-modal close sequence, kept byte-for-byte in spirit so
     ordinary (non-stack) instances keep their original behaviour. */
  function _closeLegacy () {
    document.body.classList.remove('tingle-enabled')
    document.body.style.top = null
    window.scrollTo({
      top: this._scrollPosition,
      behavior: 'instant'
    })

    this.modal.classList.remove('tingle-modal--visible')

    // using similar setup as onOpen
    var self = this

    self.modal.style.display = 'none'

    // onClose callback
    if (typeof self.opts.onClose === 'function') {
      self.opts.onClose.call(self)
    }
  }

  /* ----------------------------------------------------------- */
  /* == helpers */
  /* ----------------------------------------------------------- */

  function extend () {
    for (var i = 1; i < arguments.length; i++) {
      for (var key in arguments[i]) {
        if (arguments[i].hasOwnProperty(key)) {
          arguments[0][key] = arguments[i][key]
        }
      }
    }
    return arguments[0]
  }

  /* ----------------------------------------------------------- */
  /* == return */
  /* ----------------------------------------------------------- */

  return {
    modal: Modal,
    stack: {
      top: function () { return stackRegistry.top() },
      getLayers: function () { return stackRegistry.getLayers() }
    }
  }
}))
