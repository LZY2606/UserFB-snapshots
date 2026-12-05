// Convex quadratic program: minimize 1/2 ||x - target||^2 subject to
// A x <= b and E x = e. Solved with a primal active set method starting from a
// supplied feasible point. The groups built by split-grid have only a handful
// of variables, so dense linear algebra is enough and keeps the package
// dependency free.

const FEAS_TOL = 1e-7
const STEP_TOL = 1e-9
const RANK_TOL = 1e-10

const dot = (a, b) => {
    let sum = 0
    for (let i = 0; i < a.length; i++) sum += a[i] * b[i]
    return sum
}

const normSq = a => dot(a, a)

// Gaussian elimination with partial pivoting. Returns null when singular.
const solveLinear = (matrix, rhs) => {
    const k = matrix.length
    const a = matrix.map((row, i) => [...row, rhs[i]])

    for (let col = 0; col < k; col++) {
        let pivot = col
        for (let i = col + 1; i < k; i++) {
            if (Math.abs(a[i][col]) > Math.abs(a[pivot][col])) pivot = i
        }
        if (Math.abs(a[pivot][col]) < 1e-12) return null

        if (pivot !== col) {
            const tmp = a[pivot]
            a[pivot] = a[col]
            a[col] = tmp
        }

        const inv = 1 / a[col][col]
        for (let j = col; j <= k; j++) a[col][j] *= inv

        for (let i = 0; i < k; i++) {
            if (i === col) continue
            const factor = a[i][col]
            if (factor === 0) continue
            for (let j = col; j <= k; j++) a[i][j] -= factor * a[col][j]
        }
    }

    return a.map(row => row[k])
}

const rankOf = rows => {
    const copy = rows.map(row => row.slice())
    const count = copy.length
    const width = count ? copy[0].length : 0
    let rank = 0

    for (let col = 0; col < width && rank < count; col++) {
        let pivot = rank
        for (let i = rank + 1; i < count; i++) {
            if (Math.abs(copy[i][col]) > Math.abs(copy[pivot][col])) pivot = i
        }
        if (Math.abs(copy[pivot][col]) < RANK_TOL) continue

        if (pivot !== rank) {
            const tmp = copy[pivot]
            copy[pivot] = copy[rank]
            copy[rank] = tmp
        }

        const inv = 1 / copy[rank][col]
        for (let j = col; j < width; j++) copy[rank][j] *= inv

        for (let i = 0; i < count; i++) {
            if (i === rank) continue
            const factor = copy[i][col]
            if (factor === 0) continue
            for (let j = col; j < width; j++) {
                copy[i][j] -= factor * copy[rank][j]
            }
        }
        rank++
    }

    return rank
}

// Minimize 1/2 ||x - target||^2 over the affine set defined by rows.
// x = target - A^T (A A^T)^-1 (A target - bounds).
const equalityMin = (rows, target) => {
    if (!rows.length) return {x: target.slice(), mu: []}

    const k = rows.length
    const gram = rows.map(left => rows.map(right => dot(left.row, right.row)))
    const offset = rows.map(item => dot(item.row, target) - item.bound)
    const mu = solveLinear(gram, offset)
    if (!mu) return null

    const x = target.slice()
    for (let i = 0; i < k; i++) {
        for (let j = 0; j < rows[i].row.length; j++) {
            x[j] -= mu[i] * rows[i].row[j]
        }
    }
    return {x, mu}
}

// Keeps only linearly independent rows. Dependent equalities are harmless
// because the whole configuration has been checked for feasibility before
// dragging starts.
const addIndependent = (working, entry) => {
    const rows = working.map(item => item.row)
    if (rankOf([...rows, entry.row]) === rankOf(rows)) return false
    working.push(entry)
    return true
}

export const solveQP = ({inequalities, equalities, target, start}) => {
    const working = []
    const activeInequalities = new Set()

    equalities.forEach((item, index) =>
        addIndependent(working, {
            kind: 'eq',
            index,
            row: item.row,
            bound: item.bound,
        }),
    )

    // Seed the active set with inequalities that are already tight at the
    // feasible starting point.
    inequalities.forEach((item, index) => {
        if (Math.abs(item.bound - dot(item.row, start)) <= FEAS_TOL) {
            if (
                addIndependent(working, {
                    kind: 'ineq',
                    index,
                    row: item.row,
                    bound: item.bound,
                })
            ) {
                activeInequalities.add(index)
            }
        }
    })

    let x = start.slice()
    const maxIterations = 2000

    const dropWorstMultiplier = mu => {
        let worst = -1
        let worstMu = -FEAS_TOL
        for (let i = 0; i < working.length; i++) {
            if (working[i].kind !== 'ineq') continue
            if (mu[i] < worstMu) {
                worstMu = mu[i]
                worst = i
            }
        }
        if (worst < 0) return false
        activeInequalities.delete(working[worst].index)
        working.splice(worst, 1)
        return true
    }

    for (let iteration = 0; iteration < maxIterations; iteration++) {
        const candidate = equalityMin(working, target)

        if (!candidate) {
            // Numerically dependent working set: remove an inequality.
            const index = working.map(item => item.kind).lastIndexOf('ineq')
            if (index < 0) break
            activeInequalities.delete(working[index].index)
            working.splice(index, 1)
            continue
        }

        const direction = candidate.x.map((value, i) => value - x[i])
        const stepLength = normSq(direction)

        if (stepLength > STEP_TOL) {
            let step = 1
            let blocking = -1
            for (let i = 0; i < inequalities.length; i++) {
                if (activeInequalities.has(i)) continue
                const item = inequalities[i]
                const denom = dot(item.row, direction)
                if (denom <= STEP_TOL) continue
                const slack = Math.max(0, item.bound - dot(item.row, x))
                const limit = slack / denom
                if (limit < step) {
                    step = limit
                    blocking = i
                }
            }

            if (blocking >= 0 && step < 1 - STEP_TOL) {
                const moved = x.map((value, i) => value + step * direction[i])
                const added = addIndependent(working, {
                    kind: 'ineq',
                    index: blocking,
                    row: inequalities[blocking].row,
                    bound: inequalities[blocking].bound,
                })
                if (!added) break
                activeInequalities.add(blocking)
                x = moved
                continue
            }

            x = candidate.x
            continue
        }

        // Stationary on the working set. Drop an active inequality with a
        // negative KKT multiplier, otherwise this point is the optimum.
        if (!dropWorstMultiplier(candidate.mu)) return x
    }

    return x
}
