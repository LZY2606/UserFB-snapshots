import {minimizeDistance, maximize} from './lp'
import {solveQP} from './qp'

const EPS = 1e-6
const GRID_TEMPLATE = 'grid-template-columns'

class ConstraintGroupError extends Error {
    constructor(message) {
        super(message)
        this.name = 'ConstraintGroupError'
    }
}

const fail = message => {
    throw new ConstraintGroupError(message)
}

const isFiniteNumber = value =>
    typeof value === 'number' && Number.isFinite(value)

const isIndex = (value, length) =>
    Number.isInteger(value) && value >= 0 && value < length

const readComputed = (element, property) => {
    const computed = window.getComputedStyle(element)
    if (computed) {
        const value = computed[property]
        if (value) return value
        if (typeof computed.getPropertyValue === 'function') {
            const fallback = computed.getPropertyValue(property)
            if (fallback) return fallback
        }
    }
    return element.style ? element.style[property] || '' : ''
}

const readTracks = element => {
    const raw = readComputed(element, GRID_TEMPLATE)
    if (!raw) {
        fail('Unable to determine grid-template-columns for a constraint group grid.')
    }

    const tokens = raw.trim().split(/\s+/)
    const widthFor = token => {
        const match = /^(\d+(?:\.\d+)?|\.\d+)px$/.exec(token)
        if (!match) {
            fail(
                `Constraint groups require explicit px column tracks, got "${token}".`,
            )
        }
        return Number(match[1])
    }

    return {
        raw,
        widths: tokens.map(widthFor),
    }
}

const readGap = element => {
    const raw =
        readComputed(element, 'grid-column-gap') ||
        readComputed(element, 'column-gap') ||
        ''
    if (!raw || raw === 'normal') return 0

    const match = /^(\d+(?:\.\d+)?|\.\d+)(px|%)$/.exec(raw.trim())
    if (!match) {
        fail(`Constraint groups require a zero column gap, got "${raw}".`)
    }
    if (Number(match[1]) !== 0) {
        fail(`Constraint groups require a zero column gap, got "${raw}".`)
    }
    return 0
}

const normalizeConstraint = (constraint, trackCount, where) => {
    if (!constraint || typeof constraint !== 'object') {
        fail(`${where}: constraint must be an object.`)
    }
    const {start, end} = constraint
    if (!isIndex(start, trackCount) || !isIndex(end, trackCount)) {
        fail(
            `${where}: constraint range [${start}, ${end}] is outside the grid.`,
        )
    }
    if (start > end) {
        fail(`${where}: constraint start must not exceed end.`)
    }

    const min =
        constraint.min === undefined || constraint.min === null
            ? 0
            : constraint.min
    const max =
        constraint.max === undefined || constraint.max === null
            ? Infinity
            : constraint.max

    if (
        (min !== -Infinity && !isFiniteNumber(min)) ||
        (max !== Infinity && !isFiniteNumber(max))
    ) {
        fail(`${where}: constraint min and max must be finite numbers.`)
    }
    if (min > max) {
        fail(`${where}: constraint min must not exceed max.`)
    }
    return {start, end, min, max}
}

const buildRecord = (record, index) => {
    const where = `records[${index}]`
    if (!record || typeof record !== 'object') {
        fail(`${where} must be an object.`)
    }
    const {grid} = record
    if (
        !grid ||
        typeof grid !== 'object' ||
        typeof grid.getBoundingClientRect !== 'function'
    ) {
        fail(`${where}.grid must be a DOM element.`)
    }
    if (!Array.isArray(record.gutters)) {
        fail(`${where}.gutters must be an array of track indices.`)
    }
    if (!Array.isArray(record.constraints)) {
        fail(`${where}.constraints must be an array.`)
    }

    readGap(grid)
    const measured = readTracks(grid)
    const trackCount = measured.widths.length

    const gutterTracks = record.gutters.slice()
    gutterTracks.forEach((track, position) => {
        if (!isIndex(track, trackCount)) {
            fail(`${where}.gutters[${position}] is not a valid track index.`)
        }
    })
    if (new Set(gutterTracks).size !== gutterTracks.length) {
        fail(`${where}.gutters contains duplicate track indices.`)
    }

    const gutterSet = new Set(gutterTracks)
    const gutterWidths = new Array(trackCount).fill(0)
    gutterTracks.forEach(track => {
        gutterWidths[track] = measured.widths[track]
    })

    const constraints = record.constraints.map(constraint =>
        normalizeConstraint(constraint, trackCount, where),
    )

    return {
        index,
        element: grid,
        trackCount,
        widths: measured.widths,
        gutterTracks,
        gutterSet,
        gutterWidths,
        constraints,
        parentSpec: record.parent,
        parent: null,
    }
}

const validateTree = records => {
    const byElement = new Map()
    records.forEach((record, index) => {
        if (byElement.has(record.element)) {
            fail(`records[${index}] repeats a grid element.`)
        }
        byElement.set(record.element, record)
    })

    records.forEach((record, index) => {
        if (record.parentSpec === undefined || record.parentSpec === null) {
            return
        }
        const spec = record.parentSpec
        if (!spec || typeof spec !== 'object') {
            fail(`records[${index}].parent must be an object.`)
        }
        const parent = byElement.get(spec.grid)
        if (!parent) {
            fail(
                `records[${index}].parent.grid must be one of the grouped grids.`,
            )
        }
        if (parent === record) {
            fail(`records[${index}] cannot be its own parent.`)
        }
        if (
            typeof parent.element.contains !== 'function' ||
            !parent.element.contains(record.element)
        ) {
            fail(
                `records[${index}].grid must be nested inside its parent grid.`,
            )
        }
        if (
            !isIndex(spec.start, parent.trackCount) ||
            !isIndex(spec.end, parent.trackCount)
        ) {
            fail(
                `records[${index}].parent range [${spec.start}, ${spec.end}] is outside the parent grid.`,
            )
        }
        if (spec.start > spec.end) {
            fail(`records[${index}].parent start must not exceed end.`)
        }
        record.parent = parent
        record.parentRange = {start: spec.start, end: spec.end}
    })

    // Every chain must terminate at a root, and no chain may loop.
    records.forEach((record, index) => {
        const seen = new Set()
        let current = record
        while (current.parent) {
            if (seen.has(current)) {
                fail(`records[${index}] participates in a parent cycle.`)
            }
            seen.add(current)
            current = current.parent
        }
    })
}

const sumGutterWidths = (record, start, end) => {
    let total = 0
    for (let track = start; track <= end; track++) {
        if (record.gutterSet.has(track)) {
            total += record.gutterWidths[track]
        }
    }
    return total
}

const buildModel = records => {
    const variableCount = records.reduce(
        (total, record) => total + (record.trackCount - record.gutterTracks.length),
        0,
    )

    let cursor = 0
    records.forEach(record => {
        record.variableIndex = new Array(record.trackCount).fill(-1)
        for (let track = 0; track < record.trackCount; track++) {
            if (!record.gutterSet.has(track)) {
                record.variableIndex[track] = cursor
                cursor++
            }
        }
    })

    const rowOf = () => new Array(variableCount).fill(0)

    const eqRows = []
    const eqBounds = []
    const ineqRows = []
    const ineqBounds = []

    const addEquality = (row, bound) => {
        eqRows.push(row)
        eqBounds.push(bound)
    }

    const addInequality = (row, bound) => {
        ineqRows.push(row)
        ineqBounds.push(bound)
    }

    records.forEach(record => {
        if (!record.parent) {
            const row = rowOf()
            for (let track = 0; track < record.trackCount; track++) {
                const variable = record.variableIndex[track]
                if (variable >= 0) row[variable] += 1
            }
            const gutterTotal = record.gutterTracks.reduce(
                (sum, track) => sum + record.gutterWidths[track],
                0,
            )
            const total = record.widths.reduce((sum, width) => sum + width, 0)
            addEquality(row, total - gutterTotal)
        } else {
            const row = rowOf()
            for (let track = 0; track < record.trackCount; track++) {
                const variable = record.variableIndex[track]
                if (variable >= 0) row[variable] += 1
            }
            const {start, end} = record.parentRange
            for (let track = start; track <= end; track++) {
                const variable = record.parent.variableIndex[track]
                if (variable >= 0) row[variable] -= 1
            }
            const parentGutters = sumGutterWidths(record.parent, start, end)
            const ownGutters = record.gutterTracks.reduce(
                (sum, track) => sum + record.gutterWidths[track],
                0,
            )
            addEquality(row, parentGutters - ownGutters)
        }

        record.constraints.forEach(constraint => {
            const {start, end, min, max} = constraint
            const gutterWidth = sumGutterWidths(record, start, end)

            if (min > 0) {
                const row = rowOf()
                for (let track = start; track <= end; track++) {
                    const variable = record.variableIndex[track]
                    if (variable >= 0) row[variable] -= 1
                }
                addInequality(row, gutterWidth - min)
            }
            if (max !== Infinity) {
                const row = rowOf()
                for (let track = start; track <= end; track++) {
                    const variable = record.variableIndex[track]
                    if (variable >= 0) row[variable] += 1
                }
                addInequality(row, max - gutterWidth)
            }
        })
    })

    const feasible = maximize(
        [...eqRows, ...eqRows.map(row => row.map(v => -v)), ...ineqRows],
        [...eqBounds, ...eqBounds.map(bound => -bound), ...ineqBounds],
        new Array(variableCount).fill(0),
    )

    if (feasible.status !== 'optimal') {
        fail('Constraint group configuration is infeasible.')
    }

    return {
        variableCount,
        eqRows,
        eqBounds,
        ineqRows,
        ineqBounds,
    }
}

const measureBaseline = records => {
    const baseline = new Array(
        records.reduce(
            (total, record) =>
                total + (record.trackCount - record.gutterTracks.length),
            0,
        ),
    ).fill(0)

    records.forEach(record => {
        const measured = readTracks(record.element)
        if (measured.widths.length !== record.trackCount) {
            fail(
                'Constraint group grid track count changed while dragging.',
            )
        }
        for (let track = 0; track < record.trackCount; track++) {
            const variable = record.variableIndex[track]
            if (variable >= 0) baseline[variable] = measured.widths[track]
        }
    })

    return baseline
}

const prefixCoefficients = (record, track, variableCount) => {
    const row = new Array(variableCount).fill(0)
    let constant = 0
    for (let index = 0; index < track; index++) {
        if (record.gutterSet.has(index)) {
            constant += record.gutterWidths[index]
        } else {
            row[record.variableIndex[index]] += 1
        }
    }
    return {row, constant}
}

const findRecord = (records, element) => {
    for (let i = 0; i < records.length; i++) {
        if (records[i].element === element) return records[i]
    }
    return null
}

const formatPx = value => {
    const rounded = Math.round(value)
    if (Math.abs(value - rounded) < EPS) return `${rounded}px`
    const six = Math.round(value * 1e6) / 1e6
    return `${six}px`
}

const styleForRecord = (record, solution) => {
    const parts = []
    for (let track = 0; track < record.trackCount; track++) {
        if (record.gutterSet.has(track)) {
            parts.push(formatPx(record.gutterWidths[track]))
        } else {
            const variable = record.variableIndex[track]
            let value = solution[variable]
            // Numeric noise can leave a track a hair below zero; the explicit
            // non-negativity constraint already bounds it from below.
            if (value < 0 && value > -1e-6) value = 0
            parts.push(formatPx(value))
        }
    }
    return parts.join(' ')
}

// Guards the invariant that every grid in the group satisfies its own
// constraints after a solver run. Runs before any style is written.
const verifySolution = (model, solution) => {
    const tolerance = 1e-6
    for (let i = 0; i < model.eqRows.length; i++) {
        const left = dotRow(solution, model.eqRows[i])
        if (Math.abs(left - model.eqBounds[i]) > tolerance) {
            fail('Constraint group solver produced an inconsistent layout.')
        }
    }
    for (let i = 0; i < model.ineqRows.length; i++) {
        const left = dotRow(solution, model.ineqRows[i])
        if (left > model.ineqBounds[i] + tolerance) {
            fail('Constraint group solver produced an invalid layout.')
        }
    }
    for (let i = 0; i < solution.length; i++) {
        if (solution[i] < -tolerance) {
            fail('Constraint group solver produced a negative track size.')
        }
    }
}

const dotRow = (x, row) => {
    let sum = 0
    for (let i = 0; i < row.length; i++) sum += row[i] * x[i]
    return sum
}

export const createConstraintGroup = records => {
    if (!Array.isArray(records) || !records.length) {
        fail('createConstraintGroup requires a non-empty array of records.')
    }

    const built = records.map(buildRecord)
    validateTree(built)
    const model = buildModel(built)

    let destroyed = false
    let session = null
    const gutters = new Set()

    const matchesRecord = (grid, track) =>
        built.some(
            record =>
                record.element === grid &&
                isIndex(track, record.trackCount) &&
                record.gutterSet.has(track),
        )

    const startDrag = (element, track, pointerPosition) => {
        if (destroyed) return null
        const record = findRecord(built, element)
        if (!record) {
            fail('The dragged gutter grid is not part of this constraint group.')
        }
        if (!isIndex(track, record.trackCount)) {
            fail('The dragged gutter track is outside this constraint group.')
        }
        if (!record.gutterSet.has(track)) {
            fail('The dragged track must be listed as a gutter in the group.')
        }
        if (session) fail('A constraint group drag is already in progress.')

        const baseline = measureBaseline(built)
        const {row, constant} = prefixCoefficients(
            record,
            track,
            model.variableCount,
        )
        let leftBoundary = constant
        for (let index = 0; index < track; index++) {
            if (!record.gutterSet.has(index)) {
                leftBoundary += baseline[record.variableIndex[index]]
            }
        }

        session = {
            record,
            track,
            baseline,
            pointerStart: pointerPosition,
            leftBoundaryStart: leftBoundary,
            prefixRow: row,
            prefixConstant: constant,
        }
        return session
    }

    const dragTo = (activeSession, pointerPosition, writeStyle) => {
        if (!activeSession || activeSession !== session) {
            fail('No constraint group drag is in progress.')
        }
        if (destroyed) {
            fail('This constraint group has been destroyed.')
        }

        const target =
            activeSession.leftBoundaryStart +
            (pointerPosition - activeSession.pointerStart)

        // Stage one: the closest feasible position of the gutter boundary.
        const lpRows = [
            ...model.eqRows,
            ...model.eqRows.map(row => row.map(value => -value)),
            ...model.ineqRows,
        ]
        const lpBounds = [
            ...model.eqBounds,
            ...model.eqBounds.map(bound => -bound),
            ...model.ineqBounds,
        ]
        const nearest = minimizeDistance({
            A: lpRows,
            b: lpBounds,
            coeffs: activeSession.prefixRow,
            constant: activeSession.prefixConstant,
            target,
        })
        if (nearest.status !== 'optimal') {
            fail('Unable to find a feasible gutter position for this drag.')
        }

        // Stage two: pin that position and minimize the squared deviation of
        // every non-gutter track in the whole group from its press-time size.
        const equalities = [
            ...model.eqRows.map((row, index) => ({
                row,
                bound: model.eqBounds[index],
            })),
            {
                row: activeSession.prefixRow,
                // The gutter boundary is prefixRow * x + prefixConstant, so
                // pinning the raw position means pinning the row to its
                // position minus the fixed gutter contribution.
                bound: nearest.position - activeSession.prefixConstant,
            },
        ]
        const inequalities = [
            ...model.ineqRows.map((row, index) => ({
                row,
                bound: model.ineqBounds[index],
            })),
        ]
        for (let variable = 0; variable < model.variableCount; variable++) {
            const row = new Array(model.variableCount).fill(0)
            row[variable] = -1
            inequalities.push({row, bound: 0})
        }

        const solution = solveQP({
            inequalities,
            equalities,
            target: activeSession.baseline,
            start: nearest.x,
        })
        // Verify every equality, inequality and non-negativity condition
        // before touching any style.
        verifySolution(model, solution)

        const styles = built.map(record => ({
            element: record.element,
            style: styleForRecord(record, solution),
        }))

        const writer =
            typeof writeStyle === 'function'
                ? writeStyle
                : (grid, property, value) => {
                      // eslint-disable-next-line no-param-reassign
                      grid.style[property] = value
                  }

        styles.forEach(item => {
            writer(item.element, GRID_TEMPLATE, item.style)
        })

        activeSession.lastStyles = styles
        const active = styles.find(item => item.element === activeSession.record.element)
        return {
            styles,
            activeStyle: active ? active.style : '',
        }
    }

    const endDrag = activeSession => {
        if (activeSession && activeSession === session) session = null
    }

    return {
        destroyed: () => destroyed,
        handles: matchesRecord,
        register(gutter) {
            if (gutter) gutters.add(gutter)
        },
        unregister(gutter) {
            gutters.delete(gutter)
        },
        destroy() {
            destroyed = true
            session = null
            gutters.forEach(gutter => {
                gutter.constraintGroup = null
                gutter.constraintSession = null
            })
            gutters.clear()
        },
        startDrag,
        dragTo,
        endDrag,
        // Exposed for callers that want to inspect the validated geometry.
        get gridElements() {
            return built.map(record => record.element)
        },
    }
}

export default createConstraintGroup
