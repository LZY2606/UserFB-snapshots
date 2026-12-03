// The programming goals of Split.js are to deliver readable, understandable and
// maintainable code, while at the same time manually optimizing for tiny minified file size,
// browser compatibility without additional requirements
// and very few assumptions about the user's page layout.
const global = typeof window !== 'undefined' ? window : null
const ssr = global === null
const document = !ssr ? global.document : undefined

// Save a couple long function names that are used frequently.
// This optimization saves around 400 bytes.
const addEventListener = 'addEventListener'
const removeEventListener = 'removeEventListener'
const getBoundingClientRect = 'getBoundingClientRect'
const gutterStartDragging = '_a'
const aGutterSize = '_b'
const bGutterSize = '_c'
const HORIZONTAL = 'horizontal'
const NOOP = () => false

// Helper function determines which prefixes of CSS calc we need.
// We only need to do this once on startup, when this anonymous function is called.
//
// Tests -webkit, -moz and -o prefixes. Modified from StackOverflow:
// http://stackoverflow.com/questions/16625140/js-feature-detection-to-detect-the-usage-of-webkit-calc-over-calc/16625167#16625167
const calc = ssr
    ? 'calc'
    : `${['', '-webkit-', '-moz-', '-o-']
          .filter(prefix => {
              const el = document.createElement('div')
              el.style.cssText = `width:${prefix}calc(9px)`

              return !!el.style.length
          })
          .shift()}calc`

// Helper function checks if its argument is a string-like type
const isString = v => typeof v === 'string' || v instanceof String

// Helper function allows elements and string selectors to be used
// interchangeably. In either case an element is returned. This allows us to
// do `Split([elem1, elem2])` as well as `Split(['#id1', '#id2'])`.
const elementOrSelector = el => {
    if (isString(el)) {
        const ele = document.querySelector(el)
        if (!ele) {
            throw new Error(`Selector ${el} did not match a DOM element`)
        }
        return ele
    }

    return el
}

// Helper function gets a property from the properties object, with a default fallback
const getOption = (options, propName, def) => {
    const value = options[propName]
    if (value !== undefined) {
        return value
    }
    return def
}

const getGutterSize = (gutterSize, isFirst, isLast, gutterAlign) => {
    if (isFirst) {
        if (gutterAlign === 'end') {
            return 0
        }
        if (gutterAlign === 'center') {
            return gutterSize / 2
        }
    } else if (isLast) {
        if (gutterAlign === 'start') {
            return 0
        }
        if (gutterAlign === 'center') {
            return gutterSize / 2
        }
    }

    return gutterSize
}

// Default options
const defaultGutterFn = (i, gutterDirection) => {
    const gut = document.createElement('div')
    gut.className = `gutter gutter-${gutterDirection}`
    return gut
}

const defaultElementStyleFn = (dim, size, gutSize) => {
    const style = {}

    if (!isString(size)) {
        style[dim] = `${calc}(${size}% - ${gutSize}px)`
    } else {
        style[dim] = size
    }

    return style
}

const defaultGutterStyleFn = (dim, gutSize) => ({ [dim]: `${gutSize}px` })

// The main function to initialize a split. Split.js thinks about each pair
// of elements as an independant pair. Dragging the gutter between two elements
// only changes the dimensions of elements in that pair. This is key to understanding
// how the following functions operate, since each function is bound to a pair.
//
// A pair object is shaped like this:
//
// {
//     a: DOM element,
//     b: DOM element,
//     aMin: Number,
//     bMin: Number,
//     dragging: Boolean,
//     parent: DOM element,
//     direction: 'horizontal' | 'vertical'
// }
//
// The basic sequence:
//
// 1. Set defaults to something sane. `options` doesn't have to be passed at all.
// 2. Initialize a bunch of strings based on the direction we're splitting.
//    A lot of the behavior in the rest of the library is paramatized down to
//    rely on CSS strings and classes.
// 3. Define the dragging helper functions, and a few helpers to go with them.
// 4. Loop through the elements while pairing them off. Every pair gets an
//    `pair` object and a gutter.
// 5. Actually size the pair elements, insert gutters and attach event listeners.
const Split = (idsOption, options = {}) => {
    if (ssr) return {}

    let ids = idsOption
    let dimension
    let clientAxis
    let position
    let positionEnd
    let clientSize
    let elements

    // Allow HTMLCollection to be used as an argument when supported
    if (Array.from) {
        ids = Array.from(ids)
    }

    // All DOM elements in the split should have a common parent. We can grab
    // the first elements parent and hope users read the docs because the
    // behavior will be whacky otherwise.
    const firstElement = elementOrSelector(ids[0])
    const parent = firstElement.parentNode
    const parentStyle = getComputedStyle ? getComputedStyle(parent) : null
    const parentFlexDirection = parentStyle ? parentStyle.flexDirection : null

    // Set default options.sizes to equal percentages of the parent element.
    let sizes = getOption(options, 'sizes') || ids.map(() => 100 / ids.length)

    // Standardize minSize and maxSize to an array if it isn't already.
    // This allows minSize and maxSize to be passed as a number.
    const minSize = getOption(options, 'minSize', 100)
    const minSizes = Array.isArray(minSize) ? minSize : ids.map(() => minSize)
    const maxSize = getOption(options, 'maxSize', Infinity)
    const maxSizes = Array.isArray(maxSize) ? maxSize : ids.map(() => maxSize)

    // Get other options
    const expandToMin = getOption(options, 'expandToMin', false)
    const gutterSize = getOption(options, 'gutterSize', 10)
    const gutterAlign = getOption(options, 'gutterAlign', 'center')
    const snapOffset = getOption(options, 'snapOffset', 30)
    const snapOffsets = Array.isArray(snapOffset) ? snapOffset : ids.map(() => snapOffset)
    const dragInterval = getOption(options, 'dragInterval', 1)
    const direction = getOption(options, 'direction', HORIZONTAL)

    // Stable pane ids, used to save and restore layouts and to reference
    // panes in `collapsePriority`. Falls back to the element id, then the
    // element index.
    const paneIds = getOption(options, 'paneIds', null)

    // Which panes may be collapsed automatically when the container is too
    // small to fit every minimum size. Accepts a boolean or an array.
    const collapsible = getOption(options, 'collapsible', false)
    const collapsibles = Array.isArray(collapsible)
        ? collapsible
        : ids.map(() => collapsible)
    const hasCollapsiblePanes = collapsibles.some(Boolean)

    // Explicit priority order (pane ids) used when collapsing panes to fit
    // the available space. Ids listed first are collapsed first.
    const collapsePriority = getOption(options, 'collapsePriority', [])
    const cursor = getOption(
        options,
        'cursor',
        direction === HORIZONTAL ? 'col-resize' : 'row-resize',
    )
    const gutter = getOption(options, 'gutter', defaultGutterFn)
    const elementStyle = getOption(
        options,
        'elementStyle',
        defaultElementStyleFn,
    )
    const gutterStyle = getOption(options, 'gutterStyle', defaultGutterStyleFn)

    // 2. Initialize a bunch of strings based on the direction we're splitting.
    // A lot of the behavior in the rest of the library is paramatized down to
    // rely on CSS strings and classes.
    if (direction === HORIZONTAL) {
        dimension = 'width'
        clientAxis = 'clientX'
        position = 'left'
        positionEnd = 'right'
        clientSize = 'clientWidth'
    } else if (direction === 'vertical') {
        dimension = 'height'
        clientAxis = 'clientY'
        position = 'top'
        positionEnd = 'bottom'
        clientSize = 'clientHeight'
    }

    // 3. Define the dragging helper functions, and a few helpers to go with them.
    // Each helper is bound to a pair object that contains its metadata. This
    // also makes it easy to store references to listeners that that will be
    // added and removed.
    //
    // Even though there are no other functions contained in them, aliasing
    // this to self saves 50 bytes or so since it's used so frequently.
    //
    // The pair object saves metadata like dragging state, position and
    // event listener references.

    function setElementSize(el, size, gutSize, i) {
        // Split.js allows setting sizes via numbers (ideally), or if you must,
        // by string, like '300px'. This is less than ideal, because it breaks
        // the fluid layout that `calc(% - px)` provides. You're on your own if you do that,
        // make sure you calculate the gutter size by hand.
        const style = elementStyle(dimension, size, gutSize, i)

        Object.keys(style).forEach(prop => {
            // eslint-disable-next-line no-param-reassign
            el.style[prop] = style[prop]
        })
    }

    function setGutterSize(gutterElement, gutSize, i) {
        const style = gutterStyle(dimension, gutSize, i)

        Object.keys(style).forEach(prop => {
            // eslint-disable-next-line no-param-reassign
            gutterElement.style[prop] = style[prop]
        })
    }

    function getSizes() {
        return elements.map(element => element.size)
    }

    // Supports touch events, but not multitouch, so only the first
    // finger `touches[0]` is counted.
    function getMousePosition(e) {
        if ('touches' in e) return e.touches[0][clientAxis]
        return e[clientAxis]
    }

    // Minimum size of element `i` in pixels. `minSize` option values may be
    // functions, which are evaluated every time the constraint layout runs.
    // This lets a nested split feed its inner minimum size into the outer
    // split, so inner minimums participate in the outer allocation.
    function minSizeAt(i) {
        const minSizeOption = minSizes[i]
        if (typeof minSizeOption === 'function') {
            return minSizeOption() || 0
        }

        // After initialization, element.minSize may have been reduced to the
        // computed size when the element was smaller than its minimum.
        return elements ? elements[i].minSize : minSizeOption
    }

    function elementGutterSize(i, n) {
        return getGutterSize(gutterSize, i === 0, i === n - 1, gutterAlign)
    }

    // Actually adjust the size of elements `a` and `b` to `offset` while dragging.
    // calc is used to allow calc(percentage + gutterpx) on the whole split instance,
    // which allows the viewport to be resized without additional logic.
    // Element a's size is the same as offset. b's size is total size - a size.
    // Both sizes are calculated from the initial parent percentage,
    // then the gutter size is subtracted.
    function adjust(offset) {
        const a = elements[this.a]
        const b = elements[this.b]
        const percentage = a.size + b.size

        a.size = (offset / this.size) * percentage
        b.size = percentage - (offset / this.size) * percentage

        // Keep the pre-collapse ratios current for expanded panes. Collapsed
        // panes keep the ratio they had when they were collapsed, so dragging
        // other gutters can't overwrite it.
        if (!a.collapsed && !a.autoCollapsed) a.expandedSize = a.size
        if (!b.collapsed && !b.autoCollapsed) b.expandedSize = b.size

        setElementSize(a.element, a.size, this[aGutterSize], a.i)
        setElementSize(b.element, b.size, this[bGutterSize], b.i)
    }

    // drag, where all the magic happens. The logic is really quite simple:
    //
    // 1. Ignore if the pair is not dragging.
    // 2. Get the offset of the event.
    // 3. Snap offset to min if within snappable range (within min + snapOffset).
    // 4. Actually adjust each element in the pair to offset.
    //
    // ---------------------------------------------------------------------
    // |    | <- a.minSize               ||              b.minSize -> |    |
    // |    |  | <- this.snapOffset      ||     this.snapOffset -> |  |    |
    // |    |  |                         ||                        |  |    |
    // |    |  |                         ||                        |  |    |
    // ---------------------------------------------------------------------
    // | <- this.start                                        this.size -> |
    function drag(e) {
        let offset
        const a = elements[this.a]
        const b = elements[this.b]

        if (!this.dragging) return

        // Get the offset of the event from the first side of the
        // pair `this.start`. Then offset by the initial position of the
        // mouse compared to the gutter size.
        offset =
            getMousePosition(e) -
            this.start +
            (this[aGutterSize] - this.dragOffset)

        if (dragInterval > 1) {
            offset = Math.round(offset / dragInterval) * dragInterval
        }

        // Effective minimums, evaluated live so that nested splits (function
        // minSize values) participate in the constraint while dragging.
        const aMin = minSizeAt(this.a)
        const bMin = minSizeAt(this.b)

        // If within snapOffset of min or max, set offset to min or max.
        // snapOffset buffers a.minSize and b.minSize, so logic is opposite for both.
        // Include the appropriate gutter sizes to prevent overflows.
        if (offset <= aMin + a.snapOffset + this[aGutterSize]) {
            offset = aMin + this[aGutterSize]
        } else if (
            offset >=
            this.size - (bMin + b.snapOffset + this[bGutterSize])
        ) {
            offset = this.size - (bMin + this[bGutterSize])
        }

        if (offset >= a.maxSize - a.snapOffset + this[aGutterSize]) {
            offset = a.maxSize + this[aGutterSize]
        } else if (
            offset <=
            this.size - (b.maxSize - b.snapOffset + this[bGutterSize])
        ) {
            offset = this.size - (b.maxSize + this[bGutterSize])
        }

        // Hard clamps: never drag below zero or past a minimum, even if the
        // container was resized in the middle of the drag and the cached
        // pair size no longer matches the layout.
        const minOffset = Math.max(aMin, 0) + this[aGutterSize]
        const maxOffset = this.size - (Math.max(bMin, 0) + this[bGutterSize])

        if (maxOffset < minOffset) {
            offset = minOffset
        } else if (offset < minOffset) {
            offset = minOffset
        } else if (offset > maxOffset) {
            offset = maxOffset
        }

        // Actually adjust the size.
        adjust.call(this, offset)

        // Dragging a collapsed pane open revives it.
        if (a.size > 0 && (a.collapsed || a.autoCollapsed)) {
            a.collapsed = false
            a.autoCollapsed = false
        }
        if (b.size > 0 && (b.collapsed || b.autoCollapsed)) {
            b.collapsed = false
            b.autoCollapsed = false
        }

        // Call the drag callback continously. Don't do anything too intensive
        // in this callback.
        getOption(options, 'onDrag', NOOP)(getSizes())
    }

    // Cache some important sizes when drag starts, so we don't have to do that
    // continously:
    //
    // `size`: The total size of the pair. First + second + first gutter + second gutter.
    // `start`: The leading side of the first element.
    //
    // ------------------------------------------------
    // |      aGutterSize -> |||                      |
    // |                     |||                      |
    // |                     |||                      |
    // |                     ||| <- bGutterSize       |
    // ------------------------------------------------
    // | <- start                             size -> |
    function calculateSizes() {
        // Figure out the parent size minus padding.
        const a = elements[this.a].element
        const b = elements[this.b].element

        const aBounds = a[getBoundingClientRect]()
        const bBounds = b[getBoundingClientRect]()

        this.size =
            aBounds[dimension] +
            bBounds[dimension] +
            this[aGutterSize] +
            this[bGutterSize]
        this.start = aBounds[position]
        this.end = aBounds[positionEnd]
    }

    function innerSize(element) {
        // Return nothing if getComputedStyle is not supported (< IE9)
        // Or if parent element has no layout yet
        if (!getComputedStyle) return null

        const computedStyle = getComputedStyle(element)

        if (!computedStyle) return null

        let size = element[clientSize]

        if (size === 0) return null

        if (direction === HORIZONTAL) {
            size -=
                parseFloat(computedStyle.paddingLeft) +
                parseFloat(computedStyle.paddingRight)
        } else {
            size -=
                parseFloat(computedStyle.paddingTop) +
                parseFloat(computedStyle.paddingBottom)
        }

        return size
    }

    // The shared constraint solver. Every path that changes sizes (mouse
    // drags, touch drags, setSizes, collapse/expand and window relayouts)
    // funnels through here. Given desired percentages, per-pane minimum
    // percentages and a set of pinned panes (auto-collapsed panes pinned at
    // 0, user-collapsed panes pinned at their collapsed size), it returns
    // percentages that sum to exactly 100, never drop below a minimum
    // (unless the minimums alone exceed the available space, in which case
    // the minimums are scaled down proportionally) and never go negative.
    // Surplus or missing space is distributed proportionally, so the
    // relative ratios of the visible panes are preserved.
    function fitSizes(sizesToFit, minPercentages, pinned) {
        const isPinned = i => pinned[i] !== null && pinned[i] !== undefined

        const free = []
        const result = sizesToFit.map((size, i) => {
            if (isPinned(i)) {
                return Math.max(pinned[i], 0)
            }
            free.push(i)
            return Math.max(size, minPercentages[i], 0)
        })

        let pinnedSum = 0
        result.forEach((size, i) => {
            if (isPinned(i)) pinnedSum += size
        })

        if (free.length === 0) {
            // Everything is pinned. Scale the pins so no space is lost.
            if (pinnedSum > 0) {
                return result.map(size => (size / pinnedSum) * 100)
            }
            return result
        }

        const available = 100 - pinnedSum
        if (available <= 0) {
            // The pins consume all space (or more): free panes get nothing
            // and the pins are scaled down to fit.
            free.forEach(i => {
                // eslint-disable-next-line no-param-reassign
                result[i] = 0
            })
            if (pinnedSum > 100) {
                result.forEach((size, i) => {
                    if (isPinned(i)) {
                        // eslint-disable-next-line no-param-reassign
                        result[i] = (size / pinnedSum) * 100
                    }
                })
            }
            return result
        }

        const totalMin = free.reduce(
            (total, i) => total + minPercentages[i],
            0,
        )

        if (totalMin >= available) {
            // The minimums alone do not fit: scale them down proportionally.
            // This only happens when every collapsible pane is already
            // collapsed and the container is smaller than the remaining
            // minimums.
            free.forEach(i => {
                // eslint-disable-next-line no-param-reassign
                result[i] = (minPercentages[i] / totalMin) * available
            })
            return result
        }

        // Panes sitting at (or below) their minimum are fixed in place.
        // Everything else is scaled proportionally to fill the remaining
        // space. Panes pushed below their minimum by the scaling are fixed
        // and the process repeats. This terminates in at most n iterations.
        const fixed = sizesToFit.map(
            (size, i) => isPinned(i) || size <= minPercentages[i],
        )

        for (let iteration = 0; iteration <= free.length; iteration += 1) {
            let fixedSum = 0
            let freeSum = 0
            result.forEach((size, i) => {
                if (fixed[i]) {
                    fixedSum += size
                } else {
                    freeSum += size
                }
            })

            if (freeSum <= 0) {
                // Every pane is fixed at its minimum but the minimums do not
                // add up to the available space: distribute proportionally
                // to the minimums.
                free.forEach(i => {
                    // eslint-disable-next-line no-param-reassign
                    result[i] =
                        totalMin > 0
                            ? (minPercentages[i] / totalMin) * available
                            : available / free.length
                })
                return result
            }

            const scale = (100 - fixedSum) / freeSum
            let changed = false
            free.forEach(i => {
                if (!fixed[i]) {
                    // eslint-disable-next-line no-param-reassign
                    result[i] *= scale
                    if (result[i] < minPercentages[i]) {
                        // eslint-disable-next-line no-param-reassign
                        result[i] = minPercentages[i]
                        fixed[i] = true
                        changed = true
                    }
                }
            })

            if (!changed) {
                return result
            }
        }

        return result
    }

    // Applies the shared constraint solver to a full set of sizes, using the
    // live container size to convert pixel minimums into percentages.
    function constrainSizes(sizesToConstrain, pinnedOption) {
        // CSS value sizes (like '150px') are passed through untouched, as
        // before. Constraint solving only applies to numeric percentages.
        if (sizesToConstrain.some(isString)) {
            return sizesToConstrain
        }

        const n = sizesToConstrain.length
        const pinned = sizesToConstrain.map((size, i) => {
            if (
                pinnedOption &&
                pinnedOption[i] !== null &&
                pinnedOption[i] !== undefined
            ) {
                return Math.max(pinnedOption[i], 0)
            }
            return elements && elements[i].autoCollapsed ? 0 : null
        })
        const clamped = sizesToConstrain.map((size, i) =>
            pinned[i] !== null ? pinned[i] : Math.max(size, 0),
        )

        // Without layout information there is nothing to constrain against.
        const parentSize = innerSize(parent)
        if (parentSize === null || !(parentSize > 0)) {
            return clamped
        }

        const minPercentages = clamped.map((size, i) =>
            pinned[i] !== null
                ? 0
                : ((minSizeAt(i) + elementGutterSize(i, n)) / parentSize) *
                  100,
        )

        return fitSizes(clamped, minPercentages, pinned)
    }

    // Writes a full set of sizes to the elements and their styles. This is
    // the single exit point of the constraint process: every full-layout
    // size change ends here. Unless updateExpanded is false, expanded panes
    // also record their size as the ratio to return to after a collapse.
    function applySizes(sizesToApply, updateExpanded) {
        const n = elements.length
        elements.forEach((element, i) => {
            // eslint-disable-next-line no-param-reassign
            element.size = sizesToApply[i]

            // Track the last expanded size, so collapsed panes remember the
            // ratio they had before collapsing. Collapsed panes never update
            // this, so dragging other gutters can't overwrite it. Automatic
            // relayouts pass updateExpanded = false, so space reclaimed from
            // (or returned to) auto-collapsed panes doesn't count either.
            if (
                updateExpanded !== false &&
                typeof sizesToApply[i] === 'number' &&
                !element.collapsed &&
                !element.autoCollapsed
            ) {
                // eslint-disable-next-line no-param-reassign
                element.expandedSize = sizesToApply[i]
            }

            setElementSize(
                element.element,
                sizesToApply[i],
                elementGutterSize(i, n),
                i,
            )
        })
    }

    // stopDragging is very similar to startDragging in reverse.
    function stopDragging() {
        const self = this
        const a = elements[self.a].element
        const b = elements[self.b].element

        if (self.dragging) {
            getOption(options, 'onDragEnd', NOOP)(getSizes())
        }

        self.dragging = false

        // Remove the stored event listeners. This is why we store them.
        global[removeEventListener]('mouseup', self.stop)
        global[removeEventListener]('touchend', self.stop)
        global[removeEventListener]('touchcancel', self.stop)
        global[removeEventListener]('mousemove', self.move)
        global[removeEventListener]('touchmove', self.move)

        // Clear bound function references
        self.stop = null
        self.move = null

        a[removeEventListener]('selectstart', NOOP)
        a[removeEventListener]('dragstart', NOOP)
        b[removeEventListener]('selectstart', NOOP)
        b[removeEventListener]('dragstart', NOOP)

        a.style.userSelect = ''
        a.style.webkitUserSelect = ''
        a.style.MozUserSelect = ''
        a.style.pointerEvents = ''

        b.style.userSelect = ''
        b.style.webkitUserSelect = ''
        b.style.MozUserSelect = ''
        b.style.pointerEvents = ''

        self.gutter.style.cursor = ''
        self.parent.style.cursor = ''
        document.body.style.cursor = ''
    }

    // startDragging calls `calculateSizes` to store the inital size in the pair object.
    // It also adds event listeners for mouse/touch events,
    // and prevents selection while dragging so avoid the selecting text.
    function startDragging(e) {
        // Right-clicking can't start dragging.
        if ('button' in e && e.button !== 0) {
            return
        }

        // Alias frequently used variables to save space. 200 bytes.
        const self = this
        const a = elements[self.a].element
        const b = elements[self.b].element

        // Call the onDragStart callback.
        if (!self.dragging) {
            getOption(options, 'onDragStart', NOOP)(getSizes())
        }

        // Don't actually drag the element. We emulate that in the drag function.
        e.preventDefault()

        // Set the dragging property of the pair object.
        self.dragging = true

        // Create two event listeners bound to the same pair object and store
        // them in the pair object.
        self.move = drag.bind(self)
        self.stop = stopDragging.bind(self)

        // All the binding. `window` gets the stop events in case we drag out of the elements.
        global[addEventListener]('mouseup', self.stop)
        global[addEventListener]('touchend', self.stop)
        global[addEventListener]('touchcancel', self.stop)
        global[addEventListener]('mousemove', self.move)
        global[addEventListener]('touchmove', self.move)

        // Disable selection. Disable!
        a[addEventListener]('selectstart', NOOP)
        a[addEventListener]('dragstart', NOOP)
        b[addEventListener]('selectstart', NOOP)
        b[addEventListener]('dragstart', NOOP)

        a.style.userSelect = 'none'
        a.style.webkitUserSelect = 'none'
        a.style.MozUserSelect = 'none'
        a.style.pointerEvents = 'none'

        b.style.userSelect = 'none'
        b.style.webkitUserSelect = 'none'
        b.style.MozUserSelect = 'none'
        b.style.pointerEvents = 'none'

        // Set the cursor at multiple levels
        self.gutter.style.cursor = cursor
        self.parent.style.cursor = cursor
        document.body.style.cursor = cursor

        // Cache the initial sizes of the pair.
        calculateSizes.call(self)

        // Determine the position of the mouse compared to the gutter
        self.dragOffset = getMousePosition(e) - self.end
    }

    // adjust sizes to ensure percentage is within min size and gutter.
    sizes = constrainSizes(sizes)

    // 5. Create pair and element objects. Each pair has an index reference to
    // elements `a` and `b` of the pair (first and second elements).
    // Loop through the elements while pairing them off. Every pair gets a
    // `pair` object and a gutter.
    //
    // Basic logic:
    //
    // - Starting with the second element `i > 0`, create `pair` objects with
    //   `a = i - 1` and `b = i`
    // - Set gutter sizes based on the _pair_ being first/last. The first and last
    //   pair have gutterSize / 2, since they only have one half gutter, and not two.
    // - Create gutter elements and add event listeners.
    // - Set the size of the elements, minus the gutter sizes.
    //
    // -----------------------------------------------------------------------
    // |     i=0     |         i=1         |        i=2       |      i=3     |
    // |             |                     |                  |              |
    // |           pair 0                pair 1             pair 2           |
    // |             |                     |                  |              |
    // -----------------------------------------------------------------------
    const pairs = []
    elements = ids.map((id, i) => {
        // Create the element object.
        const domElement = elementOrSelector(id)
        const element = {
            element: domElement,
            size: sizes[i],
            minSize: minSizeAt(i),
            maxSize: maxSizes[i],
            snapOffset: snapOffsets[i],
            // Stable id used by saveLayout/restoreLayout/collapsePriority.
            paneId:
                paneIds && paneIds[i] !== undefined
                    ? paneIds[i]
                    : domElement.id || `pane-${i}`,
            // Set by collapse(): collapsed by the user, stays collapsed when
            // the container grows again.
            collapsed: false,
            // Set by relayout(): collapsed because the container ran out of
            // space, restored automatically when the space is back.
            autoCollapsed: false,
            // The ratio this pane had before it was collapsed.
            expandedSize: sizes[i],
            i,
        }

        let pair

        if (i > 0) {
            // Create the pair object with its metadata.
            pair = {
                a: i - 1,
                b: i,
                dragging: false,
                direction,
                parent,
            }

            pair[aGutterSize] = getGutterSize(
                gutterSize,
                i - 1 === 0,
                false,
                gutterAlign,
            )
            pair[bGutterSize] = getGutterSize(
                gutterSize,
                false,
                i === ids.length - 1,
                gutterAlign,
            )

            // if the parent has a reverse flex-direction, switch the pair elements.
            if (
                parentFlexDirection === 'row-reverse' ||
                parentFlexDirection === 'column-reverse'
            ) {
                const temp = pair.a
                pair.a = pair.b
                pair.b = temp
            }
        }

        // Determine the size of the current element. IE8 is supported by
        // staticly assigning sizes without draggable gutters. Assigns a string
        // to `size`.
        //
        // Create gutter elements for each pair.
        if (i > 0) {
            const gutterElement = gutter(i, direction, element.element)
            setGutterSize(gutterElement, gutterSize, i)

            // Save bound event listener for removal later
            pair[gutterStartDragging] = startDragging.bind(pair)

            // Attach bound event listener
            gutterElement[addEventListener](
                'mousedown',
                pair[gutterStartDragging],
            )
            gutterElement[addEventListener](
                'touchstart',
                pair[gutterStartDragging],
            )

            parent.insertBefore(gutterElement, element.element)

            pair.gutter = gutterElement
        }

        setElementSize(
            element.element,
            element.size,
            getGutterSize(
                gutterSize,
                i === 0,
                i === ids.length - 1,
                gutterAlign,
            ),
            i,
        )

        // After the first iteration, and we have a pair object, append it to the
        // list of pairs.
        if (i > 0) {
            pairs.push(pair)
        }

        return element
    })

    function adjustToMin(element) {
        const isLast = element.i === pairs.length
        const pair = isLast ? pairs[element.i - 1] : pairs[element.i]

        calculateSizes.call(pair)

        const elementMinSize = minSizeAt(element.i)
        const size = isLast
            ? pair.size - elementMinSize - pair[bGutterSize]
            : elementMinSize + pair[aGutterSize]

        adjust.call(pair, size)
    }

    elements.forEach(element => {
        const computedSize = element.element[getBoundingClientRect]()[dimension]

        if (computedSize < element.minSize) {
            if (expandToMin) {
                adjustToMin(element)
            } else {
                // eslint-disable-next-line no-param-reassign
                element.minSize = computedSize
            }
        }
    })

    function setSizes(newSizes) {
        applySizes(constrainSizes(newSizes))
    }

    // Order in which collapsible panes are automatically collapsed: explicit
    // `collapsePriority` pane ids first, then any remaining collapsible panes
    // in document order.
    const priorityOrder = {}
    collapsePriority.forEach((paneId, order) => {
        priorityOrder[paneId] = order
    })
    const collapseOrder = elements
        .map((element, i) => i)
        .sort((x, y) => {
            const px = priorityOrder[elements[x].paneId]
            const py = priorityOrder[elements[y].paneId]
            if (px !== undefined && py !== undefined) return px - py
            if (px !== undefined) return -1
            if (py !== undefined) return 1
            return x - y
        })

    // Re-evaluates the constraint layout against the current container size.
    // Collapses collapsible panes (in priority order) when the minimum sizes
    // no longer fit, restores panes that were auto-collapsed once the space
    // is back, and redistributes the remaining space across the visible
    // panes in proportion to their current ratios.
    function relayout() {
        const parentSize = innerSize(parent)
        if (parentSize === null || !(parentSize > 0)) {
            return
        }

        const n = elements.length
        const minPixels = i =>
            elements[i].autoCollapsed
                ? 0
                : minSizeAt(i) + elementGutterSize(i, n)

        const totalMinPixels = () =>
            elements.reduce((total, element, i) => total + minPixels(i), 0)
        const visibleCount = () =>
            elements.filter(element => !element.autoCollapsed).length

        // Collapse phase: not enough space for every minimum. Collapse
        // collapsible panes in priority order until the rest fits. Never
        // collapse the last visible pane.
        let guard = n
        while (totalMinPixels() > parentSize && visibleCount() > 1 && guard > 0) {
            guard -= 1

            let next = -1
            for (let k = 0; k < collapseOrder.length; k += 1) {
                const i = collapseOrder[k]
                if (
                    collapsibles[i] &&
                    !elements[i].autoCollapsed &&
                    !elements[i].collapsed
                ) {
                    next = i
                    break
                }
            }
            if (next === -1) break

            // The pre-collapse ratio is already stored in expandedSize and
            // is not touched again while the pane is collapsed.
            elements[next].autoCollapsed = true
            elements[next].size = 0
        }

        // Restore phase: only panes that were collapsed because of a space
        // shortage are restored, lowest priority first, and only while their
        // minimum fits again. Panes the user collapsed stay as they are.
        let restored = false
        for (let k = collapseOrder.length - 1; k >= 0; k -= 1) {
            const i = collapseOrder[k]
            const element = elements[i]

            if (
                element.autoCollapsed &&
                totalMinPixels() + minSizeAt(i) + elementGutterSize(i, n) <=
                    parentSize
            ) {
                element.autoCollapsed = false
                element.collapsed = false
                element.size = element.expandedSize
                restored = true
            }
        }

        // When panes come back, every expanded pane returns to the ratio it
        // had before the space shortage, so a shrink/grow cycle recovers the
        // original layout.
        if (restored) {
            elements.forEach(element => {
                if (!element.collapsed && !element.autoCollapsed) {
                    // eslint-disable-next-line no-param-reassign
                    element.size = element.expandedSize
                }
            })
        }

        // User-collapsed panes are pinned at their collapsed size, so they
        // stay collapsed no matter how the container grows.
        const pinned = elements.map((element, i) => {
            if (element.autoCollapsed) {
                return 0
            }
            if (element.collapsed) {
                const minPercentage =
                    ((minSizeAt(i) + elementGutterSize(i, n)) / parentSize) *
                    100
                // eslint-disable-next-line no-param-reassign
                element.size = minPercentage
                return minPercentage
            }
            return null
        })

        // Redistribute the total space across the visible panes, keeping
        // their current ratios and respecting every minimum. The automatic
        // redistribution doesn't overwrite the tracked expanded ratios.
        applySizes(constrainSizes(getSizes(), pinned), false)
    }

    // Serializes the current layout keyed by stable pane id. Collapsed panes
    // are saved with the ratio they had before collapsing, so a later
    // restore brings them back at their expanded size.
    function saveLayout() {
        return {
            panes: elements.map(element => ({
                id: element.paneId,
                size: element.size,
                collapsed: element.collapsed || element.autoCollapsed,
                autoCollapsed: element.autoCollapsed,
                expandedSize: element.expandedSize,
            })),
        }
    }

    // Restores a layout saved with saveLayout(). Panes are matched by pane
    // id: panes missing from the snapshot keep their current size, snapshot
    // entries without a matching pane are dropped, and the surviving panes
    // keep their relative ratios as the sizes are normalized to the total.
    function restoreLayout(layout) {
        if (!layout || !layout.panes) {
            return
        }

        const saved = {}
        layout.panes.forEach(pane => {
            saved[pane.id] = pane
        })

        const targets = elements.map(element => {
            const pane = saved[element.paneId]
            if (!pane) {
                // New pane, not present in the snapshot: keep its size.
                return element.size
            }

            /* eslint-disable no-param-reassign */
            element.collapsed = !!pane.collapsed && !pane.autoCollapsed
            element.autoCollapsed = !!pane.autoCollapsed
            if (typeof pane.expandedSize === 'number') {
                element.expandedSize = pane.expandedSize
            }
            /* eslint-enable no-param-reassign */

            if (element.autoCollapsed) {
                return 0
            }
            return typeof pane.size === 'number' ? pane.size : element.size
        })

        // Never restore to a state with no visible panes.
        if (elements.every(element => element.autoCollapsed)) {
            elements[0].autoCollapsed = false
            elements[0].collapsed = false
            targets[0] = elements[0].expandedSize
        }

        applySizes(constrainSizes(targets))

        // Make sure the restored layout satisfies the current constraints.
        relayout()
    }

    // Recompute cached pair sizes if the container is resized in the middle
    // of a drag, so drags never produce negative sizes or lose track of the
    // total space. Then re-run the constraint layout when collapsible panes
    // are in play.
    function onWindowResize() {
        pairs.forEach(pair => {
            if (pair.dragging) {
                calculateSizes.call(pair)
            }
        })

        if (hasCollapsiblePanes) {
            relayout()
        }
    }

    global[addEventListener]('resize', onWindowResize)

    function destroy(preserveStyles, preserveGutter) {
        global[removeEventListener]('resize', onWindowResize)

        pairs.forEach(pair => {
            if (preserveGutter !== true) {
                pair.parent.removeChild(pair.gutter)
            } else {
                pair.gutter[removeEventListener](
                    'mousedown',
                    pair[gutterStartDragging],
                )
                pair.gutter[removeEventListener](
                    'touchstart',
                    pair[gutterStartDragging],
                )
            }

            if (preserveStyles !== true) {
                const style = elementStyle(
                    dimension,
                    pair.a.size,
                    pair[aGutterSize],
                )

                Object.keys(style).forEach(prop => {
                    elements[pair.a].element.style[prop] = ''
                    elements[pair.b].element.style[prop] = ''
                })
            }
        })
    }

    return {
        setSizes,
        getSizes,
        collapse(i) {
            const element = elements[i]

            // Record the collapsed state before shrinking, so the pre-
            // collapse ratio in expandedSize is preserved.
            element.collapsed = true
            adjustToMin(element)

            // Re-run the constraint layout so the collapsed pane is pinned
            // at its minimum and the space is redistributed.
            if (hasCollapsiblePanes) {
                relayout()
            }
        },
        expand(i) {
            const element = elements[i]

            element.collapsed = false
            element.autoCollapsed = false

            // Pin the pane at the ratio it had before collapsing, the other
            // panes give up space proportionally.
            const targets = getSizes()
            const pinned = targets.map(() => null)
            targets[i] = element.expandedSize
            pinned[i] = element.expandedSize
            applySizes(constrainSizes(targets, pinned))
        },
        saveLayout,
        restoreLayout,
        relayout,
        getMinSizes() {
            return elements.map((element, i) => minSizeAt(i))
        },
        // Total minimum size of this split in pixels, including gutters.
        // Feed this into an outer split's minSize (as a function) so inner
        // minimums participate in the outer allocation.
        getTotalMinSize() {
            return (
                elements.reduce(
                    (total, element, i) => total + minSizeAt(i),
                    0,
                ) +
                gutterSize * (elements.length - 1)
            )
        },
        destroy,
        parent,
        pairs,
    }
}

export default Split
