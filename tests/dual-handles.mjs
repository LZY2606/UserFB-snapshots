// Dual-handle selection checks.
//
// The offline DOM host has no rendering engine, so character/geometry lookup
// is supplied through the marker's hit-test seams; every gesture itself is
// driven through the production TouchEvent entry, exactly as a browser would
// dispatch it.
export async function run(check) {
  Object.defineProperty(navigator, 'userAgent', {
    configurable: true,
    value: 'Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X)',
  })
  const { default: NodeEasyMarker } = await import('../src/node_easy_marker.js')
  const { EventType } = await import('../src/lib/touch_event.js')

  const fixture = document.getElementById('fixture')
  fixture.innerHTML =
    '<div id="scroll" style="height:120px;overflow:auto;width:340px">'
    + '<div id="body" style="font:20px/30px monospace;padding:10px">'
    + '<p>abcdefghij</p>'
    + Array.from({ length: 20 }, (_, i) => `<p>Paragraph ${i} more readable text.</p>`).join('')
    + '</div></div>'
    + '<div id="aside" style="height:80px;overflow:auto">Independent scroll area</div>'

  const scroll = document.getElementById('scroll')
  const body = document.getElementById('body')
  const paragraphs = [...body.querySelectorAll('p')].map(p => p.firstChild)
  const firstText = paragraphs[0]
  const lineHeight = 30

  // Manual animation-frame harness: edge auto-scroll is frame driven, and the
  // offline host has no compositor, so frames run only when the test flushes.
  const frameQueue = []
  const frameIds = new Map()
  let nextFrameId = 1
  const realRequestAnimationFrame = window.requestAnimationFrame
  const realCancelAnimationFrame = window.cancelAnimationFrame
  window.requestAnimationFrame = (callback) => {
    const id = nextFrameId++
    frameIds.set(id, callback)
    frameQueue.push(id)
    return id
  }
  window.cancelAnimationFrame = (id) => {
    frameIds.delete(id)
    const index = frameQueue.indexOf(id)
    if (index !== -1) frameQueue.splice(index, 1)
  }
  function flushFrames() {
    const pending = frameQueue.splice(0, frameQueue.length)
    for (const id of pending) {
      const callback = frameIds.get(id)
      frameIds.delete(id)
      if (callback) callback(16)
    }
  }

  // Deterministic character-position seam: every 10 CSS pixels is one gap and
  // every 30 pixels is a line. scrollTop shifts the line under a stationary
  // finger, mirroring a real scrolled viewport.
  function gapFor(x, y) {
    if (x < 0 || y < 0) return null
    const column = Math.max(0, Math.min(28, Math.round(x / 10)))
    const line = Math.max(
      0,
      Math.min(paragraphs.length - 1, Math.floor((y + scroll.scrollTop) / lineHeight)),
    )
    const node = paragraphs[line]
    const index = Math.min(column, node.textContent.length)
    return { node, index, x, y, height: lineHeight }
  }

  function createMarker(dualHandleSelection) {
    const marker = new NodeEasyMarker({
      dualHandleSelection,
      menuItems: [{ text: 'copy', id: 'copy' }],
    })
    marker.create(body, scroll)
    marker.getScrollViewportRect = () => ({
      top: 0,
      bottom: 120,
      height: 120,
      left: 0,
      right: 340,
      width: 340,
    })
    marker.hitTestText = (x, y) => gapFor(x, y)
    return marker
  }

  // Handles at y=40 with a 30px line: a touch at y=50 is strictly inside the
  // grabbable band (40, 70) for both handles.
  function placeHandles(instance) {
    instance.cursor.start.height = lineHeight
    instance.cursor.end.height = lineHeight
    instance.cursor.start.position = { x: 10, y: 40 }
    instance.cursor.end.position = { x: 200, y: 40 }
    instance.cursor.start.show()
    instance.cursor.end.show()
    // An existing, finished text selection is the only state whose handles
    // are grabbable.
    instance.selectStatus = 'finish'
  }

  function touch(type, changed, active) {
    const toTouch = ([id, x, y]) => new Touch({ identifier: id, target: body, clientX: x, clientY: y })
    const changedTouches = changed.map(toTouch)
    const touches = (active || changed).map(toTouch)
    body.dispatchEvent(new TouchEvent(type, {
      bubbles: true,
      cancelable: true,
      touches,
      changedTouches,
      targetTouches: touches,
    }))
  }

  const wait = ms => new Promise(resolve => setTimeout(resolve, ms))
  function rangeOf(instance) {
    const range = document.createRange()
    range.setStart(instance.textNode.start.node, instance.textNode.start.offset)
    range.setEnd(instance.textNode.end.node, instance.textNode.end.offset)
    return range
  }
  const slotOf = (instance, id) => instance.dualHandle.slots.get(id)
  const endpointOf = (instance, id) => instance.dualHandle.endpoints.get(slotOf(instance, id).endpointId)

  // ---------------------------------------------------------------- setup
  const marker = createMarker(true)
  marker.setSelection({
    anchorNode: firstText,
    anchorOffset: 1,
    focusNode: firstText,
    focusOffset: 5,
  })
  check(marker.getSelectText() === 'bcde', 'existing text selection seeds the gesture')
  placeHandles(marker)

  // ------------------------------------- 1. first finger grabs the start handle
  touch('touchstart', [[1, 10, 50]])
  check(marker.dualHandle.isEngaged === true, 'touch on a handle starts the dual gesture')
  check(marker.selectStatus === 'selecting', 'dual gesture hides the completion menu while adjusting')
  check(slotOf(marker, 1).endpointId === 'ep0', 'identifier 1 owns the physical start endpoint')

  // ------------------------------- 2. a finger on the occupied handle cannot steal
  touch('touchstart', [[2, 10, 50]], [[1, 10, 50], [2, 10, 50]])
  check(marker.dualHandle.slots.size === 1, 'the second finger cannot steal an occupied endpoint')

  // --------------------------------------------- 3. second finger joins the end handle
  touch('touchstart', [[2, 200, 50]], [[1, 10, 50], [2, 200, 50]])
  check(marker.dualHandle.slots.size === 2, 'the second finger joins on the free handle')
  check(slotOf(marker, 2).endpointId === 'ep1', 'identifier 2 owns the physical end endpoint')

  // --------------------------------------------- 4. third finger and body taps are ignored
  touch('touchstart', [[3, 120, 90]], [[1, 10, 50], [2, 200, 50], [3, 120, 90]])
  check(marker.dualHandle.slots.size === 2, 'a third finger never joins the drag')
  touch('touchstart', [[4, 300, 50]], [[1, 10, 50], [2, 200, 50], [4, 300, 50]])
  check(marker.dualHandle.slots.size === 2, 'a touch missing every handle is ignored')

  // ------------------------------- 5. swapped TouchList order must not change ownership
  touch('touchmove', [[2, 200, 50], [1, 10, 50]], [[2, 200, 50], [1, 10, 50]])
  check(slotOf(marker, 1).endpointId === 'ep0' && slotOf(marker, 2).endpointId === 'ep1',
    'touches/changedTouches array order never decides ownership')
  let range = rangeOf(marker)
  check(range.toString() === marker.getSelectText(), 'published Range stays consistent after a reordered batch')

  // --------------------------------------------- 6. crossing fingers swaps logical roles
  touch('touchmove', [[2, 200, 50], [1, 250, 50]], [[2, 200, 50], [1, 250, 50]])
  check(endpointOf(marker, 1).role === 'end' && endpointOf(marker, 2).role === 'start',
    'after crossing, handles follow the new logical start/end roles')
  check(endpointOf(marker, 1).hit.index === 25, 'finger 1 still controls its own physical endpoint')
  const lineNode = paragraphs[Math.floor(50 / lineHeight)]
  check(marker.getSelectText() === lineNode.textContent.slice(20, 25),
    'selected text follows the crossed, document-ordered endpoints')
  range = rangeOf(marker)
  check(range.toString() === marker.getSelectText() && marker.textNode.start.offset <= marker.textNode.end.offset,
    'an outside reader never sees an inverted Range')
  check(marker.cursor.start.position.x === 200 && marker.cursor.end.position.x === 250,
    'both handle positions track their logical endpoints')

  // --------------------------------------------- 7. zero length at the same gap
  touch('touchmove', [[2, 150, 50], [1, 150, 50]], [[2, 150, 50], [1, 150, 50]])
  check(marker.textNode.start.offset === marker.textNode.end.offset
    && marker.textNode.start.node === marker.textNode.end.node,
    'two fingers on the same gap allow a zero-length selection')
  check(marker.getSelectText() === '', 'zero-length selection copies an empty string')

  // --------------------------------------------- 8. separating again keeps finger ownership
  touch('touchmove', [[2, 50, 50], [1, 250, 50]], [[2, 50, 50], [1, 250, 50]])
  check(endpointOf(marker, 1).role === 'end' && endpointOf(marker, 2).role === 'start',
    'roles re-sort after the coincident fingers separate')
  check(marker.getSelectText() === lineNode.textContent.slice(5, 25),
    'selection text is correct again after separating from the same gap')

  // --------------------------------------------- 9. hit outside the body freezes the endpoint
  const frozenIndex = endpointOf(marker, 1).hit.index
  touch('touchmove', [[1, -30, -30]], [[2, 50, 50], [1, -30, -30]])
  check(endpointOf(marker, 1).hit.index === frozenIndex,
    'a hit outside the article body retains the latest valid position')

  // --------------------------------------------- 10. one finger lifts: its end freezes, no menu
  touch('touchend', [[2, 50, 50]], [[1, -30, -30]])
  check(marker.dualHandle.slots.size === 1 && marker.selectStatus === 'selecting',
    'releasing one finger only releases that finger')
  check(marker.menu.isShow === false, 'the completion menu stays hidden while one finger remains')
  touch('touchmove', [[1, 250, 50]], [[1, 250, 50]])
  check(endpointOf(marker, 1).hit.index === 25, 'the remaining finger keeps adjusting and can cross')

  // --------------------------------------------- 11. cancelling one finger releases only it
  touch('touchstart', [[5, 50, 60]], [[1, 250, 50], [5, 50, 60]])
  check(marker.dualHandle.slots.size === 2, 'a replacement finger joins the free handle again')
  touch('touchcancel', [[5, 50, 60]], [[1, 250, 50]])
  check(marker.dualHandle.slots.size === 1 && marker.dualHandle.slots.has(1),
    'touchcancel releases only the cancelled identifier')

  // --------------------------------------------- 12. last finger release shows the menu once
  touch('touchend', [[1, 250, 50]], [])
  check(marker.selectStatus === 'finish' && marker.menu.isShow === true,
    'the completion menu appears only after the last finger lifts')
  range = rangeOf(marker)
  check(range.toString() === marker.getSelectText(), 'final selection is a valid ordered Range')

  // ---------------- 12b. after a cross and a lift, a rejoining finger keeps physical identity
  placeHandles(marker)
  touch('touchstart', [[1, 10, 50]])
  touch('touchstart', [[2, 200, 50]], [[1, 10, 50], [2, 200, 50]])
  touch('touchmove', [[2, 50, 50], [1, 250, 50]], [[2, 50, 50], [1, 250, 50]])
  touch('touchend', [[2, 50, 50]], [[1, 250, 50]])
  check(marker.dualHandle.slots.size === 1 && slotOf(marker, 1).endpointId === 'ep0',
    'the surviving finger still owns its original physical endpoint after the cross')
  // The free handle is now the logical start (ep1). A new finger grabs it.
  touch('touchstart', [[6, 50, 50]], [[1, 250, 50], [6, 50, 50]])
  check(slotOf(marker, 6).endpointId === 'ep1' && endpointOf(marker, 6).role === 'start',
    'a rejoining finger binds the freed physical endpoint and its current logical role')
  // The still-occupied end handle cannot be stolen by yet another finger.
  touch('touchstart', [[7, 250, 50]], [[1, 250, 50], [6, 50, 50], [7, 250, 50]])
  check(marker.dualHandle.slots.size === 2, 'the rejoined gesture still rejects a third finger')
  touch('touchend', [[1, 250, 50], [6, 50, 50]], [])

  // --------------------------------------------- 13. no long-press reselection while adjusting
  placeHandles(marker)
  const spy = { called: 0, longTapEvents: 0 }
  const originalSelectWords = marker.selectWords.bind(marker)
  marker.selectWords = (...args) => { spy.called += 1; return originalSelectWords(...args) }
  marker.touchEvent.registerEvent(EventType.LONG_TAP, () => { spy.longTapEvents += 1 })
  touch('touchstart', [[1, 10, 50]])
  touch('touchstart', [[2, 200, 50]], [[1, 10, 50], [2, 200, 50]])
  await wait(700)
  check(spy.called === 0 && spy.longTapEvents === 0,
    'a dual-handle gesture never restarts or fires the long-press word timer')
  touch('touchend', [[1, 10, 50], [2, 200, 50]], [])

  // A single finger holding one handle is a dual gesture too and must not
  // fall back to the long-press word timer.
  placeHandles(marker)
  touch('touchstart', [[1, 10, 50]])
  await wait(700)
  check(spy.called === 0 && marker.selectStatus === 'selecting',
    'holding one handle alone never long-press selects another word')
  touch('touchend', [[1, 10, 50]], [])

  // --------------------------------------------- 14. stationary fingers + real container scroll
  scroll.scrollTop = 0
  placeHandles(marker)
  touch('touchstart', [[1, 10, 50]])
  touch('touchstart', [[2, 200, 50]], [[1, 10, 50], [2, 200, 50]])
  const beforeNode = marker.textNode.start.node
  const beforeX = marker.cursor.start.position.x
  scroll.scrollTop = 60
  scroll.dispatchEvent(new Event('scroll'))
  check(marker.textNode.start.node !== beforeNode,
    'scrolling while fingers are stationary re-hits text and updates textNode')
  check(marker.cursor.start.position.x === beforeX && marker.cursor.end.position.x === 200,
    'scrolling re-renders both handle positions, not just the graphics')
  check(marker.getSelectText() === rangeOf(marker).toString(),
    'scroll re-hit also refreshes mask and copyable text through the ordered Range')

  // --------------------------------------------- 15. edge auto-scroll: max 12px/frame then re-hit
  // Move both fingers out of the edge zones first so draining the queued
  // frame cannot scroll with stale coordinates.
  touch('touchmove', [[1, 10, 60], [2, 200, 60]], [[1, 10, 60], [2, 200, 60]])
  flushFrames()
  const topAtEdge = scroll.scrollTop
  touch('touchmove', [[1, 10, 120], [2, 200, 120]], [[1, 10, 120], [2, 200, 120]])
  flushFrames()
  const firstDelta = scroll.scrollTop - topAtEdge
  check(firstDelta === 12, 'edge auto-scroll moves at most 12 CSS pixels on the outermost frame')
  check(endpointOf(marker, 1).hit.node !== beforeNode,
    'each auto-scroll frame re-hits the held fingers before the next frame')

  // --------------------------------------------- 16. opposing edge requests of equal speed stop
  touch('touchmove', [[1, 10, 60], [2, 200, 60]], [[1, 10, 60], [2, 200, 60]])
  flushFrames()
  const pinned = scroll.scrollTop
  touch('touchmove', [[1, 10, 10], [2, 200, 110]], [[1, 10, 10], [2, 200, 110]])
  flushFrames()
  check(scroll.scrollTop === pinned,
    'two fingers requesting opposite directions with equal speed stop the auto-scroll')

  // --------------------------------------------- 17. opposing requests take the larger speed
  touch('touchmove', [[1, 10, 60], [2, 200, 60]], [[1, 10, 60], [2, 200, 60]])
  flushFrames()
  const base = scroll.scrollTop
  touch('touchmove', [[1, 10, 30], [2, 200, 110]], [[1, 10, 30], [2, 200, 110]])
  flushFrames()
  // top zone at y=30 -> -3, bottom zone at y=110 -> +9; the stronger wins.
  check(scroll.scrollTop === base + 9, 'opposing directions resolve to the larger absolute speed')
  touch('touchend', [[1, 10, 30], [2, 200, 110]], [])

  // --------------------------------------------- 18. destroy releases touches, frames, listeners
  placeHandles(marker)
  touch('touchstart', [[1, 10, 50]])
  const stoppedAt = scroll.scrollTop
  marker.destroy()
  check(marker.dualHandle === null && marker.touchEvent === null, 'destroy tears down controller and listeners')
  flushFrames()
  check(scroll.scrollTop === stoppedAt, 'pending auto-scroll frames are canceled on destroy')
  let staleEventsSafe = true
  try {
    touch('touchmove', [[1, 10, 120]], [[1, 10, 120]])
    touch('touchend', [[1, 10, 120]], [])
    scroll.dispatchEvent(new Event('scroll'))
  } catch (error) {
    staleEventsSafe = false
  }
  check(staleEventsSafe, 'stale touch and scroll events after destroy cannot alter the selection')

  // --------------------------------------------- 19. instances without the option keep old behavior
  const legacy = createMarker(false)
  check(legacy.dualHandle === null, 'dualHandleSelection disabled leaves no dual controller')
  let singleMoves = 0
  legacy.touchEvent.registerEvent(EventType.TOUCH_MOVE, () => { singleMoves += 1 })
  touch('touchmove', [[7, 30, 45], [9, 100, 45]])
  check(singleMoves === 0, 'multi-touch moves remain ignored when the option is off')
  touch('touchmove', [[7, 30, 45]])
  check(singleMoves === 1, 'ordinary single-pointer routing is unchanged')
  legacy.destroy()

  // --------------------------------------------- 20. reset releases an in-flight gesture
  const resetMarker = createMarker(true)
  resetMarker.setSelection({
    anchorNode: firstText,
    anchorOffset: 1,
    focusNode: firstText,
    focusOffset: 5,
  })
  placeHandles(resetMarker)
  touch('touchstart', [[1, 10, 50]])
  touch('touchstart', [[2, 200, 50]], [[1, 10, 50], [2, 200, 50]])
  check(resetMarker.dualHandle.isEngaged === true, 'reset fixture starts with an active gesture')
  resetMarker.reset()
  check(resetMarker.dualHandle.isEngaged === false && resetMarker.textNode.start === null,
    'reset releases held touches together with the selection')
  await wait(40)
  touch('touchmove', [[1, 250, 50]], [[1, 250, 50]])
  check(resetMarker.textNode.start === null, 'events after reset cannot recreate the selection')
  resetMarker.destroy()

  window.requestAnimationFrame = realRequestAnimationFrame
  window.cancelAnimationFrame = realCancelAnimationFrame
}
