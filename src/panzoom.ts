/**
 * Panzoom for panning and zooming elements using CSS transforms
 * https://github.com/timmywil/panzoom
 *
 * Copyright Timmy Willison and other contributors
 * Released under the MIT license
 * https://github.com/timmywil/panzoom/blob/main/MIT-License.txt
 *
 */
import './polyfills.js'

import { getDimensions, setStyle, setTransform, setTransition } from './css.js'
import { destroyPointer, eventNames, onPointer } from './events.js'
import { addPointer, getDistance, getMiddle, removePointer } from './pointers.js'
import type {
  PanOptions,
  PanzoomEvent,
  PanzoomEventDetail,
  PanzoomGlobalOptions,
  PanzoomObject,
  PanzoomOptions,
  Region,
  RegionPadding,
  RegionPaddingInput,
  ZoomOptions,
  ZoomToRegionClipReason,
  ZoomToRegionOptions,
  ZoomToRegionResult
} from './types.js'

import isAttached from './isAttached.js'
import isExcluded from './isExcluded.js'
import isSVGElement from './isSVGElement.js'
import shallowClone from './shallowClone.js'

const defaultOptions: PanzoomGlobalOptions = {
  animate: false,
  canvas: false,
  cursor: 'move',
  disablePan: false,
  disableZoom: false,
  disableXAxis: false,
  disableYAxis: false,
  duration: 200,
  easing: 'ease-in-out',
  exclude: [],
  excludeClass: 'panzoom-exclude',
  handleStartEvent: (e: Event) => {
    e.preventDefault()
    e.stopPropagation()
  },
  maxScale: 4,
  minScale: 0.125,
  overflow: 'hidden',
  panOnlyWhenZoomed: false,
  pinchAndPan: false,
  relative: false,
  setTransform,
  startX: 0,
  startY: 0,
  startScale: 1,
  step: 0.3,
  touchAction: 'none'
}

const REGION_EPSILON = 1e-6

interface RegionViewport {
  left: number
  top: number
  width: number
  height: number
}

interface RegionMeasurement {
  /** The part of the parent the user actually sees, in client coordinates */
  viewport: RegionViewport
  /** Client position of the content's own (0, 0) when x and y are 0 */
  contentLeft: number
  contentTop: number
  /** Client pixels per content unit at scale 1, including ancestor CSS scale */
  unitX: number
  unitY: number
  /** The element's own size in content units */
  width: number
  height: number
  /** Transform origin in content units */
  origin: { x: number; y: number }
  /** Changes whenever the container the user sees changes size or insets */
  signature: string
}

interface RegionSolve {
  x: number
  y: number
  scale: number
  visibleRegion: Region
  clipped: boolean
  clipReasons: ZoomToRegionClipReason[]
  reason?: ZoomToRegionClipReason
}

interface RegionAnimation {
  token: number
  region: Region
  options: ZoomToRegionOptions
  result: ZoomToRegionResult
  startX: number
  startY: number
  startScale: number
  targetX: number
  targetY: number
  targetScale: number
  /** requestAnimationFrame timestamp when this segment started */
  startedAt: number | null
  segmentDuration: number
  signature: string
  measurement: RegionMeasurement
}

function parseRegionPadding(padding?: RegionPaddingInput): RegionPadding {
  const sides = { top: 0, right: 0, bottom: 0, left: 0 }
  if (padding == null) {
    return sides
  }
  if (typeof padding === 'number') {
    sides.top = sides.right = sides.bottom = sides.left = padding
  } else if (typeof padding === 'string') {
    const value = parseFloat(padding) || 0
    sides.top = sides.right = sides.bottom = sides.left = value
  } else if (Array.isArray(padding)) {
    if (padding.length === 2) {
      sides.top = sides.bottom = padding[0]
      sides.right = sides.left = padding[1]
    } else if (padding.length === 4) {
      sides.top = padding[0]
      sides.right = padding[1]
      sides.bottom = padding[2]
      sides.left = padding[3]
    }
  } else if (typeof padding === 'object') {
    sides.top = typeof padding.top === 'number' ? padding.top : 0
    sides.right = typeof padding.right === 'number' ? padding.right : 0
    sides.bottom = typeof padding.bottom === 'number' ? padding.bottom : 0
    sides.left = typeof padding.left === 'number' ? padding.left : 0
  }
  // Padding is space the user asked to leave free.
  // Negative values make no sense and would invert the framing.
  sides.top = Math.max(0, sides.top)
  sides.right = Math.max(0, sides.right)
  sides.bottom = Math.max(0, sides.bottom)
  sides.left = Math.max(0, sides.left)
  return sides
}

function validateRegion(region: Region) {
  if (!region || typeof region !== 'object') {
    throw new TypeError('zoomToRegion requires a region object with x, y, width, and height')
  }
  const values = [region.x, region.y, region.width, region.height]
  if (values.some((value) => typeof value !== 'number' || !isFinite(value))) {
    throw new TypeError('zoomToRegion requires finite numbers for x, y, width, and height')
  }
  if (region.width < 0 || region.height < 0) {
    throw new RangeError('zoomToRegion requires a non-negative width and height')
  }
  if (region.width === 0 || region.height === 0) {
    throw new RangeError('zoomToRegion requires a region with a non-zero area')
  }
}

function getRegionPadding(options: ZoomToRegionOptions) {
  return parseRegionPadding(options.padding ?? options.inset ?? options.margin)
}

function Panzoom(elem: HTMLElement | SVGElement, options?: PanzoomGlobalOptions): PanzoomObject {
  if (!elem) {
    throw new Error('Panzoom requires an element as an argument')
  }
  if (elem.nodeType !== 1) {
    throw new Error('Panzoom requires an element with a nodeType of 1')
  }
  if (!isAttached(elem)) {
    throw new Error('Panzoom should be called on elements that have been attached to the DOM')
  }

  options = { ...defaultOptions, ...options }

  const isSVG = isSVGElement(elem)

  const parent = elem.parentNode as HTMLElement | SVGElement

  // Set parent styles
  parent.style.overflow = options.overflow
  parent.style.userSelect = 'none'
  // This is important for mobile to
  // prevent scrolling while panning
  parent.style.touchAction = options.touchAction
  // Set the cursor style on the parent if we're in canvas mode
  ;(options.canvas ? parent : elem).style.cursor = options.cursor

  // Set element styles
  elem.style.userSelect = 'none'
  elem.style.touchAction = options.touchAction
  // The default for HTML is '50% 50%'
  // The default for SVG is '0 0'
  // SVG can't be changed in IE
  setStyle(
    elem,
    'transformOrigin',
    typeof options.origin === 'string' ? options.origin : isSVG ? '0 0' : '50% 50%'
  )

  function resetStyle() {
    parent.style.overflow = ''
    parent.style.userSelect = ''
    parent.style.touchAction = ''
    parent.style.cursor = ''
    elem.style.cursor = ''
    elem.style.userSelect = ''
    elem.style.touchAction = ''
    setStyle(elem, 'transformOrigin', '')
  }

  function setOptions(opts: PanzoomGlobalOptions = {}) {
    for (const key in opts) {
      if (opts.hasOwnProperty(key)) {
        options[key] = opts[key]
      }
    }
    // Handle option side-effects
    if (opts.hasOwnProperty('cursor') || opts.hasOwnProperty('canvas')) {
      parent.style.cursor = elem.style.cursor = ''
      ;(options.canvas ? parent : elem).style.cursor = options.cursor
    }
    if (opts.hasOwnProperty('overflow')) {
      parent.style.overflow = opts.overflow
    }
    if (opts.hasOwnProperty('touchAction')) {
      parent.style.touchAction = opts.touchAction
      elem.style.touchAction = opts.touchAction
    }
  }

  let x = 0
  let y = 0
  let scale = 1
  let isPanning = false
  let regionAnimation: RegionAnimation | null = null
  zoom(options.startScale, { animate: false, force: true })
  // Wait for scale to update
  // for accurate dimensions
  // to constrain initial values
  setTimeout(() => {
    pan(options.startX, options.startY, { animate: false, force: true })
  })

  function trigger(eventName: PanzoomEvent, detail: PanzoomEventDetail, opts: PanzoomOptions) {
    if (opts.silent) {
      return
    }
    const event = new CustomEvent(eventName, { detail })
    elem.dispatchEvent(event)
  }

  function setTransformWithEvent(
    eventName: PanzoomEvent,
    opts: PanzoomOptions,
    originalEvent?: PanzoomEventDetail['originalEvent']
  ) {
    const value = { x, y, scale, isSVG, originalEvent }
    requestAnimationFrame(() => {
      if (typeof opts.animate === 'boolean') {
        if (opts.animate) {
          setTransition(elem, opts)
        } else {
          setStyle(elem, 'transition', 'none')
        }
      }
      opts.setTransform(elem, value, opts)
      trigger(eventName, value, opts)
      trigger('panzoomchange', value, opts)
    })
    return value
  }

  function constrainXY(
    toX: number | string,
    toY: number | string,
    toScale: number,
    panOptions?: PanOptions
  ) {
    const opts = { ...options, ...panOptions }
    const result = { x, y, opts }
    if (
      !panOptions?.force &&
      (opts.disablePan || (opts.panOnlyWhenZoomed && scale === opts.startScale))
    ) {
      return result
    }
    toX = parseFloat(toX as string)
    toY = parseFloat(toY as string)

    if (!opts.disableXAxis) {
      result.x = (opts.relative ? x : 0) + toX
    }

    if (!opts.disableYAxis) {
      result.y = (opts.relative ? y : 0) + toY
    }

    if (opts.contain) {
      const dims = getDimensions(elem)
      const realWidth = dims.elem.width / scale
      const realHeight = dims.elem.height / scale
      const scaledWidth = realWidth * toScale
      const scaledHeight = realHeight * toScale
      const diffHorizontal = (scaledWidth - realWidth) / 2
      const diffVertical = (scaledHeight - realHeight) / 2

      if (opts.contain === 'inside') {
        const minX = (-dims.elem.margin.left - dims.parent.padding.left + diffHorizontal) / toScale
        const maxX =
          (dims.parent.width -
            scaledWidth -
            dims.parent.padding.left -
            dims.elem.margin.left -
            dims.parent.border.left -
            dims.parent.border.right +
            diffHorizontal) /
          toScale
        result.x = Math.max(Math.min(result.x, maxX), minX)
        const minY = (-dims.elem.margin.top - dims.parent.padding.top + diffVertical) / toScale
        const maxY =
          (dims.parent.height -
            scaledHeight -
            dims.parent.padding.top -
            dims.elem.margin.top -
            dims.parent.border.top -
            dims.parent.border.bottom +
            diffVertical) /
          toScale
        result.y = Math.max(Math.min(result.y, maxY), minY)
      } else if (opts.contain === 'outside') {
        const minX =
          (-(scaledWidth - dims.parent.width) -
            dims.parent.padding.left -
            dims.parent.border.left -
            dims.parent.border.right +
            diffHorizontal) /
          toScale
        const maxX = (diffHorizontal - dims.parent.padding.left) / toScale
        result.x = Math.max(Math.min(result.x, maxX), minX)
        const minY =
          (-(scaledHeight - dims.parent.height) -
            dims.parent.padding.top -
            dims.parent.border.top -
            dims.parent.border.bottom +
            diffVertical) /
          toScale
        const maxY = (diffVertical - dims.parent.padding.top) / toScale
        result.y = Math.max(Math.min(result.y, maxY), minY)
      }
    }

    if (opts.roundPixels) {
      result.x = Math.round(result.x)
      result.y = Math.round(result.y)
    }

    return result
  }

  function constrainScale(toScale: number, zoomOptions?: ZoomOptions) {
    const opts = { ...options, ...zoomOptions }
    const result = { scale, opts }
    if (!zoomOptions?.force && opts.disableZoom) {
      return result
    }

    let minScale = options.minScale
    let maxScale = options.maxScale

    if (opts.contain) {
      const dims = getDimensions(elem)
      const elemWidth = dims.elem.width / scale
      const elemHeight = dims.elem.height / scale
      if (elemWidth > 1 && elemHeight > 1) {
        const parentWidth = dims.parent.width - dims.parent.border.left - dims.parent.border.right
        const parentHeight = dims.parent.height - dims.parent.border.top - dims.parent.border.bottom
        const elemScaledWidth = parentWidth / elemWidth
        const elemScaledHeight = parentHeight / elemHeight
        if (options.contain === 'inside') {
          maxScale = Math.min(maxScale, elemScaledWidth, elemScaledHeight)
        } else if (options.contain === 'outside') {
          minScale = Math.max(minScale, elemScaledWidth, elemScaledHeight)
        }
      }
    }

    result.scale = Math.min(Math.max(toScale, minScale), maxScale)
    return result
  }

  function getOriginLocal(width: number, height: number) {
    if (typeof options.origin === 'string') {
      const parts = options.origin.trim().split(/\s+/)
      const parse = (value: string, size: number) =>
        value && value.indexOf('%') > -1 ? (parseFloat(value) / 100) * size : parseFloat(value) || 0
      return { x: parse(parts[0], width), y: parse(parts[1] || parts[0], height) }
    }
    // Matches the defaults set in Panzoom(): 50% 50% for HTML, 0 0 for SVG
    return isSVG ? { x: 0, y: 0 } : { x: width / 2, y: height / 2 }
  }

  /**
   * The element's own size in its untransformed content units.
   */
  function getUnscaledElemSize(dims: ReturnType<typeof getDimensions>) {
    let width = 0
    let height = 0
    // offsetWidth/offsetHeight exist on HTMLElement only; SVG elements
    // fall back to getBBox() and then to the transformed rect.
    const html = elem as HTMLElement
    if (typeof html.offsetWidth === 'number') {
      width = html.offsetWidth || parseFloat(dims.elem.style.width) || 0
    }
    if (typeof html.offsetHeight === 'number') {
      height = html.offsetHeight || parseFloat(dims.elem.style.height) || 0
    }
    if (isSVG && typeof (elem as any).getBBox === 'function') {
      try {
        const bbox = (elem as any).getBBox()
        if (!width) {
          width = bbox.width || 0
        }
        if (!height) {
          height = bbox.height || 0
        }
      } catch (_e) {
        // getBBox can throw on detached or empty SVG elements
      }
    }
    if (!width) {
      // Best effort: if the element is scaled, the rect is already scaled,
      // so this treats the ancestor scale as 1.
      width = dims.elem.width / scale || 0
    }
    if (!height) {
      height = dims.elem.height / scale || 0
    }
    return { width, height }
  }

  /**
   * Measures everything needed to relate content coordinates to what
   * the user actually sees, in client pixels:
   *
   * - the parent's visible area (its padding box)
   * - the client position of the content's own origin
   * - client pixels per content unit at scale 1, which includes
   *   ancestor CSS scaling
   */
  /**
   * The signature only covers the container the user sees. The element's
   * own transform changes every frame, so it must not be part of this
   * or every frame would look like a resize.
   */
  function getContainerSignature(measurement: RegionMeasurement) {
    const { viewport } = measurement
    return [viewport.left, viewport.top, viewport.width, viewport.height].join('|')
  }

  function measureRegionSpace(): RegionMeasurement {
    const dims = getDimensions(elem)
    const rectElem = elem.getBoundingClientRect()
    const rectParent = parent.getBoundingClientRect()
    const { width, height } = getUnscaledElemSize(dims)

    // Client pixels per layout pixel, which is 1 unless an ancestor
    // applies CSS scale. Prefer the parent's border box because its size
    // does not change as Panzoom animates the element's own transform
    // (the element rect would change every frame).
    const parentOffsetWidth = (parent as HTMLElement).offsetWidth
    const parentOffsetHeight = (parent as HTMLElement).offsetHeight
    const unitX =
      parentOffsetWidth > 0
        ? rectParent.width / parentOffsetWidth
        : width > 0 && scale > 0
          ? rectElem.width / (width * scale)
          : 1
    const unitY =
      parentOffsetHeight > 0
        ? rectParent.height / parentOffsetHeight
        : height > 0 && scale > 0
          ? rectElem.height / (height * scale)
          : 1

    const origin = getOriginLocal(width, height)

    // Where the content's own (0, 0) appears with x = 0 and y = 0.
    const contentLeft = rectElem.left - unitX * ((1 - scale) * origin.x + scale * x)
    const contentTop = rectElem.top - unitY * ((1 - scale) * origin.y + scale * y)

    // The border box comes from getBoundingClientRect(), which is in
    // client pixels, while computed border widths are layout pixels,
    // so they need the same ancestor-scale factor.
    const viewport = {
      left: rectParent.left + dims.parent.border.left * unitX,
      top: rectParent.top + dims.parent.border.top * unitY,
      width: Math.max(
        0,
        rectParent.width - (dims.parent.border.left + dims.parent.border.right) * unitX
      ),
      height: Math.max(
        0,
        rectParent.height - (dims.parent.border.top + dims.parent.border.bottom) * unitY
      )
    }

    return {
      viewport,
      contentLeft,
      contentTop,
      unitX,
      unitY,
      width,
      height,
      origin,
      // Only container geometry belongs here: if content position
      // were included, every animation frame would look like a resize.
      signature: [
        viewport.left,
        viewport.top,
        viewport.width,
        viewport.height,
        unitX,
        unitY,
        width,
        height,
        origin.x,
        origin.y
      ].join('|')
    }
  }

  function getRegionScaleLimits(measure: RegionMeasurement, regionOptions: ZoomToRegionOptions) {
    const opts = { ...options, ...regionOptions }
    let min = typeof opts.minScale === 'number' ? opts.minScale : defaultOptions.minScale
    let max = typeof opts.maxScale === 'number' ? opts.maxScale : defaultOptions.maxScale
    let containMin = false
    let containMax = false
    if (opts.contain) {
      const elemWidth = measure.unitX * measure.width
      const elemHeight = measure.unitY * measure.height
      if (elemWidth > 1 && elemHeight > 1) {
        const fitWidth = measure.viewport.width / elemWidth
        const fitHeight = measure.viewport.height / elemHeight
        if (opts.contain === 'inside') {
          if (fitWidth < max) {
            max = fitWidth
            containMax = true
          }
          if (fitHeight < max) {
            max = fitHeight
            containMax = true
          }
        } else if (opts.contain === 'outside') {
          if (fitWidth > min) {
            min = fitWidth
            containMin = true
          }
          if (fitHeight > min) {
            min = fitHeight
            containMin = true
          }
        }
      }
    }
    return { min, max, containMin, containMax }
  }

  function solveRegion(
    region: Region,
    regionOptions: ZoomToRegionOptions,
    measure: RegionMeasurement = measureRegionSpace()
  ): RegionSolve {
    const opts = { ...options, ...regionOptions }
    const padding = getRegionPadding(regionOptions)
    const force = !!regionOptions.force
    const { viewport, unitX, unitY, width, height, origin } = measure

    // Padding is free space as the user sees it, so it is measured
    // in client pixels and is not affected by ancestor CSS scale.
    const usableLeft = viewport.left + padding.left
    const usableTop = viewport.top + padding.top
    const usableWidth = Math.max(0, viewport.width - padding.left - padding.right)
    const usableHeight = Math.max(0, viewport.height - padding.top - padding.bottom)

    // The scale at which the region fills the usable area.
    let fitScale = Infinity
    if (region.width > 0 && unitX > 0) {
      fitScale = Math.min(fitScale, usableWidth > 0 ? usableWidth / (unitX * region.width) : 0)
    }
    if (region.height > 0 && unitY > 0) {
      fitScale = Math.min(fitScale, usableHeight > 0 ? usableHeight / (unitY * region.height) : 0)
    }
    if (!isFinite(fitScale)) {
      fitScale = typeof opts.maxScale === 'number' ? opts.maxScale : defaultOptions.maxScale
    }

    const limits = getRegionScaleLimits(measure, regionOptions)
    const zoomDisabled = !!opts.disableZoom && !force
    let lower = zoomDisabled ? scale : limits.min
    let upper = zoomDisabled ? scale : limits.max
    let targetScale = fitScale
    let scaleLimitedUp = false

    if (targetScale < lower) {
      targetScale = lower
      scaleLimitedUp = lower > fitScale + REGION_EPSILON
    } else if (targetScale > upper) {
      // Zooming out less than requested only makes the region smaller
      // on screen, so hitting the max alone does not clip it.
      targetScale = upper
    }
    if (targetScale <= 0) {
      targetScale = REGION_EPSILON
    }
    if (zoomDisabled && Math.abs(fitScale - scale) > REGION_EPSILON) {
      scaleLimitedUp = fitScale > scale
    }

    const regionScreenWidth = unitX * targetScale * region.width
    const regionScreenHeight = unitY * targetScale * region.height
    const desiredLeft = usableLeft + (usableWidth - regionScreenWidth) / 2
    const desiredTop = usableTop + (usableHeight - regionScreenHeight) / 2

    // Screen position of content coordinate c is:
    // contentLeft + unit * ((1 - scale) * origin + scale * (translate + c))
    const translateFor = (axis: 'x' | 'y', screenPos: number, contentCoord: number) => {
      const unit = axis === 'x' ? unitX : unitY
      const contentPos = axis === 'x' ? measure.contentLeft : measure.contentTop
      const originPos = axis === 'x' ? origin.x : origin.y
      return (
        (screenPos - contentPos - unit * (1 - targetScale) * originPos) / (unit * targetScale) -
        contentCoord
      )
    }

    let targetX = translateFor('x', desiredLeft, region.x)
    let targetY = translateFor('y', desiredTop, region.y)

    // Like focal-point zooming, framing may adjust the pan even when
    // `disablePan` is set: that option disables user panning, not the
    // pan work a zoom method has to do. The axis options still apply.
    let axisLimited = false
    if (opts.disableXAxis) {
      targetX = x
      axisLimited = true
    }
    if (opts.disableYAxis) {
      targetY = y
      axisLimited = true
    }

    // Containment applies to the element's visual box inside the
    // visible area, just like the `contain` option during zooming.
    let containLimited = false
    if (opts.contain) {
      const clampAxis = (axis: 'x' | 'y') => {
        const unit = axis === 'x' ? unitX : unitY
        const size = axis === 'x' ? width : height
        const originPos = axis === 'x' ? origin.x : origin.y
        const contentPos = axis === 'x' ? measure.contentLeft : measure.contentTop
        const translate = axis === 'x' ? targetX : targetY
        const viewStart = axis === 'x' ? viewport.left : viewport.top
        const viewSize = axis === 'x' ? viewport.width : viewport.height
        const elemSize = unit * size * targetScale
        const elemStart =
          contentPos + unit * ((1 - targetScale) * originPos + targetScale * translate)
        let min: number
        let max: number
        if (opts.contain === 'inside') {
          min = viewStart
          max = viewStart + viewSize - elemSize
        } else {
          min = viewStart + viewSize - elemSize
          max = viewStart
        }
        // Matches constrainXY(): clamp against both bounds without
        // correcting an inverted range.
        const nextStart = Math.max(Math.min(elemStart, max), min)
        if (Math.abs(nextStart - elemStart) > REGION_EPSILON) {
          containLimited = true
          const nextTranslate =
            (nextStart - contentPos - unit * (1 - targetScale) * originPos) / (unit * targetScale)
          if (axis === 'x') {
            targetX = nextTranslate
          } else {
            targetY = nextTranslate
          }
        }
      }
      clampAxis('x')
      clampAxis('y')
    }

    if (opts.roundPixels) {
      targetX = Math.round(targetX)
      targetY = Math.round(targetY)
    }

    // What the user actually sees with the final transform.
    const finalLeft =
      measure.contentLeft + unitX * ((1 - targetScale) * origin.x + targetScale * targetX)
    const finalTop =
      measure.contentTop + unitY * ((1 - targetScale) * origin.y + targetScale * targetY)
    const regionLeft = finalLeft + unitX * targetScale * region.x
    const regionTop = finalTop + unitY * targetScale * region.y
    const regionRight = regionLeft + regionScreenWidth
    const regionBottom = regionTop + regionScreenHeight

    const viewRight = viewport.left + viewport.width
    const viewBottom = viewport.top + viewport.height
    const intersectLeft = Math.max(regionLeft, viewport.left)
    const intersectTop = Math.max(regionTop, viewport.top)
    const intersectRight = Math.min(regionRight, viewRight)
    const intersectBottom = Math.min(regionBottom, viewBottom)

    const visibleWidth =
      unitX * targetScale > 0
        ? Math.max(0, intersectRight - intersectLeft) / (unitX * targetScale)
        : 0
    const visibleHeight =
      unitY * targetScale > 0
        ? Math.max(0, intersectBottom - intersectTop) / (unitY * targetScale)
        : 0

    const visibleRegion: Region = {
      x:
        region.x +
        (unitX * targetScale > 0 ? (intersectLeft - regionLeft) / (unitX * targetScale) : 0),
      y:
        region.y +
        (unitY * targetScale > 0 ? (intersectTop - regionTop) / (unitY * targetScale) : 0),
      width: Math.max(0, Math.min(region.width, visibleWidth)),
      height: Math.max(0, Math.min(region.height, visibleHeight))
    }

    const clipped =
      visibleRegion.width < region.width - REGION_EPSILON ||
      visibleRegion.height < region.height - REGION_EPSILON

    const clipReasons: ZoomToRegionClipReason[] = []
    if (clipped) {
      if (zoomDisabled) {
        clipReasons.push('disabled')
      }
      if (scaleLimitedUp) {
        clipReasons.push(limits.containMin ? 'contain' : 'minScale')
      }
      if (containLimited || (scaleLimitedUp && limits.containMin)) {
        clipReasons.push('contain')
      }
      if (axisLimited) {
        clipReasons.push('axis')
      }
      if (!clipReasons.length) {
        clipReasons.push('bounds')
      }
    }

    const uniqueReasons = clipReasons.filter((value, index) => clipReasons.indexOf(value) === index)

    return {
      x: targetX,
      y: targetY,
      scale: targetScale,
      visibleRegion,
      clipped,
      clipReasons: uniqueReasons,
      reason: uniqueReasons[0]
    }
  }

  function getRegionDetail(
    region: Region,
    result: Pick<ZoomToRegionResult, 'visibleRegion' | 'clipped' | 'clipReasons' | 'reason'>,
    values: { x: number; y: number; scale: number },
    originalEvent?: PanzoomEventDetail['originalEvent']
  ): PanzoomEventDetail {
    return {
      x: values.x,
      y: values.y,
      scale: values.scale,
      isSVG,
      originalEvent,
      region,
      visibleRegion: result.visibleRegion,
      clipped: result.clipped,
      clipReasons: result.clipReasons,
      reason: result.reason
    }
  }

  function pan(
    toX: number | string,
    toY: number | string,
    panOptions?: PanOptions,
    originalEvent?: PanzoomEventDetail['originalEvent'],
    internal?: boolean
  ) {
    if (!internal) {
      cancelRegionFraming(panOptions)
    }
    const result = constrainXY(toX, toY, scale, panOptions)

    // Only try to set if the result is somehow different
    if (x !== result.x || y !== result.y) {
      x = result.x
      y = result.y
      return setTransformWithEvent('panzoompan', result.opts, originalEvent)
    }
    return { x, y, scale, isSVG, originalEvent }
  }

  function zoom(
    toScale: number,
    zoomOptions?: ZoomOptions,
    originalEvent?: PanzoomEventDetail['originalEvent'],
    internal?: boolean
  ) {
    if (!internal) {
      cancelRegionFraming(zoomOptions)
    }
    const result = constrainScale(toScale, zoomOptions)
    const opts = result.opts
    if (!zoomOptions?.force && opts.disableZoom) {
      return
    }
    toScale = result.scale
    let toX = x
    let toY = y

    if (opts.focal) {
      // The difference between the point after the scale and the point before the scale
      // plus the current translation after the scale
      // neutralized to no scale (as the transform scale will apply to the translation)
      const focal = opts.focal
      toX = (focal.x / toScale - focal.x / scale + x * toScale) / toScale
      toY = (focal.y / toScale - focal.y / scale + y * toScale) / toScale
    }
    const panResult = constrainXY(toX, toY, toScale, { relative: false, force: true })
    x = panResult.x
    y = panResult.y
    scale = toScale
    return setTransformWithEvent('panzoomzoom', opts, originalEvent)
  }

  function zoomInOut(isIn: boolean, zoomOptions?: ZoomOptions) {
    const opts = { ...options, animate: true, ...zoomOptions }
    return zoom(scale * Math.exp((isIn ? 1 : -1) * opts.step), opts)
  }

  /**
   * Ends a running framing operation early.
   *
   * Only the cancellation event is emitted: the interrupted operation
   * must not leave a stale end event behind. The operation that takes
   * over is responsible for its own end event.
   */
  function cancelRegionFraming(opts: PanzoomOptions = options, expected?: ZoomToRegionResult) {
    const animation = regionAnimation
    if (!animation || (expected && animation.result !== expected)) {
      return null
    }
    cancelAnimationFrame(animation.token)
    regionAnimation = null
    // Report the view the user is left with, not the abandoned target.
    const result = animation.result
    result.x = x
    result.y = y
    result.scale = scale
    result.complete = true
    if (!opts.silent) {
      const detail = getRegionDetail(animation.region, result, { x, y, scale })
      trigger('panzoomregioncancel', detail, opts)
      trigger('panzoomchange', detail, opts)
    }
    return result
  }

  function zoomIn(zoomOptions?: ZoomOptions) {
    return zoomInOut(true, zoomOptions)
  }

  function zoomOut(zoomOptions?: ZoomOptions) {
    return zoomInOut(false, zoomOptions)
  }

  function zoomToPoint(
    toScale: number,
    point: { clientX: number; clientY: number },
    zoomOptions?: ZoomOptions,
    originalEvent?: PanzoomEventDetail['originalEvent'],
    internal?: boolean
  ) {
    const dims = getDimensions(elem)

    // Instead of thinking of operating on the panzoom element,
    // think of operating on the area inside the panzoom
    // element's parent
    // Subtract padding and border
    const effectiveArea = {
      width:
        dims.parent.width -
        dims.parent.padding.left -
        dims.parent.padding.right -
        dims.parent.border.left -
        dims.parent.border.right,
      height:
        dims.parent.height -
        dims.parent.padding.top -
        dims.parent.padding.bottom -
        dims.parent.border.top -
        dims.parent.border.bottom
    }

    // Adjust the clientX/clientY to ignore the area
    // outside the effective area
    let clientX =
      point.clientX -
      dims.parent.left -
      dims.parent.padding.left -
      dims.parent.border.left -
      dims.elem.margin.left
    let clientY =
      point.clientY -
      dims.parent.top -
      dims.parent.padding.top -
      dims.parent.border.top -
      dims.elem.margin.top

    // Adjust the clientX/clientY for HTML elements,
    // because they have a transform-origin of 50% 50%
    if (!isSVG) {
      clientX -= dims.elem.width / scale / 2
      clientY -= dims.elem.height / scale / 2
    }

    // Convert the mouse point from it's position over the
    // effective area before the scale to the position
    // over the effective area after the scale.
    const focal = {
      x: (clientX / effectiveArea.width) * (effectiveArea.width * toScale),
      y: (clientY / effectiveArea.height) * (effectiveArea.height * toScale)
    }

    return zoom(toScale, { ...zoomOptions, animate: false, focal }, originalEvent, internal)
  }

  function zoomWithWheel(event: WheelEvent, zoomOptions?: ZoomOptions) {
    // Need to prevent the default here
    // or it conflicts with regular page scroll
    event.preventDefault()

    const opts = { ...options, ...zoomOptions, animate: false }

    // Normalize to deltaX in case shift modifier is used on Mac
    const delta = event.deltaY === 0 && event.deltaX ? event.deltaX : event.deltaY
    const wheel = delta < 0 ? 1 : -1
    const toScale = constrainScale(scale * Math.exp((wheel * opts.step) / 3), opts).scale

    // zoomToPoint is called with `internal`, so cancel here, once.
    cancelRegionFraming(opts)
    return zoomToPoint(toScale, event, opts, event, true)
  }

  function reset(resetOptions?: PanzoomOptions) {
    cancelRegionFraming({ ...options, ...resetOptions })
    const opts = { ...options, animate: true, force: true, ...resetOptions }
    scale = constrainScale(opts.startScale, opts).scale
    const panResult = constrainXY(opts.startX, opts.startY, scale, opts)
    x = panResult.x
    y = panResult.y
    return setTransformWithEvent('panzoomreset', opts)
  }

  function getRegionResult(
    region: Region,
    solve: RegionSolve,
    complete: boolean,
    opts: PanzoomOptions
  ): ZoomToRegionResult {
    const result: ZoomToRegionResult = {
      x: solve.x,
      y: solve.y,
      scale: solve.scale,
      visibleRegion: solve.visibleRegion,
      clipped: solve.clipped,
      clipReasons: solve.clipReasons,
      reason: solve.reason,
      complete,
      cancel: () => {
        if (!result.complete) {
          // Only the animation this result belongs to may be cancelled;
          // a newer framing must not be stopped by a stale handle.
          cancelRegionFraming(opts, result)
        }
      },
      region,
      isSVG
    }
    return result
  }

  function finishRegionFraming(animation: RegionAnimation) {
    if (regionAnimation !== animation) {
      return
    }
    regionAnimation = null
    animation.result.x = x
    animation.result.y = y
    animation.result.scale = scale
    animation.result.complete = true
    const detail = getRegionDetail(animation.region, animation.result, { x, y, scale })
    trigger('panzoomregionend', detail, animation.options)
  }

  function applyRegionFrame(
    animation: RegionAnimation,
    nextX: number,
    nextY: number,
    nextScale: number
  ) {
    x = nextX
    y = nextY
    scale = nextScale
    const detail = getRegionDetail(animation.region, animation.result, { x, y, scale })
    // The motion is driven frame by frame below rather than by a CSS
    // transition, so the painted transform always matches the measured
    // state (and container resizes can be detected reliably).
    setStyle(elem, 'transition', 'none')
    animation.options.setTransform(elem, { x, y, scale, isSVG }, animation.options)
    trigger('panzoomzoom', detail, animation.options)
    trigger('panzoompan', detail, animation.options)
    trigger('panzoomchange', detail, animation.options)
  }

  function getEasingFunction(easing: string | undefined) {
    switch (easing) {
      case 'linear':
        return (p: number) => p
      case 'ease-in':
        return (p: number) => p * p * p
      case 'ease-out':
        return (p: number) => 1 - Math.pow(1 - p, 3)
      case 'ease-in-out':
      default:
        return (p: number) => (p < 0.5 ? 4 * p * p * p : 1 - Math.pow(-2 * p + 2, 3) / 2)
    }
  }

  /**
   * Re-solves the same region from the current on-screen state.
   *
   * Used when the container changes size mid-flight: the running
   * animation keeps its progress and continues toward the newly
   * solved target instead of jumping, so the region stays framed.
   */
  function retargetRegionFraming(animation: RegionAnimation, now: number, durationLeft: number) {
    const solve = solveRegion(animation.region, animation.options)
    animation.result.visibleRegion = solve.visibleRegion
    animation.result.clipped = solve.clipped
    animation.result.clipReasons = solve.clipReasons
    animation.result.reason = solve.reason

    animation.startX = x
    animation.startY = y
    animation.startScale = scale
    animation.targetX = solve.x
    animation.targetY = solve.y
    animation.targetScale = solve.scale
    // Resume the remaining time from the moment the resize was seen.
    animation.startedAt = now
    animation.segmentDuration = durationLeft
    animation.measurement = measureRegionSpace()
    animation.signature = animation.measurement.signature
    animation.token = requestAnimationFrame(stepRegionFraming)
  }

  function stepRegionFraming(timestamp?: number) {
    const animation = regionAnimation
    if (!animation) {
      return
    }
    const now = typeof timestamp === 'number' ? timestamp : Date.now()

    // Detect a container resize that happened while the framing ran.
    // Content size is fixed for a given element, so only the container
    // geometry is compared.
    const measurement = measureRegionSpace()
    const containerSignature = getContainerSignature(measurement)
    const animationContainer = getContainerSignature(animation.measurement)
    if (containerSignature !== animationContainer) {
      let elapsed = 0
      if (animation.startedAt != null) {
        elapsed = Math.max(0, now - animation.startedAt)
      }
      const left = Math.max(0, animation.segmentDuration - elapsed)
      retargetRegionFraming(animation, now, left)
      return
    }
    animation.measurement = measurement
    animation.signature = measurement.signature

    if (animation.startedAt == null) {
      animation.startedAt = now
    }
    const duration = animation.segmentDuration
    const p =
      duration > 0 && animation.startedAt != null
        ? Math.min(1, Math.max(0, (now - animation.startedAt) / duration))
        : 1
    const eased = getEasingFunction(animation.options.easing)(p)
    // CSS transitions interpolate the transform matrix linearly, so
    // match that here rather than interpolating in log space.
    const nextScale = animation.startScale + (animation.targetScale - animation.startScale) * eased
    const nextX = animation.startX + (animation.targetX - animation.startX) * eased
    const nextY = animation.startY + (animation.targetY - animation.startY) * eased

    if (p >= 1) {
      applyRegionFrame(animation, animation.targetX, animation.targetY, animation.targetScale)
      finishRegionFraming(animation)
      return
    }
    applyRegionFrame(animation, nextX, nextY, nextScale)
    animation.token = requestAnimationFrame(stepRegionFraming)
  }

  function beginRegionFraming(
    region: Region,
    regionOptions: ZoomToRegionOptions,
    solve: RegionSolve,
    animate: boolean
  ): ZoomToRegionResult {
    const opts = { ...options, ...regionOptions }
    const result = getRegionResult(region, solve, !animate, opts)

    if (!animate) {
      // Apply the finished view in a single frame:
      // start, then the transform change, then end.
      const startDetail = getRegionDetail(region, result, { x, y, scale })
      trigger('panzoomregionstart', startDetail, opts)
      x = solve.x
      y = solve.y
      scale = solve.scale
      setStyle(elem, 'transition', 'none')
      opts.setTransform(elem, { x, y, scale, isSVG }, opts)
      const detail = getRegionDetail(region, result, { x, y, scale })
      trigger('panzoomzoom', detail, opts)
      trigger('panzoompan', detail, opts)
      trigger('panzoomchange', detail, opts)
      trigger('panzoomregionend', detail, opts)
      return result
    }

    const measurement = measureRegionSpace()
    const animation: RegionAnimation = {
      token: 0,
      region,
      options: opts,
      result,
      startX: x,
      startY: y,
      startScale: scale,
      targetX: solve.x,
      targetY: solve.y,
      targetScale: solve.scale,
      startedAt: null,
      segmentDuration: typeof opts.duration === 'number' ? Math.max(0, opts.duration) : 0,
      signature: measurement.signature,
      measurement
    }
    regionAnimation = animation
    // Start from the current view so the first frame does not jump.
    setStyle(elem, 'transition', 'none')
    const detail = getRegionDetail(region, result, { x, y, scale })
    trigger('panzoomregionstart', detail, opts)
    animation.token = requestAnimationFrame(stepRegionFraming)
    return result
  }

  function zoomToRegion(region: Region, regionOptions?: ZoomToRegionOptions): ZoomToRegionResult {
    // Reject invalid regions before touching anything, so the current
    // view (and any running framing) is left exactly as it was.
    validateRegion(region)
    const opts = { ...options, ...regionOptions }
    cancelRegionFraming(opts)
    const solve = solveRegion(region, regionOptions || {})
    const animate =
      typeof regionOptions?.animate === 'boolean' ? regionOptions.animate : !!options.animate
    return beginRegionFraming(region, regionOptions || {}, solve, animate)
  }

  let origX: number
  let origY: number
  let startClientX: number
  let startClientY: number
  let startScale: number
  let startDistance: number
  const pointers: PointerEvent[] = []

  function handleDown(event: PointerEvent) {
    // Don't handle this event if the target is excluded
    if (isExcluded(event.target as Element, options)) {
      return
    }
    if (regionAnimation) {
      cancelRegionFraming(options)
    }
    addPointer(pointers, event)
    isPanning = true
    options.handleStartEvent(event)
    origX = x
    origY = y

    trigger('panzoomstart', { x, y, scale, isSVG, originalEvent: event }, options)

    // This works whether there are multiple
    // pointers or not
    const point = getMiddle(pointers)
    startClientX = point.clientX
    startClientY = point.clientY
    startScale = scale
    startDistance = getDistance(pointers)
  }

  function handleMove(event: PointerEvent) {
    if (
      !isPanning ||
      origX === undefined ||
      origY === undefined ||
      startClientX === undefined ||
      startClientY === undefined
    ) {
      return
    }
    addPointer(pointers, event)
    if (regionAnimation) {
      cancelRegionFraming(options)
    }
    const current = getMiddle(pointers)
    const hasMultiple = pointers.length > 1
    let toScale = scale

    if (hasMultiple) {
      // A startDistance of 0 means
      // that there weren't 2 pointers
      // handled on start
      if (startDistance === 0) {
        startDistance = getDistance(pointers)
      }
      // Use the distance between the first 2 pointers
      // to determine the current scale
      const diff = getDistance(pointers) - startDistance
      toScale = constrainScale((diff * options.step) / 80 + startScale).scale
      zoomToPoint(toScale, current, { animate: false }, event, true)
    }

    // Pan during pinch if pinchAndPan is true.
    // Note: some calculations may be off because the zoom
    // above has not yet rendered. However, the behavior
    // was removed before the new scale was used in the following
    // pan calculation.
    // See https://github.com/timmywil/panzoom/issues/512
    // and https://github.com/timmywil/panzoom/issues/606
    if (!hasMultiple || options.pinchAndPan) {
      pan(
        origX + (current.clientX - startClientX) / toScale,
        origY + (current.clientY - startClientY) / toScale,
        { animate: false },
        event,
        true
      )
    }
  }

  function handleUp(event: PointerEvent) {
    // Don't call panzoomend when panning with 2 touches
    // until both touches end
    if (pointers.length === 1) {
      trigger('panzoomend', { x, y, scale, isSVG, originalEvent: event }, options)
    }
    // Note: don't remove all pointers
    // Can restart without having to reinitiate all of them
    // Remove the pointer regardless of the isPanning state
    removePointer(pointers, event)
    if (!isPanning) {
      return
    }
    isPanning = false
    origX = origY = startClientX = startClientY = undefined
  }

  let bound = false
  function bind() {
    if (bound) {
      return
    }
    bound = true
    onPointer('down', options.canvas ? parent : elem, handleDown)
    onPointer('move', document, handleMove, { passive: true })
    onPointer('up', document, handleUp, { passive: true })
  }

  function destroy() {
    bound = false
    destroyPointer('down', options.canvas ? parent : elem, handleDown)
    destroyPointer('move', document, handleMove)
    destroyPointer('up', document, handleUp)
  }

  if (!options.noBind) {
    bind()
  }

  return {
    bind,
    destroy,
    eventNames,
    getPan: () => ({ x, y }),
    getScale: () => scale,
    getOptions: () => shallowClone(options),
    handleDown,
    handleMove,
    handleUp,
    pan,
    reset,
    resetStyle,
    setOptions,
    setStyle: (name: string, value: string) => setStyle(elem, name, value),
    zoom,
    zoomIn,
    zoomOut,
    zoomToPoint,
    zoomToRegion,
    zoomWithWheel
  }
}

Panzoom.defaultOptions = defaultOptions

export * from './types.js'
export default Panzoom
