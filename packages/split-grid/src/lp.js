// Dense two phase simplex for: maximize c * x subject to A x <= b and x >= 0.
// The tableau layout and pivot rules follow the standard compact formulation
// (cp-algorithms / KACTL). Problems built by split-grid are tiny, so a dense
// tableau is fast enough and keeps the package dependency free.

const EPS = 1e-9
const MAX_PIVOTS = 50000
export const INFEASIBLE = 'infeasible'
export const UNBOUNDED = 'unbounded'

class SolverFailure extends Error {}

class LPSolver {
    constructor(A, b, c) {
        this.m = b.length
        this.n = c.length
        this.B = new Array(this.m)
        this.N = new Array(this.n + 1)
        this.D = []
        for (let i = 0; i < this.m + 2; i++) {
            this.D.push(new Array(this.n + 2).fill(0))
        }

        for (let i = 0; i < this.m; i++) {
            for (let j = 0; j < this.n; j++) {
                this.D[i][j] = A[i][j]
            }
        }
        for (let i = 0; i < this.m; i++) {
            this.B[i] = this.n + i
            this.D[i][this.n] = -1
            this.D[i][this.n + 1] = b[i]
        }
        for (let j = 0; j < this.n; j++) {
            this.N[j] = j
            this.D[this.m][j] = -c[j]
        }
        this.N[this.n] = -1
        this.D[this.m + 1][this.n] = 1
        this.pivotCount = 0
    }

    pivot(r, s) {
        this.pivotCount++
        if (this.pivotCount > MAX_PIVOTS) throw new SolverFailure()

        const D = this.D
        const inv = 1 / D[r][s]
        for (let i = 0; i < this.m + 2; i++) {
            if (i === r) continue
            for (let j = 0; j < this.n + 2; j++) {
                if (j === s) continue
                D[i][j] -= D[r][j] * D[i][s] * inv
            }
        }
        for (let j = 0; j < this.n + 2; j++) {
            if (j !== s) D[r][j] *= inv
        }
        for (let i = 0; i < this.m + 2; i++) {
            if (i !== r) D[i][s] *= -inv
        }
        D[r][s] = inv
        const tmp = this.B[r]
        this.B[r] = this.N[s]
        this.N[s] = tmp
    }

    simplex(phase) {
        const x = phase === 1 ? this.m + 1 : this.m

        while (true) {
            let s = -1
            for (let j = 0; j <= this.n; j++) {
                if (phase === 2 && this.N[j] === -1) continue
                if (
                    s === -1 ||
                    this.D[x][j] < this.D[x][s] ||
                    (this.D[x][j] === this.D[x][s] &&
                        this.N[j] < this.N[s])
                ) {
                    s = j
                }
            }
            if (this.D[x][s] > -EPS) return true

            let r = -1
            for (let i = 0; i < this.m; i++) {
                if (this.D[i][s] < EPS) continue
                const candidate =
                    this.D[i][this.n + 1] / this.D[i][s]
                const incumbent =
                    r === -1 ? Infinity : this.D[r][this.n + 1] / this.D[r][s]
                if (
                    r === -1 ||
                    candidate < incumbent ||
                    (candidate === incumbent && this.B[i] < this.B[r])
                ) {
                    r = i
                }
            }
            if (r === -1) return false
            this.pivot(r, s)
        }
    }

    solve() {
        let r = 0
        for (let i = 1; i < this.m; i++) {
            if (this.D[i][this.n + 1] < this.D[r][this.n + 1]) r = i
        }

        if (this.D[r][this.n + 1] < -EPS) {
            this.pivot(r, this.n)
            if (
                !this.simplex(1) ||
                this.D[this.m + 1][this.n + 1] < -EPS
            ) {
                return { status: INFEASIBLE }
            }
            for (let i = 0; i < this.m; i++) {
                if (this.B[i] !== -1) continue
                let s = -1
                for (let j = 0; j <= this.n; j++) {
                    if (
                        s === -1 ||
                        this.D[i][j] < this.D[i][s] ||
                        (this.D[i][j] === this.D[i][s] &&
                            this.N[j] < this.N[s])
                    ) {
                        s = j
                    }
                }
                this.pivot(i, s)
            }
        }

        if (!this.simplex(2)) return { status: UNBOUNDED }

        const x = new Array(this.n).fill(0)
        for (let i = 0; i < this.m; i++) {
            if (this.B[i] < this.n) x[this.B[i]] = this.D[i][this.n + 1]
        }
        return { status: 'optimal', x, value: this.D[this.m][this.n + 1] }
    }
}

export const maximize = (A, b, c) => {
    try {
        return new LPSolver(A, b, c).solve()
    } catch (error) {
        if (error instanceof SolverFailure) {
            return { status: INFEASIBLE }
        }
        throw error
    }
}

// Minimize |target - linear(x)| over the polytope by adding a variable t >= 0
// and bounding the signed distance by t. Returns a feasible point plus the
// position of the linear expression at that optimum.
export const minimizeDistance = ({A, b, coeffs, constant, target}) => {
    const n = coeffs.length
    // Every row must be padded to n + 1 columns because the extra `t`
    // variable becomes the last column of the tableau.
    const rows = A.map(row => [...row.slice(0, n), ...new Array(n + 1 - Math.min(row.length, n)).fill(0)])
    const rhs = b.slice()
    const c = new Array(n + 1).fill(0)
    c[n] = -1

    // linear(x) + constant - target <= t
    rows.push([...coeffs, -1])
    rhs.push(target - constant)
    // target - linear(x) - constant <= t
    rows.push([...coeffs.map(value => -value), -1])
    rhs.push(constant - target)

    const result = maximize(rows, rhs, c)
    if (result.status !== 'optimal') return result

    const x = result.x.slice(0, n)
    let position = constant
    for (let i = 0; i < n; i++) position += coeffs[i] * x[i]
    return {
        status: 'optimal',
        x,
        position,
        distance: result.x[n],
    }
}

// Feasibility check: maximize the constant zero objective.
export const isFeasible = (A, b, n) =>
    maximize(A, b, new Array(n).fill(0)).status === 'optimal'
