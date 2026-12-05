/**
 * Absolute coordinate positions adjusted for scroll.
 */
interface Coordinates {
  top: number
  left: number
  width: number
  height: number
}

/**
 * Allows start/stop control of the animation
 */
export interface AnimationController<P = unknown> {
  /**
   * The original animation parent.
   */
  readonly parent: Element
  /**
   * A function that enables future animations.
   */
  enable: () => void
  /**
   * A function that disables future animations.
   */
  disable: () => void
  /**
   * A function that returns true if the animations are currently enabled.
   */
  isEnabled: () => boolean
  /**
   * (Svelte Specific) A function that runs if the parameters are changed.
   */
  update?: (newParams: P) => void
  /**
   * (Svelte Specific) A function that runs when the component is removed from the DOM.
   */
  destroy?: () => void
}

/**
 * A set of all the parents currently being observe. This is the only non weak
 * registry.
 */
const parents = new Set<Element>()
/**
 * Element coordinates that is constantly kept up to date.
 */
const coords = new WeakMap<Element, Coordinates>()
/**
 * Siblings of elements that have been removed from the dom.
 */
const siblings = new WeakMap<Element, [prev: Node | null, next: Node | null]>()
/**
 * Animations that are currently running.
 */
const animations = new WeakMap<Element, Animation>()
/**
 * A map of existing intersection observers used to track element movements.
 */
const intersections = new WeakMap<Element, IntersectionObserver>()
/**
 * A map of existing mutation observers used to track element movements.
 */
const mutationObservers = new WeakMap<Element, MutationObserver>()
/**
 * Intervals for automatically checking the position of elements occasionally.
 */
const intervals = new WeakMap<Element, NodeJS.Timeout>()
/**
 * Pending timers that start position polling.
 */
const pollTimers = new WeakMap<Element, NodeJS.Timeout>()
/**
 * The configuration options for each group of elements.
 */
const options = new WeakMap<Element, AutoAnimateOptions | AutoAnimationPlugin>()
/**
 * Debounce counters by id, used to debounce calls to update positions.
 */
const debounces = new WeakMap<Element, NodeJS.Timeout>()
/**
 * All parents that are currently enabled are tracked here.
 */
const enabled = new WeakSet<Element>()
/**
 * The document used to calculate transitions.
 */
let root: HTMLElement

/**
 * Monotonic segment generation per element. Every new animation segment
 * bumps it so a stale `finish` listener from an interrupted older segment
 * can never commit a re-measurement or an `onAnimationEnd` callback over the
 * newer target rectangle.
 */
const generations = new WeakMap<Element, number>()

function nextGeneration(el: Element): number {
  const generation = (generations.get(el) ?? 0) + 1
  generations.set(el, generation)
  return generation
}

/**
 * WAAPI rejects `animation.finished` (AbortError) whenever an animation is
 * cancelled. In continuation mode segments are interrupted routinely by a
 * newer layout change, so attach a permanent no-op rejection handler to
 * every segment; completion work is driven by the `finish` event listeners
 * (and `updatePos` still awaits the same promise with its own catch).
 */
function silenceFinished(animation: Animation): void {
  animation.finished?.catch?.(() => {})
}

/**
 * The rectangle an element was actually displaying at its most recently
 * sampled animation frame, in viewport CSS pixels. This is the seam a
 * continuation segment must start from.
 */
interface SeamSnapshot {
  left: number
  top: number
  width: number
  height: number
  /** The animation that was running when the rectangle was sampled. */
  anim: Animation
}

/**
 * Latest sampled seam rectangle per element with a running `remain`
 * animation. Weakly held so destroyed/removed elements cannot leak.
 */
const seams = new WeakMap<Element, SeamSnapshot>()
/**
 * Elements whose displayed rectangle is sampled once per animation frame.
 */
const seamTracked = new Set<Element>()
let seamFrame = 0

/**
 * Sample the live displayed rectangle of every tracked element. Sampling in
 * a frame callback captures the last painted state even when the next layout
 * mutation is processed by a mutation observer before the next paint.
 */
function seamSampleFrame() {
  seamFrame = 0
  seamTracked.forEach((el) => {
    const anim = animations.get(el)
    if (
      !el.isConnected ||
      !anim ||
      anim.playState === "finished" ||
      anim.playState === "idle"
    ) {
      seamTracked.delete(el)
      seams.delete(el)
      return
    }
    const rect = el.getBoundingClientRect()
    seams.set(el, {
      left: rect.left,
      top: rect.top,
      width: rect.width,
      height: rect.height,
      anim,
    })
  })
  if (seamTracked.size > 0 && typeof requestAnimationFrame === "function") {
    seamFrame = requestAnimationFrame(seamSampleFrame)
  }
}

/**
 * Keep per-frame seam sampling alive for an element with a running layout
 * animation. The loop is shared globally and stops itself when empty.
 */
function trackSeam(el: Element) {
  if (typeof requestAnimationFrame !== "function") return
  seamTracked.add(el)
  if (!seamFrame) seamFrame = requestAnimationFrame(seamSampleFrame)
}

/**
 * Drop continuation state for an element and cancel the shared frame loop
 * when no tracked elements remain. Used on segment completion and on
 * disable/destroy/cleanup so no observation task can later revive animation.
 */
function clearSeam(el: Element) {
  seamTracked.delete(el)
  seams.delete(el)
  if (seamTracked.size === 0 && seamFrame) {
    if (typeof cancelAnimationFrame === "function") cancelAnimationFrame(seamFrame)
    seamFrame = 0
  }
}

/**
 * Whether the resolved configuration opts into continuation handling. Object
 * configs use the `continueLayout` option; a plugin function may carry the
 * same flag to receive seam coordinates.
 */
function continuationEnabled(
  config: AutoAnimateOptions | AutoAnimationPlugin,
): boolean {
  return isPlugin(config)
    ? (config as AutoAnimationPlugin & { continueLayout?: boolean })
        .continueLayout === true
    : config.continueLayout === true
}

/**
 * Read the seam of the animation currently running on `el`. Only a sample
 * that belongs to exactly that animation is accepted, so a snapshot left by
 * an older segment can never be reused for a newer one. Must be called
 * before the previous animation is cancelled.
 */
function readSeam(
  el: Element,
  current: Animation | undefined,
): SeamSnapshot | undefined {
  if (!current || !continuationEnabled(getOptions(el))) return undefined
  const seam = seams.get(el)
  return seam && seam.anim === current ? seam : undefined
}

/**
 * Convert a viewport-space displacement into the element's own transform
 * units. Only the linear part of ancestor transforms participates in a
 * delta; their translation components (for example a parent's running FLIP
 * or a scroll offset already reflected in the measured rectangle) must not
 * be applied to the child again. Translation-only ancestor chains — the
 * common auto-animate case — map one-for-one.
 */
function viewportDeltaToLocal(
  el: Element,
  dx: number,
  dy: number,
): [number, number] {
  if (typeof DOMMatrix === "undefined") return [dx, dy]
  try {
    // Linear part of the accumulated ancestor transform, represented as
    // x' = a*x + c*y, y' = b*x + d*y.
    let a = 1
    let b = 0
    let c = 0
    let d = 1
    let node: Element | null = el.parentElement
    while (node) {
      const transform = getComputedStyle(node).transform
      if (transform && transform !== "none") {
        const m = new DOMMatrix(transform)
        // Compose M_node * M_so_far while walking from the parent upward.
        const na = m.a * a + m.c * b
        const nb = m.b * a + m.d * b
        const nc = m.a * c + m.c * d
        const nd = m.b * c + m.d * d
        a = na
        b = nb
        c = nc
        d = nd
      }
      node = node.parentElement
    }
    const det = a * d - b * c
    if (!det || !Number.isFinite(det)) return [dx, dy]
    return [(d * dx - c * dy) / det, (-b * dx + a * dy) / det]
  } catch {
    return [dx, dy]
  }
}

/**
 * Express a sampled viewport seam rectangle in the library's scroll-adjusted
 * coordinate convention (the same one `getCoords` produces). The scroll
 * offset is read now; because the new coordinates are measured in the same
 * convention the offset cancels out in any coordinate delta the plugin
 * derives.
 */
function seamToCoords(el: Element, seam: SeamSnapshot): Coordinates {
  const { x, y } = getScrollOffset(el)
  return {
    top: seam.top + y,
    left: seam.left + x,
    width: seam.width,
    height: seam.height,
  }
}

/**
 * The root’s XY scroll positions.
 */
let scrollX = 0
let scrollY = 0
/**
 * Used to sign an element as the target.
 */
const TGT = "__aa_tgt"
/**
 * Used to sign an element as being part of a removal.
 */
const DEL = "__aa_del"
/**
 * Used to sign an element as being "new". When an element is removed from the
 * dom, but may cycle back in we can sign it with new to ensure the next time
 * it is recognized we consider it new.
 */
const NEW = "__aa_new"

/**
 * Callback for handling all mutations.
 * @param mutations - A mutation list
 */
const handleMutations: MutationCallback = (mutations) => {
  const elements = getElements(mutations)
  // If elements is "false" that means this mutation that should be ignored.
  if (elements) {
    // Count the elements added to each parent in this batch (in DOM order) so
    // the `stagger` option can offset their entry animations.
    const addCounts = new Map<Element, number>()
    elements.forEach((el) => {
      if (NEW in el || !coords.has(el)) {
        const target = getTarget(el)
        const count = target ? addCounts.get(target) ?? 0 : 0
        if (target) addCounts.set(target, count + 1)
        addIndex = count
      } else {
        addIndex = 0
      }
      animate(el)
    })
    addIndex = 0
  }
}

/**
 * The position of the element currently being added within its batch, used
 * for the `stagger` option.
 */
let addIndex = 0

/**
 *
 * @param entries - Elements that have been resized.
 */
const handleResizes: ResizeObserverCallback = (entries) => {
  entries.forEach((entry) => {
    if (entry.target === root) updateAllPos()
    if (coords.has(entry.target)) updatePos(entry.target)
  })
}

/**
 * Determine if an element is fully outside of the current viewport.
 * @param el - Element to test
 */
function isOffscreen(el: Element): boolean {
  const rect = (el as HTMLElement).getBoundingClientRect()
  const vw = root?.clientWidth || 0
  const vh = root?.clientHeight || 0
  return rect.bottom < 0 || rect.top > vh || rect.right < 0 || rect.left > vw
}

/**
 * Observe this elements position.
 * @param el - The element to observe the position of.
 */
function observePosition(el: Element) {
  const oldObserver = intersections.get(el)
  oldObserver?.disconnect()
  if (!el.isConnected) {
    intersections.delete(el)
    return
  }
  let rect = coords.get(el)
  let invocations = 0
  const buffer = 5
  if (!rect) {
    rect = getCoords(el)
    coords.set(el, rect)
  }
  const { offsetWidth, offsetHeight } = root
  const rootMargins = [
    rect.top - buffer,
    offsetWidth - (rect.left + buffer + rect.width),
    offsetHeight - (rect.top + buffer + rect.height),
    rect.left - buffer,
  ]
  const rootMargin = rootMargins
    .map((px) => `${-1 * Math.floor(px)}px`)
    .join(" ")
  const observer = new IntersectionObserver(
    () => {
      ++invocations > 1 && updatePos(el)
    },
    {
      root,
      threshold: 1,
      rootMargin,
    },
  )
  observer.observe(el)
  intersections.set(el, observer)
}

/**
 * Update the exact position of a given element.
 * @param el - An element to update the position of.
 * @param debounce - Whether or not to debounce the update. After an animation is finished, it should update as soon as possible to prevent flickering on quick toggles.
 */
function updatePos(el: Element, debounce = true) {
  clearTimeout(debounces.get(el))
  const optionsOrPlugin = getOptions(el)
  const delay = debounce
    ? isPlugin(optionsOrPlugin)
      ? 500
      : optionsOrPlugin.duration
    : 0
  debounces.set(
    el,
    setTimeout(async () => {
      const currentAnimation = animations.get(el)

      try {
        await currentAnimation?.finished

        coords.set(el, getCoords(el))
        observePosition(el)
      } catch {
        // ignore errors as the `.finished` promise is rejected when animations were cancelled
      }
    }, delay),
  )
}

/**
 * Updates all positions that are currently being tracked.
 */
function updateAllPos() {
  clearTimeout(debounces.get(root))
  debounces.set(
    root,
    setTimeout(() => {
      parents.forEach((parent) =>
        forEach(parent, (el) => lowPriority(() => updatePos(el))),
      )
    }, 100),
  )
}

/**
 * It's possible for a quick scroll or other fast events to get past the
 * intersection observer, so occasionally we need to "cold-poll" for the
 * latest and greatest position. We try to do this in the most non-disruptive
 * fashion possible. First, we only do this every couple of seconds, staggered
 * by a random offset. Second, we keep track of the timers and intervals so we
 * can clear them when the element is destroyed.
 * @param el - Element
 */
function poll(el: Element) {
  if (pollTimers.has(el) || intervals.has(el)) return
  pollTimers.set(el,
    setTimeout(
      () => {
        pollTimers.delete(el)
        intervals.set(
          el,
          setInterval(() => lowPriority(updatePos.bind(null, el)), 2000),
        )
      },
      Math.round(2000 * Math.random()),
    ),
  )
}

/**
 * Cleanup function for timers/intervals.
 */
function stopPolling(el: Element) {
  const pollTimer = pollTimers.get(el)
  if (pollTimer) clearTimeout(pollTimer)
  pollTimers.delete(el)

  const interval = intervals.get(el)
  if (interval) clearInterval(interval)
  intervals.delete(el)
}

/**
 * Perform some operation that is non critical at some point.
 * @param callback
 */
function lowPriority(callback: CallableFunction) {
  if (typeof requestIdleCallback === "function") {
    requestIdleCallback(() => callback())
  } else {
    requestAnimationFrame(() => callback())
  }
}

/**
 * The mutation observer responsible for watching each root element.
 */
let mutations: MutationObserver | undefined

/**
 * A resize observer, responsible for recalculating elements on resize.
 */
let resize: ResizeObserver | undefined

/**
 * Ensure the browser is supported.
 */
const supportedBrowser =
  typeof window !== "undefined" && "ResizeObserver" in window

/**
 * If this is in a browser, initialize our Web APIs
 */
if (supportedBrowser) {
  root = document.documentElement
  mutations = new MutationObserver(handleMutations)
  resize = new ResizeObserver(handleResizes)
  window.addEventListener("scroll", () => {
    scrollY = window.scrollY
    scrollX = window.scrollX
  })
  resize.observe(root)
  // A CSS transition/animation on an animated parent (or an ancestor) can move
  // its children without any reflow or resize — e.g. a menu sliding in with
  // `transform`. Re-measure once it ends, so the next change doesn't animate
  // children from where they used to be (formkit/auto-animate#227). These
  // events only fire for CSS transitions/animations, never for our own WAAPI
  // animations.
  document.addEventListener("transitionend", remeasureAfterMove, true)
  document.addEventListener("animationend", remeasureAfterMove, true)
}

/**
 * Transitions of these properties only repaint, so they can't move anything.
 */
const paintOnly =
  /^(color|background|opacity|box-shadow|text-shadow|outline|filter|backdrop-filter|fill|stroke|border-color|caret-color|text-decoration|visibility)/

/**
 * Animated parents waiting to be re-measured after a CSS transition/animation.
 */
const pendingRemeasure = new Set<Element>()

/**
 * Queue a re-measure of every animated parent that is (or is inside) the
 * element whose CSS transition or animation just ended. Re-measuring is
 * coalesced into one pass per frame, so event storms (e.g. a dark-mode toggle
 * with `* { transition: ... }`) stay cheap.
 * @param e - The transitionend/animationend event.
 */
function remeasureAfterMove(e: Event) {
  if (
    e.type === "transitionend" &&
    paintOnly.test((e as TransitionEvent).propertyName)
  )
    return
  // composedPath() sees through shadow roots (e.target is retargeted).
  const target = (e.composedPath?.()[0] ?? e.target) as unknown
  if (!(target instanceof Element)) return
  const wasEmpty = !pendingRemeasure.size
  parents.forEach((parent) => {
    if (target === parent || target.contains(parent)) pendingRemeasure.add(parent)
  })
  if (wasEmpty && pendingRemeasure.size) {
    requestAnimationFrame(() => {
      const queued = [...pendingRemeasure]
      pendingRemeasure.clear()
      queued.forEach((parent) => {
        if (!parents.has(parent)) return
        forEach(parent, (el) => {
          if (coords.has(el)) updatePos(el, false)
        })
      })
    })
  }
}

/**
 * Retrieves all the elements that may have been affected by the last mutation
 * including ones that have been removed and are no longer in the DOM.
 * @param mutations - A mutation list.
 * @returns
 */
function getElements(mutations: MutationRecord[]): Set<Element> | false {
  const observedNodes = mutations.reduce((nodes: Node[], mutation) => {
    return [
      ...nodes,
      ...Array.from(mutation.addedNodes),
      ...Array.from(mutation.removedNodes),
    ]
  }, [])
  // Short circuit if _only_ comment nodes are observed
  const onlyCommentNodesObserved = observedNodes.every(
    (node) => node.nodeName === "#comment",
  )

  if (onlyCommentNodesObserved) return false

  return mutations.reduce((elements: Set<Element> | false, mutation) => {
    // Short circuit if we find a purposefully deleted node.
    if (elements === false) return false

    if (mutation.target instanceof Element) {
      target(mutation.target)
      if (!elements.has(mutation.target)) {
        elements.add(mutation.target)
        for (let i = 0; i < mutation.target.children.length; i++) {
          const child = mutation.target.children.item(i)
          if (!child) continue
          if (DEL in child) {
            return false
          }
          target(mutation.target, child)
          elements.add(child)
        }
      }
      if (mutation.removedNodes.length) {
        for (let i = 0; i < mutation.removedNodes.length; i++) {
          const child = mutation.removedNodes[i]
          if (DEL in child) {
            return false
          }
          if (child instanceof Element) {
            elements.add(child)
            target(mutation.target, child)
            siblings.set(child, [
              mutation.previousSibling,
              mutation.nextSibling,
            ])
          }
        }
      }
    }
    return elements
  }, new Set<Element>())
}

/**
 * Assign the target to an element.
 * @param el - The root element
 * @param child
 */
function target(el: Element, child?: Element) {
  if (!child && !(TGT in el)) Object.defineProperty(el, TGT, { value: el })
  else if (child && !(TGT in child))
    Object.defineProperty(child, TGT, { value: el })
}

/**
 * Determines what kind of change took place on the given element and then
 * performs the proper animation based on that.
 * @param el - The specific element to animate.
 */
function animate(el: Element) {
  const isMounted = el.isConnected
  const preExisting = coords.has(el)
  if (isMounted && siblings.has(el)) siblings.delete(el)

  const previousAnimation = animations.get(el)
  // Capture the rectangle actually on screen BEFORE cancelling the previous
  // segment. Continuation starts the next segment from this seam — never
  // from the previous segment's origin and never from its target.
  const seam = readSeam(el, previousAnimation)

  if (previousAnimation?.playState !== "finished") {
    previousAnimation?.cancel()
  }
  if (NEW in el) {
    add(el)
  } else if (preExisting && isMounted) {
    remain(el, seam)
  } else if (preExisting && !isMounted) {
    remove(el)
  } else {
    add(el)
  }
}

/**
 * Removes all non-digits from a string and casts to a number.
 * @param str - A string containing a pixel value.
 * @returns
 */
function raw(str: string): number {
  return Number(str.replace(/[^0-9.\-]/g, ""))
}

/**
 * Get the scroll offset of elements
 * @param el - Element
 * @returns
 */
function getScrollOffset(el: Element) {
  let p = el.parentElement
  while (p) {
    if (p.scrollLeft || p.scrollTop) {
      return { x: p.scrollLeft, y: p.scrollTop }
    }
    p = p.parentElement
  }
  return { x: 0, y: 0 }
}

/**
 * Get the coordinates of elements adjusted for scroll position.
 * @param el - Element
 * @returns
 */
function getCoords(el: Element): Coordinates {
  const rect = el.getBoundingClientRect()
  const { x, y } = getScrollOffset(el)
  return {
    top: rect.top + y,
    left: rect.left + x,
    width: rect.width,
    height: rect.height,
  }
}

/**
 * Returns the width/height that the element should be transitioned between.
 * This takes into account box-sizing.
 * @param el - Element being animated
 * @param oldCoords - Old set of Coordinates coordinates
 * @param newCoords - New set of Coordinates coordinates
 * @returns
 */
export function getTransitionSizes(
  el: Element,
  oldCoords: Coordinates,
  newCoords: Coordinates,
) {
  let widthFrom = oldCoords.width
  let heightFrom = oldCoords.height
  let widthTo = newCoords.width
  let heightTo = newCoords.height
  const styles = getComputedStyle(el)
  const sizing = styles.getPropertyValue("box-sizing")

  if (sizing === "content-box") {
    const paddingY =
      raw(styles.paddingTop) +
      raw(styles.paddingBottom) +
      raw(styles.borderTopWidth) +
      raw(styles.borderBottomWidth)
    const paddingX =
      raw(styles.paddingLeft) +
      raw(styles.paddingRight) +
      raw(styles.borderRightWidth) +
      raw(styles.borderLeftWidth)
    widthFrom -= paddingX
    widthTo -= paddingX
    heightFrom -= paddingY
    heightTo -= paddingY
  }

  return [widthFrom, widthTo, heightFrom, heightTo].map(Math.round)
}

/**
 * Retrieves animation options for the current element.
 * @param el - Element to retrieve options for.
 * @returns
 */
function getOptions(el: Element): AutoAnimateOptions | AutoAnimationPlugin {
  return TGT in el && options.has((el as Element & { __aa_tgt: Element })[TGT])
    ? options.get((el as Element & { __aa_tgt: Element })[TGT])!
    : { duration: 250, easing: "ease-in-out" }
}

/**
 * Returns the target of a given animation (generally the parent).
 * @param el - An element to check for a target
 * @returns
 */
function getTarget(el: Element): Element | undefined {
  if (TGT in el) return (el as Element & { __aa_tgt: Element })[TGT]
  return undefined
}

/**
 * Checks if animations are enabled or disabled for a given element.
 * @param el - Any element
 * @returns
 */
function isEnabled(el: Element): boolean {
  const target = getTarget(el)
  return target ? enabled.has(target) : false
}

/**
 * Iterate over the children of a given parent.
 * @param parent - A parent element
 * @param callback - A callback
 */
function forEach(
  parent: Element,
  ...callbacks: Array<(el: Element, isRoot?: boolean) => void>
) {
  callbacks.forEach((callback) => callback(parent, options.has(parent)))
  for (let i = 0; i < parent.children.length; i++) {
    const child = parent.children.item(i)
    if (child) {
      callbacks.forEach((callback) => callback(child, options.has(child)))
    }
  }
}

/**
 * Always return tuple to provide consistent interface
 */
function getPluginTuple(
  pluginReturn: ReturnType<AutoAnimationPlugin>,
): [KeyframeEffect, AutoAnimationPluginOptions] | [KeyframeEffect] {
  if (Array.isArray(pluginReturn)) return pluginReturn

  return [pluginReturn]
}

/**
 * Determine if config is plugin
 */
function isPlugin(
  config: Partial<AutoAnimateOptions> | AutoAnimationPlugin,
): config is AutoAnimationPlugin {
  return typeof config === "function"
}

/**
 * Whether the given animation is turned on for the element (plugins always
 * decide for themselves).
 */
function allowed(el: Element, action: AutoAnimateAction): boolean {
  const opts = getOptions(el)
  return isPlugin(opts) || opts.animations?.[action] !== false
}

/**
 * Notify the onAnimationEnd option, if any, that an animation finished.
 */
function ended(el: Element, action: AutoAnimateAction, opts = getOptions(el)) {
  if (!isPlugin(opts)) opts.onAnimationEnd?.(el, action)
}

/**
 * The element in question is remaining in the DOM.
 * @param el - Element to flip
 * @param seam - The live on-screen rectangle captured before the previous
 *   animation was cancelled, when continuation is opted in and available.
 * @returns
 */
function remain(el: Element, seam?: SeamSnapshot) {
  const oldCoords = coords.get(el)
  const newCoords = getCoords(el)
  if (!isEnabled(el) || !allowed(el, "remain")) return coords.set(el, newCoords)
  if (isOffscreen(el)) {
    // When element is offscreen, skip FLIP to avoid broken transforms
    coords.set(el, newCoords)
    observePosition(el)
    return
  }
  let animation: Animation
  if (!oldCoords) return
  const pluginOrOptions = getOptions(el)
  const wantsContinuation = continuationEnabled(pluginOrOptions)
  const continuation = Boolean(seam) && wantsContinuation
  if (typeof pluginOrOptions !== "function") {
    const options = pluginOrOptions as AutoAnimateOptions
    let start: Record<string, any>
    let end: Record<string, any>
    if (continuation && seam) {
      // Continuation seam: reproduce the sampled on-screen rectangle as the
      // first keyframe. The delta is measured against the element's current
      // un-animated rectangle, which already includes every ancestor
      // transform and scroll offset, so a parent's displacement is accounted
      // for by the browser's own rect geometry and is never re-derived (and
      // therefore never double-counted) on the child.
      const baseRect = el.getBoundingClientRect()
      const [deltaLeft, deltaTop] = viewportDeltaToLocal(
        el,
        seam.left - baseRect.left,
        seam.top - baseRect.top,
      )
      const [widthFrom, widthTo, heightFrom, heightTo] = getTransitionSizes(
        el,
        {
          top: seam.top,
          left: seam.left,
          width: seam.width,
          height: seam.height,
        },
        newCoords,
      )
      start = {
        transform: `translate(${deltaLeft}px, ${deltaTop}px)`,
      }
      end = {
        transform: `translate(0, 0)`,
      }
      if (widthFrom !== widthTo) {
        start.width = `${widthFrom}px`
        end.width = `${widthTo}px`
      }
      if (heightFrom !== heightTo) {
        start.height = `${heightFrom}px`
        end.height = `${heightTo}px`
      }
    } else {
      let deltaLeft = oldCoords.left - newCoords.left
      let deltaTop = oldCoords.top - newCoords.top
      const deltaRight =
        oldCoords.left + oldCoords.width - (newCoords.left + newCoords.width)
      const deltaBottom =
        oldCoords.top + oldCoords.height - (newCoords.top + newCoords.height)

      // element is probably anchored and doesn't need to be offset
      if (deltaBottom == 0) deltaTop = 0
      if (deltaRight == 0) deltaLeft = 0

      const [widthFrom, widthTo, heightFrom, heightTo] = getTransitionSizes(
        el,
        oldCoords,
        newCoords,
      )
      start = {
        transform: `translate(${deltaLeft}px, ${deltaTop}px)`,
      }
      end = {
        transform: `translate(0, 0)`,
      }
      if (widthFrom !== widthTo) {
        start.width = `${widthFrom}px`
        end.width = `${widthTo}px`
      }
      if (heightFrom !== heightTo) {
        start.height = `${heightFrom}px`
        end.height = `${heightTo}px`
      }
    }
    animation = el.animate([start, end], {
      duration: options.duration,
      easing: options.easing,
    })
  } else {
    const plugin = pluginOrOptions as AutoAnimationPlugin
    // The plugin call's runtime coordinate order is (old, new), matching
    // the built-in FLIP math. For a continuation-aware plugin the old
    // coordinates are the live seam instead of the last committed target.
    // Coordinate-driven plugins therefore join the seam; plugins that do
    // not use the coordinates keep their own keyframes and behave exactly
    // as before (stable degradation to the classic restart).
    const pluginOldCoords: Coordinates =
      continuation && seam ? seamToCoords(el, seam) : oldCoords
    const [keyframes] = getPluginTuple(
      plugin(el, "remain", pluginOldCoords, newCoords),
    )
    animation = new Animation(keyframes)
    animation.play()
  }
  const generation = nextGeneration(el)
  animations.set(el, animation)
  silenceFinished(animation)
  coords.set(el, newCoords)
  // Only the opt-in continuation path needs per-frame seam sampling; the
  // default FLIP path keeps its original observation/timing behavior.
  if (wantsContinuation) trackSeam(el)
  animation.addEventListener(
    "finish",
    () => {
      // A newer segment owns this element: its completion path (or the
      // interrupting cancel) is responsible for re-measuring. Never let a
      // stale finish callback overwrite the newer target rectangle.
      if (generations.get(el) !== generation) return
      clearSeam(el)
      updatePos(el, false)
      ended(el, "remain")
    },
    { once: true },
  )
}

/**
 * Adds the element with a transition.
 * @param el - Animates the element being added.
 */
function add(el: Element) {
  if (NEW in el) delete (el as any)[NEW]
  const newCoords = getCoords(el)
  coords.set(el, newCoords)
  const pluginOrOptions = getOptions(el)
  if (!isEnabled(el) || !allowed(el, "add")) return
  if (isOffscreen(el)) {
    // Skip entry animation if element is not visible in viewport
    observePosition(el)
    return
  }
  let animation: Animation
  if (typeof pluginOrOptions !== "function") {
    animation = (el as HTMLElement).animate(
      [
        { transform: "scale(.98)", opacity: 0 },
        { transform: "scale(0.98)", opacity: 0, offset: 0.5 },
        { transform: "scale(1)", opacity: 1 },
      ],
      {
        duration: (pluginOrOptions as AutoAnimateOptions).duration * 1.5,
        easing: "ease-in",
        // Hold the first (hidden) keyframe while waiting for a staggered start.
        delay: ((pluginOrOptions as AutoAnimateOptions).stagger ?? 0) * addIndex,
        fill: "backwards",
      },
    )
  } else {
    const [keyframes] = getPluginTuple(pluginOrOptions(el, "add", newCoords))
    animation = new Animation(keyframes)
    animation.play()
  }
  animations.set(el, animation)
  silenceFinished(animation)
  const generation = nextGeneration(el)
  animation.addEventListener(
    "finish",
    () => {
      if (generations.get(el) !== generation) return
      updatePos(el, false)
      ended(el, "add")
    },
    { once: true },
  )
}

/**
 * Clean up after removing an element from the dom.
 * @param el - Element being removed
 * @param styles - Optional styles that should be removed from the element.
 */
function cleanUp(el: Element, styles?: Partial<CSSStyleDeclaration>) {
  el.remove()
  coords.delete(el)
  siblings.delete(el)
  animations.delete(el)
  clearSeam(el)
  intersections.get(el)?.disconnect()
  intersections.delete(el)
  resize?.unobserve(el)
  stopPolling(el)
  setTimeout(() => {
    if (DEL in el) delete (el as any)[DEL]
    Object.defineProperty(el, NEW, { value: true, configurable: true })
    if (styles && (el instanceof HTMLElement || el instanceof SVGElement)) {
      for (const style in styles) {
        ;(el.style as any)[style as any] = ""
      }
    }
    unpinCells(el)
  }, 0)
}

/**
 * Table cells whose width was pinned while their row animates out:
 * [cell, original width, original box-sizing, pinned width]. Restored on
 * cleanup (only if still ours) so a re-inserted row lays out normally.
 */
const pinnedCells = new WeakMap<
  Element,
  Array<[HTMLElement, string, string, string]>
>()

/**
 * Where the first cell of a leaving row should be (page coordinates), used to
 * put the row back exactly.
 */
const rowAnchors = new WeakMap<Element, { left: number; top: number }>()

/**
 * A table row taken out of flow (position: absolute) loses its table layout:
 * its cells collapse to their content. Render the leaving row as its own
 * fixed-layout table with each cell pinned to its width instead.
 * @param el - The row being removed.
 * @param oldCoords - The row's coordinates before it was removed.
 * @param styleReset - The removal styles, extended in place.
 */
function preserveRowLayout(
  el: Element,
  oldCoords: Coordinates,
  styleReset: Partial<CSSStyleDeclaration>,
) {
  if (!(el instanceof HTMLElement) || getComputedStyle(el).display !== "table-row")
    return
  const table = el.closest("table")
  const tableStyles = table ? getComputedStyle(table) : null
  const cells = Array.from(el.children).filter(
    (cell): cell is HTMLElement => cell instanceof HTMLElement,
  )
  // Layout sizes (not getBoundingClientRect) so transformed tables aren't scaled twice.
  const widths = cells.map((cell) => cell.offsetWidth)
  if (cells[0]) {
    // The first cell's offset inside the row, applied to the row's pre-removal
    // position (the layout may already have shifted by now).
    const row = getCoords(el)
    const cell = getCoords(cells[0])
    rowAnchors.set(el, {
      left: oldCoords.left + cell.left - row.left,
      top: oldCoords.top + cell.top - row.top,
    })
  }
  pinnedCells.set(
    el,
    cells.map((cell, i) => {
      const entry: [HTMLElement, string, string, string] = [
        cell,
        cell.style.width,
        cell.style.boxSizing,
        `${widths[i]}px`,
      ]
      cell.style.boxSizing = "border-box"
      cell.style.width = `${widths[i]}px`
      return entry
    }),
  )
  styleReset.display = "table"
  styleReset.tableLayout = "fixed"
  if (tableStyles) {
    styleReset.borderCollapse = tableStyles.borderCollapse
    styleReset.borderSpacing = tableStyles.borderSpacing
    if (tableStyles.borderCollapse !== "collapse") {
      // The row is now its own table, so border-spacing also wraps its outer
      // edges: pull it back by that much and make room for the gaps.
      const [h, v = h] = tableStyles.borderSpacing.split(" ").map(raw)
      if (h || v) {
        styleReset.margin = `${-v}px ${-h}px`
        styleReset.width = `${
          widths.reduce((sum, w) => sum + w, 0) + h * (cells.length + 1)
        }px`
        styleReset.height = `${el.offsetHeight + 2 * v}px`
      }
    }
  }
}

/**
 * Restore pinned cell styles, leaving any the app changed in the meantime.
 */
function unpinCells(el: Element) {
  pinnedCells.get(el)?.forEach(([cell, width, boxSizing, pinned]) => {
    if (cell.style.width === pinned) {
      cell.style.width = width
      if (cell.style.boxSizing === "border-box") cell.style.boxSizing = boxSizing
    }
  })
  pinnedCells.delete(el)
}

/**
 * Browsers disagree on where an absolutely positioned table row lands relative
 * to its computed top/left (Firefox and border-spacing especially). For rows
 * (only), line the first cell back up with where it was.
 */
function correctDeletePosition(el: Element) {
  const anchor = rowAnchors.get(el)
  const firstCell = el.firstElementChild
  rowAnchors.delete(el)
  if (!(el instanceof HTMLElement) || !anchor || !firstCell) return
  const now = getCoords(firstCell)
  // Page pixels → CSS pixels inside a transformed (scaled) table.
  const scale = el.offsetWidth ? el.getBoundingClientRect().width / el.offsetWidth : 1
  const dx = Math.round((anchor.left - now.left) / (scale || 1))
  const dy = Math.round((anchor.top - now.top) / (scale || 1))
  if (dx) el.style.left = `${raw(el.style.left) + dx}px`
  if (dy) el.style.top = `${raw(el.style.top) + dy}px`
}

/**
 * Animates the removal of an element.
 * @param el - Element to remove
 */
function remove(el: Element) {
  if (!siblings.has(el) || !coords.has(el)) return

  const [prev, next] = siblings.get(el)!
  Object.defineProperty(el, DEL, { value: true, configurable: true })
  const finalX = window.scrollX
  const finalY = window.scrollY

  if (
    next &&
    (next.parentNode as any) &&
    (next.parentNode as any) instanceof Element
  ) {
    ;(next.parentNode as Element).insertBefore(el, next)
  } else if (prev && (prev.parentNode as any)) {
    ;(prev.parentNode as Element).appendChild(el)
  } else {
    getTarget(el)?.appendChild(el)
  }
  if (!isEnabled(el) || !allowed(el, "remove")) return cleanUp(el)

  const [top, left, width, height] = deletePosition(el)
  const optionsOrPlugin = getOptions(el)
  const oldCoords = coords.get(el)!
  if (finalX !== scrollX || finalY !== scrollY) {
    adjustScroll(el, finalX, finalY, optionsOrPlugin)
  }

  let animation: Animation
  let styleReset: Partial<CSSStyleDeclaration> = {
    position: "absolute",
    top: `${top}px`,
    left: `${left}px`,
    width: `${width}px`,
    height: `${height}px`,
    margin: "0",
    pointerEvents: "none",
    transformOrigin: "center",
    zIndex: "100",
  }

  if (!isPlugin(optionsOrPlugin)) {
    // Plugins own their removal styles, so rows are only adjusted here.
    preserveRowLayout(el, oldCoords, styleReset)
    Object.assign((el as HTMLElement).style, styleReset)
    correctDeletePosition(el)
    animation = (el as HTMLElement).animate(
      [
        {
          transform: "scale(1)",
          opacity: 1,
        },
        {
          transform: "scale(.98)",
          opacity: 0,
        },
      ],
      {
        duration: (optionsOrPlugin as AutoAnimateOptions).duration,
        easing: "ease-out",
      },
    )
  } else {
    const [keyframes, options] = getPluginTuple(
      (optionsOrPlugin as AutoAnimationPlugin)(el, "remove", oldCoords),
    )
    if (
      (options as AutoAnimationPluginOptions | undefined)?.styleReset !== false
    ) {
      styleReset =
        (options as AutoAnimationPluginOptions | undefined)?.styleReset ||
        styleReset
      Object.assign((el as HTMLElement).style, styleReset)
    }
    animation = new Animation(keyframes)
    animation.play()
  }
  animations.set(el, animation)
  silenceFinished(animation)
  animation.addEventListener(
    "finish",
    () => {
      // Read the options before cleanUp detaches the element from its parent.
      const opts = getOptions(el)
      cleanUp(el, styleReset)
      ended(el, "remove", opts)
    },
    { once: true },
  )
}

/**
 * If the element being removed is at the very bottom of the page, and the
 * the page was scrolled into a space being "made available" by the element
 * that was removed, the page scroll will have jumped up some amount. We need
 * to offset the jump by the amount that the page was "automatically" scrolled
 * up. We can do this by comparing the scroll position before and after the
 * element was removed, and then offsetting by that amount.
 *
 * @param el - The element being deleted
 * @param finalX - The final X scroll position
 * @param finalY - The final Y scroll position
 * @param optionsOrPlugin - The options or plugin
 * @returns
 */
function adjustScroll(
  el: Element,
  finalX: number,
  finalY: number,
  optionsOrPlugin: AutoAnimateOptions | AutoAnimationPlugin,
) {
  const scrollDeltaX = scrollX - finalX
  const scrollDeltaY = scrollY - finalY
  const scrollBefore = document.documentElement.style.scrollBehavior
  const scrollBehavior = getComputedStyle(root).scrollBehavior
  if (scrollBehavior === "smooth") {
    document.documentElement.style.scrollBehavior = "auto"
  }
  window.scrollTo(window.scrollX + scrollDeltaX, window.scrollY + scrollDeltaY)
  if (!(el as any).parentElement) return
  const parent = (el as HTMLElement).parentElement!
  let lastHeight = parent.clientHeight
  let lastWidth = parent.clientWidth
  const startScroll = performance.now()
  // Here we use a manual scroll animation to keep the element using the same
  // easing and timing as the parent’s scroll animation.
  function smoothScroll() {
    requestAnimationFrame(() => {
      if (!isPlugin(optionsOrPlugin)) {
        const deltaY = lastHeight - parent.clientHeight
        const deltaX = lastWidth - parent.clientWidth
        if (
          startScroll + (optionsOrPlugin as AutoAnimateOptions).duration >
          performance.now()
        ) {
          window.scrollTo({
            left: window.scrollX - (deltaX as number),
            top: window.scrollY - (deltaY as number),
          })
          lastHeight = parent.clientHeight
          lastWidth = parent.clientWidth
          smoothScroll()
        } else {
          document.documentElement.style.scrollBehavior = scrollBefore
        }
      }
    })
  }
  smoothScroll()
}

/**
 * Determines the position of the element being removed.
 * @param el - The element being deleted
 * @returns
 */
function deletePosition(
  el: Element,
): [top: number, left: number, width: number, height: number] {
  const oldCoords = coords.get(el)!
  const [width, , height] = getTransitionSizes(el, oldCoords, getCoords(el))

  let offsetParent: Element | null = (el as HTMLElement).parentElement
  while (
    offsetParent &&
    (getComputedStyle(offsetParent).position === "static" ||
      offsetParent instanceof HTMLBodyElement)
  ) {
    offsetParent = (offsetParent as HTMLElement).parentElement
  }
  if (!offsetParent) offsetParent = document.body
  const parentStyles = getComputedStyle(offsetParent)
  const parentCoords =
    !animations.has(el) || animations.get(el)?.playState === "finished"
      ? getCoords(offsetParent)
      : coords.get(offsetParent) ?? getCoords(offsetParent)

  const top =
    Math.round(oldCoords.top - parentCoords.top) -
    raw(parentStyles.borderTopWidth)
  const left =
    Math.round(oldCoords.left - parentCoords.left) -
    raw(parentStyles.borderLeftWidth)
  return [top, left, width, height]
}

export interface AutoAnimateOptions {
  /**
   * The time it takes to run a single sequence of animations in milliseconds.
   */
  duration: number
  /**
   * The type of easing to use.
   * Default: ease-in-out
   */
  easing: "linear" | "ease-in" | "ease-out" | "ease-in-out" | ({} & string)
  /**
   * Ignore a user’s "reduce motion" setting and enable animations. It is not
   * recommended to use this.
   */
  disrespectUserMotionPreference?: boolean
  /**
   * Turn individual animations off while keeping the defaults for the rest,
   * e.g. `{ remain: false }` when another library already moves items.
   * Default: all `true`.
   */
  animations?: Partial<Record<AutoAnimateAction, boolean>>
  /**
   * Milliseconds between the entry animations of elements added at the same
   * time (for example a list loading in), so they appear one after another.
   * Only affects `add`; plugins control their own timing. Default: 0
   */
  stagger?: number
  /**
   * Continue a layout (`remain`) animation from the rectangle the element
   * is actually displaying when another layout change interrupts it
   * mid-flight. Without this (the default), every new change restarts FLIP
   * from the last measured target coordinates, so an interrupted second
   * segment jumps back to the previous segment's origin or its target.
   *
   * With this enabled the next segment starts at the live on-screen
   * rectangle (position *and* size, within rounding), including when an
   * animated parent or a scrolling ancestor moved between the changes.
   * Parent displacement is read from the live rectangle and is never
   * applied to the child a second time.
   */
  continueLayout?: boolean
  /**
   * Called when an element's animation finishes (not when it is cancelled or
   * skipped). For `remove`, the element has already been taken out of the DOM.
   */
  onAnimationEnd?: (el: Element, action: AutoAnimateAction) => void
}

/**
 * The kinds of animation AutoAnimate runs.
 */
export type AutoAnimateAction = "add" | "remove" | "remain"

/**
 * A custom plugin config object
 */
export interface AutoAnimationPluginOptions {
  // provide your own css styles or disable style reset
  styleReset: CSSStyleDeclaration | false
}

/**
 * A custom plugin that determines what the effects to run
 */
export interface AutoAnimationPlugin {
  <T extends "add" | "remove" | "remain">(
    el: Element,
    action: T,
    newCoordinates?: T extends "add" | "remain" | "remove"
      ? Coordinates
      : undefined,
    oldCoordinates?: T extends "remain" ? Coordinates : undefined,
  ): KeyframeEffect | [KeyframeEffect, AutoAnimationPluginOptions]
  /**
   * Opt into continuation-aware coordinate delivery for this plugin. When
   * `true` and a `remain` animation is interrupted mid-flight while the
   * parent configuration has continuation enabled, the plugin's `remain`
   * call receives the element's live seam rectangle (expressed in the same
   * scroll-adjusted coordinate convention as the usual old coordinates) as
   * its old-coordinates argument. Plugins that derive their FLIP offset from
   * those coordinates continue seamlessly. A plugin that ignores the
   * coordinates (or returns fixed keyframes) cannot continue and simply
   * falls back to its standard restart, which always ends at the correct
   * target without any stuck state.
   */
  continueLayout?: boolean
}

/**
 * A function that automatically adds animation effects to itself and its
 * immediate children. Specifically it adds effects for adding, moving, and
 * removing DOM elements.
 * @param el - An HTML or SVG parent element to add animations to.
 * @param config - An optional object of options.
 */
export default function autoAnimate(
  el: HTMLElement | SVGElement,
  config: Partial<AutoAnimateOptions> | AutoAnimationPlugin = {},
): AnimationController {
  if (supportedBrowser && resize) {
    const mediaQuery = window.matchMedia("(prefers-reduced-motion: reduce)")
    const isDisabledDueToReduceMotion =
      mediaQuery.matches &&
      !isPlugin(config) &&
      !(config as Partial<AutoAnimateOptions>).disrespectUserMotionPreference
    if (!isDisabledDueToReduceMotion) {
      enabled.add(el)
      if (getComputedStyle(el).position === "static") {
        Object.assign(el.style, { position: "relative" })
      }
      forEach(el, updatePos, poll, (element) => resize?.observe(element))
      if (isPlugin(config)) {
        options.set(el, config as AutoAnimationPlugin)
      } else {
        options.set(el, {
          duration: 250,
          easing: "ease-in-out",
          ...(config as Partial<AutoAnimateOptions>),
        })
      }
      if (!mutationObservers.has(el)) {
        const mo = new MutationObserver(handleMutations)
        mo.observe(el, { childList: true })
        mutationObservers.set(el, mo)
      }
      parents.add(el)
    }
  }
  return Object.freeze({
    parent: el,
    enable: () => {
      enabled.add(el)
    },
    disable: () => {
      enabled.delete(el)
      // Cancel any in-flight animations and pending timers for immediate effect
      forEach(el, (node) => {
        const a = animations.get(node)
        try {
          if (DEL in node) a?.finish()
          else a?.cancel()
        } catch {}
        animations.delete(node)
        // Invalidate any segment completion callback still queued and drop
        // the per-frame seam sampler so no observation task can resume
        // animation after disable.
        generations.set(node, (generations.get(node) ?? 0) + 1)
        clearSeam(node)
        const d = debounces.get(node)
        if (d) clearTimeout(d)
        debounces.delete(node)
        stopPolling(node)
      })
    },
    isEnabled: () => enabled.has(el),
    destroy: () => {
      enabled.delete(el)
      parents.delete(el)
      options.delete(el)
      const mo = mutationObservers.get(el)
      mo?.disconnect()
      mutationObservers.delete(el)
      forEach(el, (node) => {
        // unobserve resize
        resize?.unobserve(node)
        const a = animations.get(node)
        try {
          if (DEL in node) a?.finish()
          else a?.cancel()
        } catch {}
        animations.delete(node)
        // Disconnect observers
        const io = intersections.get(node)
        io?.disconnect()
        intersections.delete(node)
        // Clear continuation sampling and invalidate stale finish callbacks
        generations.set(node, (generations.get(node) ?? 0) + 1)
        clearSeam(node)
        // clear intervals and debounces
        stopPolling(node)
        const d = debounces.get(node)
        if (d) clearTimeout(d)
        debounces.delete(node)
        // clear state
        coords.delete(node)
        siblings.delete(node)
      })
    },
  })
}

// Also provide a named export for environments expecting it
export { autoAnimate }

/**
 * The vue directive.
 */
export const vAutoAnimate = {
  mounted: (
    el: HTMLElement | SVGElement,
    binding: {
      value: Partial<AutoAnimateOptions> | AutoAnimationPlugin | undefined
    },
  ) => {
    const ctl = autoAnimate(el, binding.value || {})
    Object.defineProperty(el, "__aa_ctl", { value: ctl, configurable: true })
  },
  unmounted: (el: HTMLElement | SVGElement) => {
    const ctl = (el as any)["__aa_ctl"] as AnimationController | undefined
    ctl?.destroy?.()
    try {
      delete (el as any)["__aa_ctl"]
    } catch {}
  },
  getSSRProps: () => ({}),
}
