/**
 * Automated tests for the constraint layout features of Split.js:
 *
 *  - saveLayout/restoreLayout keyed by stable pane ids
 *  - pre-collapse ratios that survive drags of other gutters
 *  - priority ordered auto-collapse when the container shrinks and
 *    automatic restore when it grows again
 *  - nested splits whose inner minimum size participates in the outer
 *    allocation (function minSize + getTotalMinSize)
 *  - mouse drags, touch drags and setSizes sharing the constraint process
 *  - container resizes in the middle of a drag
 *
 * Runs in plain Node with jsdom, no browser required:
 *
 *     node packages/splitjs/test/constraints.test.cjs
 */
/* eslint-disable global-require, import/no-dynamic-require, no-console, no-underscore-dangle */
const assert = require('assert')
const fs = require('fs')
const path = require('path')

let JSDOM
try {
    // jsdom installed in the repo (npm install --no-save jsdom)
    ;({ JSDOM } = require('jsdom'))
} catch (e) {
    // jsdom provided by the task runtime tooling
    ;({ JSDOM } = require(path.join(
        __dirname,
        '..',
        '..',
        '..',
        '.runtime-tools',
        'node_modules',
        'jsdom',
    )))
}

// Load the ESM source as CJS. The module has no imports and a single
// default export, so a textual transform is enough.
const source = fs
    .readFileSync(path.join(__dirname, '..', 'src', 'split.js'), 'utf8')
    .replace('export default Split', 'module.exports = Split')

function loadSplit() {
    const module_ = { exports: {} }
    // eslint-disable-next-line no-new-func
    new Function('module', 'exports', 'require', source)(
        module_,
        module_.exports,
        require,
    )
    return module_.exports
}

// --- layout simulation -----------------------------------------------------
// jsdom does not lay out elements, so container sizes and bounding rects are
// simulated. Pane rects are derived from the calc(% - px) styles Split.js
// writes, which keeps the simulation honest: the tests observe the same
// styles a browser would lay out.

function childSize(child, dimension, total) {
    const style = child.style[dimension] || ''
    const match = /calc\(([-\d.]+)%\s*-\s*([\d.]+)px\)/.exec(style)
    if (match) {
        return (parseFloat(match[1]) / 100) * total - parseFloat(match[2])
    }
    if (style.endsWith('px')) {
        return parseFloat(style)
    }
    return 0
}

function makeRectFor(container, dimension) {
    const clientProp = dimension === 'width' ? 'clientWidth' : 'clientHeight'
    const positionProp = dimension === 'width' ? 'left' : 'top'
    const positionEndProp = dimension === 'width' ? 'right' : 'bottom'

    return el => {
        const total = container[clientProp]
        let position = 0
        let size = 0

        Array.from(container.children).some(child => {
            const sizeOfChild = childSize(child, dimension, total)
            if (child === el) {
                size = sizeOfChild
                return true
            }
            position += sizeOfChild
            return false
        })

        const rect = {
            width: 0,
            height: 0,
            left: 0,
            top: 0,
            right: 0,
            bottom: 0,
        }
        rect[dimension] = size
        rect[positionProp] = position
        rect[positionEndProp] = position + size
        return rect
    }
}

function createEnv() {
    const dom = new JSDOM('<!doctype html><html><body></body></html>', {
        url: 'https://example.test/',
        pretendToBeVisual: true,
    })
    const { window } = dom

    global.window = window
    global.document = window.document
    global.getComputedStyle = window.getComputedStyle.bind(window)

    const Split = loadSplit()
    return { window, Split }
}

// Builds a container with `paneIds` panes and a simulated container size.
function setup(Split, window, options) {
    const {
        paneIds,
        size = 900,
        direction = 'horizontal',
        splitOptions = {},
    } = options
    const dimension = direction === 'horizontal' ? 'width' : 'height'
    const clientProp = dimension === 'width' ? 'clientWidth' : 'clientHeight'

    const { document } = window
    document.body.innerHTML = ''

    const container = document.createElement('div')
    container.style.padding = '0px'
    document.body.appendChild(container)

    let containerSize = size
    Object.defineProperty(container, clientProp, {
        configurable: true,
        get: () => containerSize,
    })

    const panes = paneIds.map(id => {
        const el = document.createElement('div')
        el.id = id
        container.appendChild(el)
        return el
    })

    const rectFor = makeRectFor(container, dimension)
    panes.forEach(pane => {
        // eslint-disable-next-line no-param-reassign
        pane.getBoundingClientRect = () => rectFor(pane)
    })

    const split = Split(panes, { direction, ...splitOptions })

    return {
        container,
        panes,
        split,
        resize(newSize) {
            containerSize = newSize
            window.dispatchEvent(new window.Event('resize'))
        },
    }
}

// --- event helpers ---------------------------------------------------------

function mouseEvent(window, type, position, direction) {
    return new window.MouseEvent(type, {
        bubbles: true,
        cancelable: true,
        button: 0,
        clientX: direction === 'horizontal' ? position : 0,
        clientY: direction === 'horizontal' ? 0 : position,
    })
}

function touchEvent(window, type, position, direction) {
    const event = new window.Event(type, {
        bubbles: true,
        cancelable: true,
    })
    event.touches = [
        {
            clientX: direction === 'horizontal' ? position : 0,
            clientY: direction === 'horizontal' ? 0 : position,
        },
    ]
    return event
}

function dragWith(window, gutter, type, from, to, direction, during) {
    const eventFor =
        type === 'touch'
            ? (...args) => touchEvent(window, ...args)
            : (...args) => mouseEvent(window, ...args)

    gutter.dispatchEvent(
        eventFor(type === 'touch' ? 'touchstart' : 'mousedown', from, direction),
    )
    if (during) during()
    window.dispatchEvent(
        eventFor(type === 'touch' ? 'touchmove' : 'mousemove', to, direction),
    )
    window.dispatchEvent(
        new window.Event(type === 'touch' ? 'touchend' : 'mouseup'),
    )
}

// --- assertions ------------------------------------------------------------

function sum(sizes) {
    return sizes.reduce((total, size) => total + size, 0)
}

function expectValidLayout(split, message) {
    const sizes = split.getSizes()
    sizes.forEach(size => {
        assert.ok(
            size >= 0,
            `${message}: no negative sizes (got ${JSON.stringify(sizes)})`,
        )
    })
    assert.ok(
        Math.abs(sum(sizes) - 100) < 1e-6,
        `${message}: sizes sum to 100 (got ${JSON.stringify(sizes)})`,
    )
}

function expectCloseTo(actual, expected, message) {
    assert.ok(
        Math.abs(actual - expected) < 0.5,
        `${message}: expected ~${expected}, got ${actual}`,
    )
}

// --- tests -----------------------------------------------------------------

const tests = []
function test(name, fn) {
    tests.push({ name, fn })
}

test('legacy two-pane usage is unchanged', () => {
    const { Split, window } = createEnv()
    const { split, panes } = setup(Split, window, {
        paneIds: ['a', 'b'],
        size: 800,
    })

    assert.strictEqual(panes[0].style.width, 'calc(50% - 5px)')
    assert.strictEqual(panes[1].style.width, 'calc(50% - 5px)')
    assert.deepStrictEqual(split.getSizes(), [50, 50])

    split.setSizes([70, 30])
    assert.deepStrictEqual(split.getSizes(), [70, 30])
    assert.strictEqual(panes[0].style.width, 'calc(70% - 5px)')

    split.collapse(0)
    expectCloseTo(
        panes[0].getBoundingClientRect().width,
        100,
        'collapse goes to minSize',
    )
    split.destroy()
})

test('saveLayout/restoreLayout round-trips sizes by stable pane id', () => {
    const { Split, window } = createEnv()
    const { split } = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: { sizes: [30, 40, 30], minSize: 50 },
    })

    split.setSizes([20, 50, 30])
    const layout = split.saveLayout()

    assert.deepStrictEqual(
        layout.panes.map(pane => pane.id),
        ['left', 'center', 'right'],
    )

    split.setSizes([10, 10, 80])
    split.restoreLayout(layout)

    const sizes = split.getSizes()
    expectCloseTo(sizes[0], 20, 'restored left')
    expectCloseTo(sizes[1], 50, 'restored center')
    expectCloseTo(sizes[2], 30, 'restored right')
    split.destroy()
})

test('collapsed panes keep their pre-collapse ratio when other gutters move', () => {
    const { Split, window } = createEnv()
    const { split } = setup(Split, window, {
        paneIds: ['one', 'two', 'three', 'four'],
        size: 1000,
        splitOptions: { sizes: [25, 25, 25, 25], minSize: 50 },
    })

    split.collapse(1) // user collapse of pane 'two'
    const before = split.saveLayout()
    const expandedBefore = before.panes[1].expandedSize
    expectCloseTo(expandedBefore, 25, 'ratio before collapsing')
    assert.strictEqual(before.panes[1].collapsed, true)

    // Drag the gutter between panes three and four: pane two is untouched.
    const { gutter } = split.pairs[2]
    dragWith(window, gutter, 'mouse', 775, 700, 'horizontal')

    const after = split.saveLayout()
    expectCloseTo(
        after.panes[1].expandedSize,
        expandedBefore,
        'pre-collapse ratio is not overwritten by dragging other gutters',
    )
    assert.strictEqual(after.panes[1].collapsed, true)
    expectValidLayout(split, 'after dragging another gutter')
    split.destroy()
})

test('auto-collapse follows explicit priority when the container shrinks', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: {
            sizes: [34, 33, 33],
            minSize: [200, 200, 200],
            collapsible: true,
            collapsePriority: ['right', 'center', 'left'],
        },
    })
    const { split } = env

    // total min = 3 * 200 + 2 * 10 gutters = 620 <= 900: nothing collapsed
    expectValidLayout(split, 'initial')

    // 500px: only two minimums fit, 'right' collapses first
    env.resize(500)
    let sizes = split.getSizes()
    assert.strictEqual(sizes[2], 0, 'right collapsed first')
    assert.ok(sizes[0] > 0 && sizes[1] > 0, 'left and center visible')
    expectValidLayout(split, 'at 500px')

    // 300px: only one minimum fits, 'center' collapses next
    env.resize(300)
    sizes = split.getSizes()
    assert.strictEqual(sizes[1], 0, 'center collapsed second')
    assert.strictEqual(sizes[2], 0, 'right still collapsed')
    assert.ok(sizes[0] > 0, 'left still visible')
    expectValidLayout(split, 'at 300px')

    // 100px: below even one minimum, the last visible pane is never
    // auto-collapsed and sizes stay non-negative
    env.resize(100)
    sizes = split.getSizes()
    assert.ok(sizes[0] > 0, 'last visible pane is never collapsed')
    expectValidLayout(split, 'at 100px')
    split.destroy()
})

test('growing the container restores only space-collapsed panes', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: {
            sizes: [34, 33, 33],
            minSize: [200, 200, 200],
            collapsible: true,
            collapsePriority: ['right', 'center', 'left'],
        },
    })
    const { split } = env

    // Shrink until 'right' is auto-collapsed by the space shortage.
    env.resize(500)
    let sizes = split.getSizes()
    assert.strictEqual(sizes[2], 0, 'right auto-collapsed')

    // The user collapses 'center' manually.
    split.collapse(1)

    // Grow back: 'right' is restored, 'center' stays collapsed.
    env.resize(900)
    sizes = split.getSizes()
    assert.ok(sizes[2] > 0, 'auto-collapsed pane restored')

    const layout = split.saveLayout()
    assert.strictEqual(
        layout.panes[1].collapsed,
        true,
        'user-collapsed pane stays collapsed',
    )
    assert.strictEqual(layout.panes[1].autoCollapsed, false)
    expectCloseTo(
        sizes[1],
        ((200 + 10) / 900) * 100,
        'user-collapsed pane stays at its collapsed size',
    )
    // The restored panes share the remaining space in their original ratio.
    expectCloseTo(sizes[2] / sizes[0], 33 / 34, 'restored ratio')
    expectValidLayout(split, 'after growing back')
    split.destroy()
})

test('continuous shrink and expand keeps invariants at every step', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 1000,
        splitOptions: {
            sizes: [30, 40, 30],
            minSize: [150, 200, 150],
            collapsible: [true, false, true],
            collapsePriority: ['right', 'left'],
        },
    })
    const { split } = env

    const sequence = [1000, 800, 600, 450, 380, 300, 420, 550, 700, 1000]
    sequence.forEach(width => {
        env.resize(width)
        expectValidLayout(split, `at ${width}px`)
    })

    // Fully grown again: both auto-collapsible panes are restored.
    const sizes = split.getSizes()
    assert.ok(sizes[0] > 0 && sizes[1] > 0 && sizes[2] > 0, 'all restored')
    expectCloseTo(sizes[0], 30, 'left ratio restored')
    expectCloseTo(sizes[1], 40, 'center ratio restored')
    expectCloseTo(sizes[2], 30, 'right ratio restored')
    split.destroy()
})

test('setSizes shares the constraint process', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['a', 'b', 'c'],
        size: 800,
        splitOptions: { minSize: [100, 100, 100] },
    })
    const { split } = env

    // Below-minimum requests are raised to the minimum and the remaining
    // space is taken proportionally from the other panes. The middle pane
    // carries two half gutters, so its minimum percentage is larger.
    split.setSizes([5, 5, 90])
    let sizes = split.getSizes()
    expectCloseTo(sizes[0], ((100 + 5) / 800) * 100, 'first pane at min')
    expectCloseTo(sizes[1], ((100 + 10) / 800) * 100, 'second pane at min')
    expectValidLayout(split, 'after clamping setSizes')

    // Over-constrained container: minimums are scaled proportionally,
    // never negative, never losing the total.
    env.resize(200)
    split.setSizes([34, 33, 33])
    sizes = split.getSizes()
    expectValidLayout(split, 'over-constrained setSizes')
    split.destroy()
})

test('mouse drag shares the constraint process', () => {
    const { Split, window } = createEnv()
    const { split } = setup(Split, window, {
        paneIds: ['a', 'b'],
        size: 800,
        splitOptions: { minSize: [100, 100], snapOffset: 0 },
    })

    const { gutter } = split.pairs[0]
    // Try to drag the gutter past the left minimum.
    dragWith(window, gutter, 'mouse', 400, 10, 'horizontal')

    const sizes = split.getSizes()
    expectCloseTo(sizes[0], ((100 + 5) / 800) * 100, 'clamped to min')
    expectValidLayout(split, 'after mouse drag')
    split.destroy()
})

test('touch drag shares the constraint process', () => {
    const { Split, window } = createEnv()
    const { split } = setup(Split, window, {
        paneIds: ['a', 'b'],
        size: 800,
        splitOptions: { minSize: [100, 100], snapOffset: 0 },
    })

    const { gutter } = split.pairs[0]
    // Try to drag the gutter past the right minimum with a touch.
    dragWith(window, gutter, 'touch', 400, 790, 'horizontal')

    const sizes = split.getSizes()
    expectCloseTo(sizes[1], ((100 + 5) / 800) * 100, 'clamped to min')
    expectValidLayout(split, 'after touch drag')
    split.destroy()
})

test('resizing the container mid-drag produces no negative sizes', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['a', 'b'],
        size: 800,
        splitOptions: { minSize: [100, 100], snapOffset: 0 },
    })
    const { split } = env

    const { gutter } = split.pairs[0]
    gutter.dispatchEvent(mouseEvent(window, 'mousedown', 400, 'horizontal'))

    // Shrink the container while the drag is in progress.
    env.resize(300)

    window.dispatchEvent(mouseEvent(window, 'mousemove', 290, 'horizontal'))
    window.dispatchEvent(new window.Event('mouseup'))

    expectValidLayout(split, 'after mid-drag resize')
    const sizes = split.getSizes()
    assert.ok(sizes[0] >= 0 && sizes[1] >= 0, 'no negative sizes')
    split.destroy()
})

test('inner split minimums participate in the outer allocation', () => {
    const { Split, window } = createEnv()
    const { document } = window
    document.body.innerHTML = ''

    // Outer container with three columns.
    const container = document.createElement('div')
    container.style.padding = '0px'
    document.body.appendChild(container)

    let width = 1000
    Object.defineProperty(container, 'clientWidth', {
        configurable: true,
        get: () => width,
    })

    const left = document.createElement('div')
    left.id = 'left'
    const center = document.createElement('div')
    center.id = 'center'
    const right = document.createElement('div')
    right.id = 'right'
    container.appendChild(left)
    container.appendChild(center)
    container.appendChild(right)

    // Inner vertical split inside the center column.
    center.style.padding = '0px'
    const height = 600
    Object.defineProperty(center, 'clientHeight', {
        configurable: true,
        get: () => height,
    })
    const top = document.createElement('div')
    top.id = 'editor'
    const bottom = document.createElement('div')
    bottom.id = 'preview'
    center.appendChild(top)
    center.appendChild(bottom)

    const innerRectFor = makeRectFor(center, 'height')
    top.getBoundingClientRect = () => innerRectFor(top)
    bottom.getBoundingClientRect = () => innerRectFor(bottom)

    const inner = Split([top, bottom], {
        direction: 'vertical',
        sizes: [60, 40],
        minSize: [80, 80],
    })

    // The inner split's total minimum (80 + 80 + 10 gutter = 170) feeds the
    // outer split as a live function.
    assert.strictEqual(inner.getTotalMinSize(), 170)

    let minEvaluations = 0
    const outerRectFor = makeRectFor(container, 'width')
    left.getBoundingClientRect = () => outerRectFor(left)
    center.getBoundingClientRect = () => outerRectFor(center)
    right.getBoundingClientRect = () => outerRectFor(right)

    const outer = Split([left, center, right], {
        sizes: [25, 50, 25],
        minSize: [
            100,
            () => {
                minEvaluations += 1
                return inner.getTotalMinSize()
            },
            100,
        ],
        collapsible: [true, false, true],
        collapsePriority: ['right', 'left'],
    })

    // total min = 100 + 170 + 100 + 20 gutters = 390 <= 1000: all visible
    expectValidLayout(outer, 'nested initial')

    // 380px < 390px: 'right' collapses, driven by the inner minimum.
    width = 380
    window.dispatchEvent(new window.Event('resize'))
    let sizes = outer.getSizes()
    assert.strictEqual(sizes[2], 0, 'right collapsed using inner minimum')
    assert.ok(minEvaluations > 0, 'function minSize evaluated live')
    expectValidLayout(outer, 'nested at 380px')

    // 280px: 'left' collapses too, center (inner split) keeps its space.
    width = 280
    window.dispatchEvent(new window.Event('resize'))
    sizes = outer.getSizes()
    assert.strictEqual(sizes[0], 0, 'left collapsed second')
    assert.ok(sizes[1] > 0, 'inner split still visible')
    expectValidLayout(outer, 'nested at 280px')

    // Grow back: both side panes are restored.
    width = 1000
    window.dispatchEvent(new window.Event('resize'))
    sizes = outer.getSizes()
    assert.ok(sizes[0] > 0 && sizes[2] > 0, 'side panes restored')
    expectValidLayout(outer, 'nested restored')

    inner.destroy()
    outer.destroy()
})

test('restoreLayout keeps surviving ratios when panes were deleted', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: { sizes: [20, 50, 30], minSize: 10 },
    })

    const layout = env.split.saveLayout()
    env.split.destroy()

    // Recreate without 'center'.
    const env2 = setup(Split, window, {
        paneIds: ['left', 'right'],
        size: 900,
        splitOptions: { minSize: 10 },
    })
    env2.split.restoreLayout(layout)

    const sizes = env2.split.getSizes()
    // 20:30 ratio between the survivors is preserved.
    expectCloseTo(sizes[0], 40, 'left keeps relative ratio')
    expectCloseTo(sizes[1], 60, 'right keeps relative ratio')
    expectValidLayout(env2.split, 'after restoring with a deleted pane')
    env2.split.destroy()
})

test('restoreLayout keeps surviving ratios when panes were added', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: { sizes: [20, 50, 30], minSize: 10 },
    })

    const layout = env.split.saveLayout()
    env.split.destroy()

    // Recreate with an extra pane.
    const env2 = setup(Split, window, {
        paneIds: ['left', 'center', 'right', 'extra'],
        size: 900,
        splitOptions: { sizes: [25, 25, 25, 25], minSize: 10 },
    })
    env2.split.restoreLayout(layout)

    const sizes = env2.split.getSizes()
    // The surviving panes keep their 20:50:30 relative ratios.
    expectCloseTo(sizes[1] / sizes[0], 50 / 20, 'center/left ratio')
    expectCloseTo(sizes[2] / sizes[0], 30 / 20, 'right/left ratio')
    expectValidLayout(env2.split, 'after restoring with an added pane')
    env2.split.destroy()
})

test('restoreLayout restores collapsed state and expanded size', () => {
    const { Split, window } = createEnv()
    const env = setup(Split, window, {
        paneIds: ['left', 'center', 'right'],
        size: 900,
        splitOptions: { sizes: [30, 40, 30], minSize: 50 },
    })
    const { split } = env

    split.collapse(2)
    const layout = split.saveLayout()
    assert.strictEqual(layout.panes[2].collapsed, true)
    expectCloseTo(layout.panes[2].expandedSize, 30, 'pre-collapse ratio saved')

    split.expand(2)
    split.setSizes([10, 10, 80])
    split.restoreLayout(layout)

    const sizes = split.getSizes()
    assert.ok(sizes[2] < 30, 'right is collapsed again after restore')

    split.expand(2)
    expectCloseTo(
        split.getSizes()[2],
        30,
        'expand brings back the pre-collapse ratio',
    )
    expectValidLayout(split, 'after expand')
    split.destroy()
})

// --- runner ----------------------------------------------------------------

let failures = 0
tests.forEach(({ name, fn }) => {
    try {
        fn()
        console.log(`ok - ${name}`)
    } catch (error) {
        failures += 1
        console.error(`not ok - ${name}`)
        console.error(error)
    }
})

console.log(`${tests.length - failures}/${tests.length} tests passed`)
if (failures > 0) {
    process.exit(1)
}
