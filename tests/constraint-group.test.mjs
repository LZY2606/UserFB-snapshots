import assert from 'node:assert/strict'
import {setup} from '../task_support/dom.mjs'

const load = () => import('../packages/split-grid/src/index.js')

const columns = element =>
    element.style['grid-template-columns']
        .trim()
        .split(/\s+/)
        .map(value => parseFloat(value))

const setupGrids = markup => setup(markup)

const makeEvent = (window, type, props = {}) => {
    const event = new window.Event(type, {bubbles: true, cancelable: true})
    for (const [key, value] of Object.entries(props)) {
        Object.defineProperty(event, key, {value, configurable: true})
    }
    return event
}

const mouse = (window, type, x, target = window) => {
    const event = makeEvent(window, type, {clientX: x, clientY: 0, button: 0})
    if (target === window) window.dispatchEvent(event)
    else target.dispatchEvent(event)
    return event
}

const touch = (window, type, x, target = window) => {
    const event = makeEvent(window, type, {
        touches: [{clientX: x, clientY: 0}],
        changedTouches: [{clientX: x, clientY: 0}],
    })
    if (target === window) window.dispatchEvent(event)
    else target.dispatchEvent(event)
    return event
}

// Outer grid: 180 / gutter 10 / 180 / gutter 10 / 180.
// Inner grid lives in the parent range [2, 4] (content track 2, gutter 3,
// content track 4). Its own columns are 180 / gutter 10 / 180.
const buildExample = () => {
    const markup =
        '<div id="outer">' +
        '<div id="outer-a"></div><div id="outer-g1"></div>' +
        '<div id="outer-b"><div id="inner">' +
        '<div id="inner-a"></div><div id="inner-g1"></div><div id="inner-b"></div>' +
        '</div></div>' +
        '<div id="outer-g2"></div><div id="outer-c"></div>' +
        '</div>'
    const env = setupGrids(markup)
    const {document, rect} = env
    const outer = document.querySelector('#outer')
    const inner = document.querySelector('#inner')
    const outerG1 = document.querySelector('#outer-g1')
    const outerG2 = document.querySelector('#outer-g2')
    const innerG1 = document.querySelector('#inner-g1')

    outer.style['grid-template-columns'] = '180px 10px 180px 10px 180px'
    outer.style['grid-column-gap'] = '0px'
    inner.style['grid-template-columns'] = '180px 10px 180px'
    inner.style['grid-column-gap'] = '0px'

    rect(outer, 0, 0, 560, 560)
    rect(inner, 190, 0, 370, 370)
    rect(outerG1, 180, 0, 10, 560)
    rect(outerG2, 370, 0, 10, 560)
    rect(innerG1, 180, 0, 10, 370)

    return {env, outer, inner, outerG1, outerG2, innerG1}
}

const exampleRecords = ({outer, inner, outerG1, outerG2, innerG1}) => ({
    outer,
    inner,
    outerG1,
    outerG2,
    innerG1,
    records: [
        {
            grid: outer,
            gutters: [1, 3],
            constraints: [
                {start: 0, end: 2, min: 330},
                {start: 2, end: 4, min: 350},
            ],
        },
        {
            grid: inner,
            gutters: [1],
            constraints: [
                {start: 0, end: 0, min: 160, max: 180},
                {start: 2, end: 2, min: 160, max: 180},
            ],
            parent: {grid: outer, start: 2, end: 4},
        },
    ],
})

const buildChained = () => {
    const markup =
        '<div id="top">' +
        '<div id="top-a"></div><div id="top-g1"></div>' +
        '<div id="top-b"><div id="mid">' +
        '<div id="mid-a"></div><div id="mid-g1"></div>' +
        '<div id="mid-b"><div id="bot">' +
        '<div id="bot-a"></div><div id="bot-g1"></div><div id="bot-b"></div>' +
        '</div></div>' +
        '</div></div>' +
        '</div>'
    const env = setupGrids(markup)
    const {document, rect} = env
    const top = document.querySelector('#top')
    const mid = document.querySelector('#mid')
    const bot = document.querySelector('#bot')
    const topG1 = document.querySelector('#top-g1')
    const midG1 = document.querySelector('#mid-g1')
    const botG1 = document.querySelector('#bot-g1')

    top.style['grid-template-columns'] = '180px 10px 180px'
    top.style['grid-column-gap'] = '0px'
    mid.style['grid-template-columns'] = '85px 10px 85px'
    mid.style['grid-column-gap'] = '0px'
    bot.style['grid-template-columns'] = '37px 10px 38px'
    bot.style['grid-column-gap'] = '0px'

    rect(top, 0, 0, 370, 500)
    rect(mid, 190, 0, 180, 400)
    rect(bot, 97, 0, 85, 300)
    rect(topG1, 180, 0, 10, 500)
    rect(midG1, 85, 0, 10, 400)
    rect(botG1, 37, 0, 10, 300)

    return {env, top, mid, bot, topG1, midG1, botG1}
}

const chainedRecords = ({top, mid, bot}) => [
    {grid: top, gutters: [1], constraints: [{start: 0, end: 0, min: 60}]},
    {
        grid: mid,
        gutters: [1],
        constraints: [{start: 0, end: 0, min: 50, max: 120}],
        parent: {grid: top, start: 2, end: 2},
    },
    {
        grid: bot,
        gutters: [1],
        constraints: [
            {start: 0, end: 0, min: 20, max: 60},
            {start: 2, end: 2, min: 20, max: 60},
        ],
        parent: {grid: mid, start: 2, end: 2},
    },
]

const cases = [
    {
        name: 'example drag to 260 and back to 140',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 260)
            check(columns(outer), [200, 10, 170, 10, 170])
            check(columns(inner), [170, 10, 170])

            mouse(env.window, 'mousemove', 140)
            check(columns(outer), [180, 10, 180, 10, 180])
            check(columns(inner), [180, 10, 180])

            mouse(env.window, 'mouseup', 140)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'onDrag sees every nested grid after each move',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const drags = []
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
                onDrag(direction, track, style) {
                    drags.push({
                        style,
                        inner: inner.style['grid-template-columns'],
                    })
                },
            })

            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 260)
            const first = drags[drags.length - 1]
            check(first.style, '200px 10px 170px 10px 170px')
            check(first.inner, '170px 10px 170px')

            mouse(env.window, 'mousemove', 300)
            const second = drags[drags.length - 1]
            check(second.style, '200px 10px 170px 10px 170px')
            check(second.inner, '170px 10px 170px')

            mouse(env.window, 'mouseup', 300)
            check(drags.length, 2)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'overlapping ranges clamp consistently for both outer gutters',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const outerG2 = env.document.querySelector('#outer-g2')
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2,
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                    {track: 3, element: outerG2, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            // Drag the right gutter left. The pin lands on the [2,4] minimum
            // boundary: content tracks 1 and 2 settle at 140/220 because both
            // want to move back toward their 180 press size and the inner
            // grid would otherwise have to leave 180.
            mouse(env.window, 'mousedown', 370, outerG2)
            mouse(env.window, 'mousemove', 290)
            check(columns(outer), [180, 10, 140, 10, 220])
            check(columns(inner), [180, 10, 180])

            // Past the hard limit, both grids stop together.
            mouse(env.window, 'mousemove', 100)
            check(columns(outer), [180, 10, 140, 10, 220])
            check(columns(inner), [180, 10, 180])

            mouse(env.window, 'mouseup', 100)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'three level nesting keeps parent and child widths equal',
        async run(check) {
            const {env, top, mid, bot, topG1} = buildChained()
            const {createConstraintGroup, default: Split} = await load()
            const group = createConstraintGroup(chainedRecords({top, mid, bot}))
            const split = Split({
                columnGutters: [
                    {track: 1, element: topG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            mouse(env.window, 'mousedown', 180, topG1)
            mouse(env.window, 'mousemove', 100)

            const topColumns = columns(top)
            const midColumns = columns(mid)
            const botColumns = columns(bot)

            check(topColumns, [100, 10, 260])
            // The middle grid's total equals the parent track it sits in.
            check(midColumns.reduce((sum, value) => sum + value, 0), 260)
            check(midColumns[0] + midColumns[2], 260 - 10)
            // ... and the bottom grid's total equals the middle track it sits in.
            check(botColumns.reduce((sum, value) => sum + value, 0), midColumns[2])
            check(botColumns[0] + botColumns[2], midColumns[2] - 10)
            check(botColumns[2], 60)

            mouse(env.window, 'mouseup', 100)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'infeasible configuration throws before any style is written',
        async run(check) {
            const {env, outer, inner} = buildExample()
            const {createConstraintGroup} = await load()
            const before = [
                outer.style['grid-template-columns'],
                inner.style['grid-template-columns'],
            ]
            // The outer grid is 560 wide with 20 pixels of fixed gutter, so
            // its three content tracks share only 540. Asking two of them for
            // 300 each cannot be satisfied.
            assert.throws(() =>
                createConstraintGroup([
                    {
                        grid: outer,
                        gutters: [1],
                        constraints: [
                            {start: 0, end: 0, min: 300},
                            {start: 2, end: 2, min: 300},
                        ],
                    },
                ]),
            )
            check(outer.style['grid-template-columns'], before[0])
            check(inner.style['grid-template-columns'], before[1])

            // A cycle must be rejected too.
            assert.throws(() =>
                createConstraintGroup([
                    {
                        grid: outer,
                        gutters: [1],
                        constraints: [],
                        parent: {grid: inner, start: 0, end: 0},
                    },
                    {
                        grid: inner,
                        gutters: [1],
                        constraints: [],
                        parent: {grid: outer, start: 2, end: 2},
                    },
                ]),
            )
            check(outer.style['grid-template-columns'], before[0])
            check(inner.style['grid-template-columns'], before[1])

            // And a parent that is not physically nested: two sibling grids.
            const siblings = setupGrids(
                '<div id="left"></div><div id="right"></div>',
            )
            const left = siblings.document.querySelector('#left')
            const right = siblings.document.querySelector('#right')
            left.style['grid-template-columns'] = '180px 10px 180px'
            left.style['grid-column-gap'] = '0px'
            right.style['grid-template-columns'] = '180px 10px 180px'
            right.style['grid-column-gap'] = '0px'
            siblings.rect(left, 0, 0, 370, 300)
            siblings.rect(right, 0, 400, 370, 300)
            assert.throws(() =>
                createConstraintGroup([
                    {grid: left, gutters: [1], constraints: []},
                    {
                        grid: right,
                        gutters: [1],
                        constraints: [],
                        parent: {grid: left, start: 2, end: 2},
                    },
                ]),
            )
            check(left.style['grid-template-columns'], '180px 10px 180px')
            check(right.style['grid-template-columns'], '180px 10px 180px')
            check(env.document.querySelector('#outer').style.cursor || '', '')
        },
    },
    {
        name: 'touch dragging follows the same solver path',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            touch(env.window, 'touchstart', 180, outerG1)
            touch(env.window, 'touchmove', 260)
            check(columns(outer), [200, 10, 170, 10, 170])
            check(columns(inner), [170, 10, 170])

            // Reverse across the left limit back to a feasible coordinate. The
            // result must match the mouse path, which proves both input types
            // share the same solver.
            touch(env.window, 'touchmove', 100)
            check(columns(outer), [180, 10, 180, 10, 180])
            check(columns(inner), [180, 10, 180])

            touch(env.window, 'touchmove', 260)
            check(columns(outer), [200, 10, 170, 10, 170])
            check(columns(inner), [170, 10, 170])

            touch(env.window, 'touchend', 260)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'dragging past the limit and back matches a direct drag',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            // Overshoot far to the left, then reverse to 240.
            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 20)
            mouse(env.window, 'mousemove', 240)
            const viaOvershoot = [
                columns(outer),
                columns(inner),
            ]
            mouse(env.window, 'mouseup', 240)

            // Fresh drag straight to 240.
            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 240)
            check(columns(outer), viaOvershoot[0])
            check(columns(inner), viaOvershoot[1])
            check(columns(outer), [200, 10, 170, 10, 170])
            check(columns(inner), [170, 10, 170])

            mouse(env.window, 'mouseup', 240)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'drag state is released after end and a second drag works',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 260)
            mouse(env.window, 'mouseup', 260)
            check(columns(outer), [200, 10, 170, 10, 170])

            // Starting from the new layout with the pointer on the gutter,
            // move the same gutter left to 250. Content track 0 settles at
            // 190 and the inner grid keeps its 175/175 split.
            mouse(env.window, 'mousedown', 260, outerG1)
            mouse(env.window, 'mousemove', 250)
            check(columns(outer), [190, 10, 175, 10, 175])
            check(columns(inner), [175, 10, 175])
            check(columns(outer).reduce((sum, value) => sum + value, 0), 560)

            mouse(env.window, 'mouseup', 240)
            split.destroy()
            group.destroy()
        },
    },
    {
        name: 'destroying the group unbinds it and leaves Grid destroy intact',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            group.destroy()
            check(group.destroyed(), true)

            // The gutter survives: the Grid's own drag path still works.
            mouse(env.window, 'mousedown', 180, outerG1)
            mouse(env.window, 'mousemove', 260)
            check(columns(outer), [260, 10, 100, 10, 180])
            check(columns(inner), [180, 10, 180])

            mouse(env.window, 'mouseup', 260)
            split.destroy()
            check(outerG1.isConnected, true)
            check(outerG1.style.cursor || '', '')
        },
    },
    {
        name: 'constant iteration does not grow the solver state',
        async run(check) {
            const {env, outer, inner, outerG1} = buildExample()
            const {createConstraintGroup, default: Split} = await load()
            const built = exampleRecords({
                outer,
                inner,
                outerG1,
                outerG2: env.document.querySelector('#outer-g2'),
                innerG1: env.document.querySelector('#inner-g1'),
            })
            const group = createConstraintGroup(built.records)
            const split = Split({
                columnGutters: [
                    {track: 1, element: outerG1, constraintGroup: group},
                ],
                snapOffset: 0,
            })

            mouse(env.window, 'mousedown', 180, outerG1)
            const positions = [200, 150, 260, 180, 300]
            for (const position of positions) {
                mouse(env.window, 'mousemove', position)
            }
            mouse(env.window, 'mousemove', 300)
            check(columns(outer), [200, 10, 170, 10, 170])
            check(columns(inner), [170, 10, 170])
            check(columns(outer).reduce((sum, value) => sum + value, 0), 560)

            mouse(env.window, 'mouseup', 300)
            split.destroy()
            group.destroy()
        },
    },
]

export default cases
