import TextNode from './text_node'
import { SelectStatus, DeviceType } from './types'

/**
 * Distance (CSS pixels) from the scroll container's visible top/bottom edge
 * inside which a held finger starts auto scrolling.
 */
const EDGE_ZONE = 40
/**
 * Maximum scroll distance applied per animation frame, at the very edge of
 * the auto-scroll zone. Speed grows linearly from zero on the inner boundary
 * of the zone to this value on the container edge.
 */
const MAX_EDGE_SPEED = 12

const ROLE = {
  START: 'start',
  END: 'end',
}

/**
 * Copy a TouchList into a plain array. Ownership is always decided by
 * identifier lookups, never by array position.
 *
 * @param {TouchList} list
 * @returns {Touch[]}
 */
function touchList(list) {
  const result = []
  if (!list) return result
  for (let i = 0; i < list.length; i++) result.push(list[i])
  return result
}

/**
 * Dual-handle selection gesture for NodeEasyMarker.
 *
 * Two fingers may grab the two selection handles of an already existing text
 * selection and adjust the same selection together. A touch owns the physical
 * endpoint it hit on touchstart for the whole lifetime of its identifier;
 * TouchList ordering is never used to decide ownership. The published
 * selection endpoints are always sorted in DOM document order, so after the
 * fingers cross the handles swap logical roles while every finger keeps
 * controlling its own physical end.
 *
 * Every event batch updates all of the touches it carries and publishes the
 * selection at most once, so an outside observer can never read an inverted
 * Range.
 */
export default class DualHandleController {
  constructor(marker) {
    this.marker = marker
    this.destroyed = false
    this.engaged = false
    /** identifier -> { endpointId, point } */
    this.slots = new Map()
    /**
     * endpointId -> { role, hit }. Endpoints outlive the finger currently
     * holding them: a lifted finger freezes its endpoint until the gesture
     * finishes or another finger grabs the same handle again.
     */
    this.endpoints = new Map()
    /** Which endpoint currently feeds each logical handle. */
    this.cursorEndpoint = { start: null, end: null }
    this.scrollListener = null
    this.frameId = null
    this.lastScrollTop = null
  }

  /**
   * Whether a dual-handle gesture may be started. Only an existing, finished
   * text selection on a mobile instance offers grabbable handles.
   *
   * @private
   * @returns {boolean}
   */
  canEngage() {
    return (
      this.marker.options.dualHandleSelection === true &&
      this.marker.deviceType === DeviceType.MOBILE &&
      this.marker.selectStatus === SelectStatus.FINISH &&
      this.marker.textNode.start !== null &&
      this.marker.textNode.end !== null
    )
  }

  /**
   * touchstart entry. Returns true when the event belongs to a dual-handle
   * gesture and the legacy single-pointer flow must be skipped.
   *
   * @param {TouchEvent} e
   * @returns {boolean}
   */
  handleTouchStart(e) {
    if (this.destroyed || !this.marker.options.dualHandleSelection) return false
    const changed = touchList(e.changedTouches)
    if (changed.length === 0) return false

    if (!this.engaged) {
      if (!this.canEngage()) return false
      // Endpoints are seeded from the displayed selection before the first
      // finger is matched against a handle.
      this.seedEndpoints()
      // The first finger must actually land on a free handle.
      const claimed = this.claimTouch(changed[0])
      if (!claimed) {
        this.endpoints.clear()
        return false
      }
      this.beginGesture()
      // Later touches in the same batch may grab the other handle.
      for (let i = 1; i < changed.length; i++) {
        this.claimTouch(changed[i])
      }
      return true
    }

    // Gesture already running: extra fingers may join on the free handle, but
    // can never steal an endpoint owned by another identifier.
    for (const touch of changed) {
      if (!this.slots.has(touch.identifier)) this.claimTouch(touch)
    }
    return true
  }

  /**
   * Whether the gesture currently owns at least one finger.
   *
   * @returns {boolean}
   */
  get isEngaged() {
    return this.engaged
  }

  /**
   * touchmove entry. Every owned touch carried by the event is re-hit before
   * the selection is published a single time.
   *
   * @param {TouchEvent} e
   * @returns {boolean}
   */
  handleTouchMove(e) {
    if (this.destroyed || !this.engaged) return false
    const owned = this.collectOwnedTouches(e)
    if (owned.length === 0) return true
    for (const touch of owned) {
      const slot = this.slots.get(touch.identifier)
      slot.point = { x: touch.clientX, y: touch.clientY }
      this.rehit(slot)
    }
    this.normalizeRoles()
    this.commit()
    return true
  }

  /**
   * touchend / touchcancel entry. Only the identifiers carried by the event
   * are released; their endpoints freeze at the last valid position. The
   * completion menu is shown only when the last finger lifts.
   *
   * @param {TouchEvent} e
   * @returns {boolean}
   */
  handleTouchEnd(e) {
    if (this.destroyed || !this.engaged) return false
    for (const touch of touchList(e.changedTouches)) {
      this.slots.delete(touch.identifier)
    }
    if (this.slots.size === 0) {
      this.finishGesture()
    } else {
      // Keep the surviving selection ordered and rendered.
      this.normalizeRoles()
      this.commit()
    }
    return true
  }

  /**
   * Release every touch, listener and pending frame. Events arriving
   * afterwards must never touch the selection again.
   */
  destroy() {
    this.destroyed = true
    this.teardownGesture()
    this.slots.clear()
    this.endpoints.clear()
  }

  /**
   * Abort the gesture while keeping the controller reusable.
   */
  reset() {
    if (!this.engaged) return
    this.teardownGesture()
    this.slots.clear()
    this.endpoints.clear()
  }

  /**
   * Grab the handle actually hit by the touch for its whole identifier
   * lifetime. An occupied handle can never be stolen by another finger. The
   * handle region is evaluated with the touch's own coordinates, never
   * through TouchList indexing.
   *
   * @private
   * @param {Touch} touch
   * @returns {boolean}
   */
  claimTouch(touch) {
    if (this.slots.has(touch.identifier)) return false
    const occupiedIds = new Set()
    for (const slot of this.slots.values()) occupiedIds.add(slot.endpointId)

    const position = this.toContainerPoint(touch)
    const candidates = []
    for (const [endpointId, endpoint] of this.endpoints) {
      if (occupiedIds.has(endpointId)) continue
      const cursor = endpoint.role === ROLE.START
        ? this.marker.cursor.start
        : this.marker.cursor.end
      candidates.push({ endpointId, region: cursor.inRegion(position) })
    }
    if (candidates.length === 0) return false

    let chosen = null
    const hits = candidates.filter(item => item.region.inRegion)
    if (hits.length > 1) {
      chosen = hits.reduce((a, b) => (a.region.distance <= b.region.distance ? a : b)).endpointId
    } else if (hits.length === 1) {
      chosen = hits[0].endpointId
    }
    if (chosen === null) return false

    this.slots.set(touch.identifier, {
      endpointId: chosen,
      point: { x: touch.clientX, y: touch.clientY },
    })
    return true
  }

  /**
   * Seed the two stable endpoints from the selection currently displayed.
   *
   * @private
   */
  seedEndpoints() {
    this.endpoints = new Map([
      ['ep0', { role: ROLE.START, hit: this.hitFromRole(ROLE.START) }],
      ['ep1', { role: ROLE.END, hit: this.hitFromRole(ROLE.END) }],
    ])
    this.cursorEndpoint = { start: 'ep0', end: 'ep1' }
  }

  /**
   * Seed an endpoint from the gap currently represented by one handle.
   *
   * @private
   * @param {string} role
   * @returns {{node: Node, index: number, x: number, y: number, height: number}}
   */
  hitFromRole(role) {
    const textNode = role === ROLE.START ? this.marker.textNode.start : this.marker.textNode.end
    const cursor = role === ROLE.START ? this.marker.cursor.start : this.marker.cursor.end
    return {
      node: textNode.node,
      index: textNode.offset,
      x: cursor.position.x + this.marker.screenRelativeOffset.x,
      y: cursor.position.y + this.marker.screenRelativeOffset.y,
      height: cursor.height,
    }
  }

  /**
   * Re-resolve the text gap under the touch using the production DOM
   * character positioning rules. Hits outside the article body keep the
   * endpoint's most recent valid position.
   *
   * @private
   * @param {Object} slot
   */
  rehit(slot) {
    const endpoint = this.endpoints.get(slot.endpointId)
    const { x, y } = slot.point
    const clickPosition = this.marker.hitTestText(x, y, endpoint.role === ROLE.START)
    if (!clickPosition) return
    endpoint.hit = {
      node: clickPosition.node,
      index: clickPosition.index,
      x: clickPosition.x,
      y: clickPosition.y,
      height: clickPosition.height,
    }
  }

  /**
   * Sort the physical endpoints in DOM document order and let the handles
   * follow the new logical roles. Equal endpoints are legal (zero-length
   * selection) and keep their current roles.
   *
   * @private
   */
  normalizeRoles() {
    const entries = [...this.endpoints.entries()]
    // Both endpoints live for the whole gesture, even while a finger is
    // lifted; nothing to re-sort unless the pair is present.
    if (entries.length < 2) return
    const [[idA, endpointA], [idB, endpointB]] = entries
    const compared = this.compareHits(endpointA.hit, endpointB.hit)
    if (compared > 0) {
      endpointA.role = ROLE.END
      endpointB.role = ROLE.START
    } else if (compared < 0) {
      endpointA.role = ROLE.START
      endpointB.role = ROLE.END
    }
    // compared === 0: same gap, roles stay as they are.
  }

  /**
   * DOM document order comparison of two hits, without relying on geometry.
   *
   * @private
   * @param {Object} a
   * @param {Object} b
   * @returns {number} -1, 0 or 1
   */
  compareHits(a, b) {
    if (a.node === b.node) {
      return a.index === b.index ? 0 : (a.index < b.index ? -1 : 1)
    }
    const position = a.node.compareDocumentPosition(b.node)
    if (position & Node.DOCUMENT_POSITION_FOLLOWING) return -1
    if (position & Node.DOCUMENT_POSITION_PRECEDING) return 1
    return 0
  }

  /**
   * Publish the selection once for the current event batch. textNode start/end
   * are always ordered, both handles, the mask and the copyable text follow
   * the re-hit endpoints.
   *
   * @private
   */
  commit() {
    if (this.endpoints.size === 0) return
    const ordered = [...this.endpoints.entries()]
      .sort((a, b) => this.compareHits(a[1].hit, b[1].hit))
    const [startEntry, endEntry] = [ordered[0], ordered[ordered.length - 1]]
    const startHit = startEntry[1].hit
    const endHit = endEntry[1].hit
    this.cursorEndpoint = { start: startEntry[0], end: endEntry[0] }

    this.marker.textNode.start = new TextNode(startHit.node, startHit.index)
    this.marker.textNode.end = new TextNode(endHit.node, endHit.index)

    this.applyCursor(this.marker.cursor.start, startHit)
    this.applyCursor(this.marker.cursor.end, endHit)
    this.marker.cursor.start.show()
    this.marker.cursor.end.show()
    this.marker.renderMask()
  }

  /**
   * @private
   * @param {Cursor} cursor
   * @param {Object} hit
   */
  applyCursor(cursor, hit) {
    cursor.height = hit.height
    cursor.position = {
      x: hit.x - this.marker.screenRelativeOffset.x,
      y: hit.y - this.marker.screenRelativeOffset.y,
    }
  }

  /**
   * @private
   * @param {Touch} touch
   * @returns {{x: number, y: number}}
   */
  toContainerPoint(touch) {
    return {
      x: touch.clientX - this.marker.screenRelativeOffset.x,
      y: touch.clientY - this.marker.screenRelativeOffset.y,
    }
  }

  /**
   * @private
   * @param {TouchEvent} e
   * @returns {Touch[]}
   */
  collectOwnedTouches(e) {
    const result = []
    for (const touch of touchList(e.changedTouches)) {
      if (this.slots.has(touch.identifier)) result.push(touch)
    }
    if (result.length > 0) return result
    // Some hosts only expose the full TouchList.
    for (const touch of touchList(e.touches)) {
      if (this.slots.has(touch.identifier)) result.push(touch)
    }
    return result
  }

  /**
   * @private
   */
  beginGesture() {
    this.engaged = true
    this.marker.selectStatus = SelectStatus.SELECTING
    const { scrollContainer } = this.marker
    this.lastScrollTop = scrollContainer.scrollTop
    this.scrollListener = () => this.handleContainerScroll()
    scrollContainer.addEventListener('scroll', this.scrollListener)
    this.scheduleFrame()
  }

  /**
   * @private
   */
  finishGesture() {
    this.teardownGesture()
    if (this.destroyed) return
    // Endpoints belong to the finished gesture; the next one re-seeds from
    // the published selection.
    this.endpoints.clear()
    this.marker.selectStatus = SelectStatus.FINISH
  }

  /**
   * @private
   */
  teardownGesture() {
    this.engaged = false
    if (this.frameId !== null) {
      window.cancelAnimationFrame(this.frameId)
      this.frameId = null
    }
    if (this.scrollListener) {
      this.marker.scrollContainer.removeEventListener('scroll', this.scrollListener)
      this.scrollListener = null
    }
    this.lastScrollTop = null
    this.cursorEndpoint = { start: null, end: null }
  }

  /**
   * A real container scroll (inertia, wheel, programmatic...) while fingers
   * may be stationary: re-hit every held endpoint against the new viewport
   * using its most recent client coordinates.
   *
   * @private
   */
  handleContainerScroll() {
    if (!this.engaged) return
    const { scrollContainer } = this.marker
    if (scrollContainer.scrollTop === this.lastScrollTop) return
    this.lastScrollTop = scrollContainer.scrollTop
    this.rehitAllHeld()
    this.normalizeRoles()
    this.commit()
  }

  /**
   * @private
   */
  rehitAllHeld() {
    for (const slot of this.slots.values()) {
      this.rehit(slot)
    }
  }

  /**
   * Edge auto-scroll loop. The frame first computes the combined velocity,
   * scrolls only the configured scroll container, and only after the actual
   * scroll re-hits the held fingers; the next frame recomputes velocity.
   *
   * @private
   */
  scheduleFrame() {
    if (this.frameId !== null || !this.engaged) return
    this.frameId = window.requestAnimationFrame(() => {
      this.frameId = null
      if (!this.engaged || this.destroyed) return
      this.runEdgeScrollFrame()
      this.scheduleFrame()
    })
  }

  /**
   * @private
   */
  runEdgeScrollFrame() {
    if (this.slots.size === 0) return
    const velocity = this.combinedVelocity()
    if (velocity === 0) return
    const { scrollContainer } = this.marker
    const before = scrollContainer.scrollTop
    scrollContainer.scrollTop = before + velocity
    const after = scrollContainer.scrollTop
    if (after === before) {
      // The container cannot move further in this direction: stop advancing
      // until the held finger leaves the edge or the boundary changes.
      return
    }
    this.lastScrollTop = after
    // Re-hit first; the next frame's velocity is decided afterwards.
    this.rehitAllHeld()
    this.normalizeRoles()
    this.commit()
  }

  /**
   * Linear edge speed for one touch, zero outside the 40px zones.
   *
   * @private
   * @param {{x: number, y: number}} point
   * @returns {number}
   */
  edgeVelocity(point) {
    const rect = this.marker.getScrollViewportRect()
    if (!rect || rect.height === 0) return 0
    if (point.y >= rect.top && point.y < rect.top + EDGE_ZONE) {
      return -MAX_EDGE_SPEED * (1 - (point.y - rect.top) / EDGE_ZONE)
    }
    if (point.y > rect.bottom - EDGE_ZONE && point.y <= rect.bottom) {
      return MAX_EDGE_SPEED * (1 - (rect.bottom - point.y) / EDGE_ZONE)
    }
    return 0
  }

  /**
   * Combine both fingers' requests. Opposing directions resolve to the larger
   * absolute speed; identical magnitudes cancel. Same direction takes the
   * stronger request, capped at MAX_EDGE_SPEED.
   *
   * @private
   * @returns {number}
   */
  combinedVelocity() {
    const velocities = []
    for (const slot of this.slots.values()) {
      const value = this.edgeVelocity(slot.point)
      if (value !== 0) velocities.push(value)
    }
    if (velocities.length === 0) return 0
    if (velocities.length === 1) return this.clampSpeed(velocities[0])
    const [a, b] = velocities
    if (a * b < 0) {
      if (Math.abs(a) === Math.abs(b)) return 0
      return this.clampSpeed(Math.abs(a) > Math.abs(b) ? a : b)
    }
    return this.clampSpeed(Math.abs(a) >= Math.abs(b) ? a : b)
  }

  /**
   * @private
   * @param {number} value
   * @returns {number}
   */
  clampSpeed(value) {
    if (value > MAX_EDGE_SPEED) return MAX_EDGE_SPEED
    if (value < -MAX_EDGE_SPEED) return -MAX_EDGE_SPEED
    return Math.round(value)
  }
}
