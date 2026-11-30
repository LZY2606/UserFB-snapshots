'use strict'

// Persistent solver state for createPanelFold sessions.
//
// Each panel is a zero-thickness rigid convex polygon whose pose is a proper
// SE(3) transform of its materialized "rest" vertices. Hinges are shared
// edges: the two endpoints must coincide in the world (closure constraints),
// and a hinge may additionally be driven to a signed dihedral angle.
//
// The state is advanced with a predictor/corrector continuation method:
// linear angle paths are cut into accepted sub-steps whose hinge angle change
// stays below maxAngleStep, and every sub-step is corrected by damped Newton
// iteration on the full closure + driven-angle residual system. All work
// happens on a scratch copy; the committed pose is only replaced after the
// whole path converges, so a failed advance leaves the previous success live.

// ---------------------------------------------------------------------------
// small three-vector helpers
// ---------------------------------------------------------------------------
const vadd = (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
const vsub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
const vscale = (a, s) => [a[0] * s, a[1] * s, a[2] * s]
const vdot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const vcross = (a, b) => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0]
]
const vnorm = (a) => Math.hypot(a[0], a[1], a[2])
const vnormalize = (a) => {
  const l = Math.hypot(a[0], a[1], a[2])
  return l > 0 ? [a[0] / l, a[1] / l, a[2] / l] : [0, 0, 0]
}
const vcopy = (a) => [a[0], a[1], a[2]]

// ---------------------------------------------------------------------------
// quaternion (x, y, z, w) and 3x3 rotation helpers
// ---------------------------------------------------------------------------
const qAxisAngle = (axis, angle) => {
  const half = angle * 0.5
  const s = Math.sin(half)
  return [axis[0] * s, axis[1] * s, axis[2] * s, Math.cos(half)]
}
const qMultiply = (q, p) => [
  q[3] * p[0] + q[0] * p[3] + q[1] * p[2] - q[2] * p[1],
  q[3] * p[1] - q[0] * p[2] + q[1] * p[3] + q[2] * p[0],
  q[3] * p[2] + q[0] * p[1] - q[1] * p[0] + q[2] * p[3],
  q[3] * p[3] - q[0] * p[0] - q[1] * p[1] - q[2] * p[2]
]
const qNormalize = (q) => {
  const l = Math.hypot(q[0], q[1], q[2], q[3])
  return [q[0] / l, q[1] / l, q[2] / l, q[3] / l]
}
// rotation matrix (row-major 3x3) represented by quaternion
const qToRotation = (q) => {
  const [x, y, z, w] = q
  const x2 = x + x; const y2 = y + y; const z2 = z + z
  const xx = x * x2; const xy = x * y2; const xz = x * z2
  const yy = y * y2; const yz = y * z2; const zz = z * z2
  const wx = w * x2; const wy = w * y2; const wz = w * z2
  return [
    1 - (yy + zz), xy - wz, xz + wy,
    xy + wz, 1 - (xx + zz), yz - wx,
    xz - wy, yz + wx, 1 - (xx + yy)
  ]
}
const rApply = (R, v) => [
  R[0] * v[0] + R[1] * v[1] + R[2] * v[2],
  R[3] * v[0] + R[4] * v[1] + R[5] * v[2],
  R[6] * v[0] + R[7] * v[1] + R[8] * v[2]
]

// Cholesky solve of A x = b (symmetric positive definite). Returns null when
// the factorization reveals a (near) rank deficiency, which is the signal that
// the mechanism is at a rank change instead of on a regular solution branch.
const choleskySolve = (A, b, n) => {
  const L = Array.from({ length: n }, () => new Float64Array(n))
  let scale = 1
  for (let i = 0; i < n; ++i) scale = Math.max(scale, Math.abs(A[i][i]))
  const pivotTol = 1e-12 * scale
  for (let i = 0; i < n; ++i) {
    for (let j = 0; j <= i; ++j) {
      let s = A[i][j]
      for (let k = 0; k < j; ++k) s -= L[i][k] * L[j][k]
      if (i === j) {
        if (!(s > pivotTol)) return null
        L[i][j] = Math.sqrt(s)
      } else {
        L[i][j] = s / L[j][j]
      }
    }
  }
  const y = new Float64Array(n)
  for (let i = 0; i < n; ++i) {
    let s = b[i]
    for (let k = 0; k < i; ++k) s -= L[i][k] * y[k]
    y[i] = s / L[i][i]
  }
  const x = new Float64Array(n)
  for (let i = n - 1; i >= 0; --i) {
    let s = y[i]
    for (let k = i + 1; k < n; ++k) s -= L[k][i] * x[k]
    x[i] = s / L[i][i]
  }
  return x
}

const ANGLE_LIMIT = Math.PI - 0.05
const RIGIDITY_TOLERANCE = 1e-9

class RigidPanelState {
  // data: { restVertices, restNormals, root, hinges, scaleD }
  // hinges entries: { a, b, pa0, pa1, pb0, pb1, p0, p1, axis }
  constructor (data) {
    this.restVertices = data.restVertices.map((poly) => poly.map((v) => vcopy(v)))
    this.restNormals = data.restNormals.map((n) => vnormalize(n))
    this.root = data.root
    this.scaleD = data.scaleD
    this.hingeDefs = data.hinges.map((h) => ({
      a: h.a,
      b: h.b,
      pa0: h.pa0, pa1: h.pa1,
      pb0: h.pb0, pb1: h.pb1,
      p0: vcopy(h.p0),
      p1: vcopy(h.p1),
      axis: vnormalize(h.axis)
    }))
    this.panelCount_ = this.restVertices.length
    this.hingeCount_ = this.hingeDefs.length

    // committed poses: identity quaternion, zero translation per panel
    this.poses = this.restVertices.map(() => ({ q: [0, 0, 0, 1], t: [0, 0, 0] }))
    this.rotations = this.poses.map(() => qToRotation(this.poses[0].q))

    this.diagnostics_ = {
      closureResidual: 0,
      angleResidual: 0,
      iterations: 0,
      acceptedSteps: 0,
      converged: true
    }
    this.angles_ = this.computeAngles_()
  }

  panelCount () { return this.panelCount_ }
  hingeCount () { return this.hingeCount_ }

  // Compute the real rest-pose residuals once; the rest geometry is required
  // (and validated) to close, so the initial report is converged with zero work.
  initializeDiagnostics () {
    const free = new Float64Array(this.hingeCount_)
    free.fill(NaN)
    const ev = this.evaluate_(free)
    this.diagnostics_ = {
      closureResidual: ev.failed ? NaN : ev.closureMax / this.scaleD,
      angleResidual: 0,
      iterations: 0,
      acceptedSteps: 0,
      converged: !ev.failed && ev.closureMax / this.scaleD <= RIGIDITY_TOLERANCE
    }
  }

  diagnostics () {
    return {
      closureResidual: this.diagnostics_.closureResidual,
      angleResidual: this.diagnostics_.angleResidual,
      iterations: this.diagnostics_.iterations,
      acceptedSteps: this.diagnostics_.acceptedSteps,
      converged: this.diagnostics_.converged
    }
  }

  // independent copies of the 16-entry column-major rest->world matrices
  panelTransforms () {
    return this.poses.map((pose, p) => this.poseMatrix_(pose, this.rotations[p]))
  }

  angles () {
    return this.angles_.slice()
  }

  poseMatrix_ (pose, R) {
    const t = pose.t
    // column-major: entry [4*col + row]
    return [
      R[0], R[3], R[6], 0,
      R[1], R[4], R[7], 0,
      R[2], R[5], R[8], 0,
      t[0], t[1], t[2], 1
    ]
  }

  worldPoint_ (p, vertex) {
    const pose = this.poses[p]
    const R = this.rotations[p]
    const rest = this.restVertices[p][vertex]
    return vadd(rApply(R, rest), pose.t)
  }

  worldNormal_ (p) {
    return rApply(this.rotations[p], this.restNormals[p])
  }

  // the hinge axis is defined on panel a and rides along with panel a's pose
  worldAxis_ (h) {
    return rApply(this.rotations[h.a], h.axis)
  }

  computeAngles_ () {
    return this.hingeDefs.map((h) => {
      const na = this.worldNormal_(h.a)
      const nb = this.worldNormal_(h.b)
      const cross = vcross(na, nb)
      return Math.atan2(vdot(this.worldAxis_(h), cross), vdot(na, nb))
    })
  }

  // Full residual evaluation of the working poses.
  // drivers: Float64Array(m) of target angles, NaN where the hinge is free.
  // Builds normal equations J'J d = -J'r directly (closure rows scaled by 1/D).
  evaluate_ (drivers) {
    const n = this.panelCount_
    const m = this.hingeCount_
    const cols = n * 6
    const D = this.scaleD
    const JtJ = Array.from({ length: cols }, () => new Float64Array(cols))
    const Jtr = new Float64Array(cols)

    let closureMax = 0
    let angleMax = 0
    let rigidity = 0

    // normal equations J'J d = -J'r are accumulated as J'J d = J'(-r).
    // Every row is scaled by the same factor on its residual AND its Jacobian
    // entries, so JtJ and Jtr stay dimensionally consistent.
    const addRow = (entries, residual, scale = 1) => {
      const neg = -residual * scale
      for (const [ci, viRaw] of entries) {
        const vi = viRaw * scale
        Jtr[ci] += vi * neg
        for (const [cj, vjRaw] of entries) {
          if (cj >= ci) JtJ[ci][cj] += vi * (vjRaw * scale)
        }
      }
    }

    // ---- closure: both shared endpoints of every hinge must coincide ----
    for (let h = 0; h < m; ++h) {
      const def = this.hingeDefs[h]
      const pairs = [
        [def.a, def.pa0, def.b, def.pb1],
        [def.a, def.pa1, def.b, def.pb0]
      ]
      for (const [pa, va, pb, vb] of pairs) {
        const xa = this.worldPoint_(pa, va)
        const xb = this.worldPoint_(pb, vb)
        const diff = vsub(xa, xb)
        // reported closure error is the full Euclidean endpoint distance
        closureMax = Math.max(closureMax, vnorm(diff))
        // derivative of T_P p w.r.t. world rotation omega: e_k x (R p);
        // derivative w.r.t. translation: e_k
        const crossA = rApply(this.rotations[pa], this.restVertices[pa][va])
        const crossB = rApply(this.rotations[pb], this.restVertices[pb][vb])
        for (let k = 0; k < 3; ++k) {
          const entries = [
            [pa * 6 + ((k + 1) % 3), crossA[(k + 2) % 3]],
            [pa * 6 + ((k + 2) % 3), -crossA[(k + 1) % 3]],
            [pa * 6 + 3 + k, 1],
            [pb * 6 + ((k + 1) % 3), -crossB[(k + 2) % 3]],
            [pb * 6 + ((k + 2) % 3), crossB[(k + 1) % 3]],
            [pb * 6 + 3 + k, -1]
          ]
          addRow(entries, diff[k], 1 / D)
        }
      }
    }

    // ---- driven dihedral angles are hard constraints ----
    const angles = new Float64Array(m)
    for (let h = 0; h < m; ++h) {
      const def = this.hingeDefs[h]
      const na = this.worldNormal_(def.a)
      const nb = this.worldNormal_(def.b)
      const axis = this.worldAxis_(def)
      const cross = vcross(na, nb)
      const y = vdot(axis, cross)
      const x = vdot(na, nb)
      const angle = Math.atan2(y, x)
      angles[h] = angle
      if (Number.isNaN(drivers[h])) continue
      const residual = angle - drivers[h]
      angleMax = Math.max(angleMax, Math.abs(residual))
      const denom = x * x + y * y
      if (!(denom > 1e-12)) {
        return { failed: true, reason: 'ANGLE_BRANCH_LIMIT', angles, closureMax, angleMax }
      }
      // d atan2(y,x), with y = axis.(na x nb), x = na.nb:
      //   grad_na  = (x (nb x axis) - y nb) / denom
      //   grad_nb  = (x (axis x na) - y na) / denom
      //   grad_axis = x (na x nb) / denom
      const ga = vsub(vscale(vcross(nb, axis), x / denom), vscale(nb, y / denom))
      const gb = vsub(vscale(vcross(axis, na), x / denom), vscale(na, y / denom))
      const gAxis = vscale(cross, x / denom)
      // d(R v)/d omega = omega x (R v); scalar g.(omega x v) = (v x g).omega.
      // the axis rides on panel a, so its gradient adds to panel a's column
      const colA = vadd(vcross(na, ga), vcross(axis, gAxis))
      const colB = vcross(nb, gb)
      const entries = [
        [def.a * 6, colA[0]], [def.a * 6 + 1, colA[1]], [def.a * 6 + 2, colA[2]],
        [def.b * 6, colB[0]], [def.b * 6 + 1, colB[1]], [def.b * 6 + 2, colB[2]]
      ]
      addRow(entries, residual)
    }

    // ---- rigidity is checked, never repaired with shear or scale ----
    for (let p = 0; p < n; ++p) {
      const R = this.rotations[p]
      for (let i = 0; i < 3; ++i) {
        for (let j = 0; j < 3; ++j) {
          let dot = 0
          for (let k = 0; k < 3; ++k) dot += R[3 * k + i] * R[3 * k + j]
          rigidity = Math.max(rigidity, Math.abs(dot - (i === j ? 1 : 0)))
        }
      }
      const det = R[0] * (R[4] * R[8] - R[5] * R[7]) -
        R[3] * (R[1] * R[8] - R[2] * R[6]) +
        R[6] * (R[1] * R[5] - R[2] * R[4])
      rigidity = Math.max(rigidity, Math.abs(det - 1))
    }

    // mirror the symmetric triangle of JtJ and pin the root panel
    for (let i = 0; i < cols; ++i) {
      for (let j = i + 1; j < cols; ++j) JtJ[j][i] = JtJ[i][j]
    }
    for (let k = 0; k < 6; ++k) {
      for (let j = 0; j < cols; ++j) {
        JtJ[k][j] = 0
        JtJ[j][k] = 0
      }
      JtJ[k][k] = 1
      Jtr[k] = 0
    }

    return {
      failed: false,
      JtJ, Jtr, cols,
      closureMax,
      angleMax,
      rigidity,
      angles,
      scaledNorm: Math.sqrt(this.arrayDot_(Jtr, Jtr))
    }
  }

  arrayDot_ (a, b) {
    let s = 0
    for (let i = 0; i < a.length; ++i) s += a[i] * b[i]
    return s
  }

  snapshotPoses_ () {
    return this.poses.map((pose) => ({ q: pose.q.slice(), t: pose.t.slice() }))
  }

  restorePoses_ (snapshot) {
    this.poses = snapshot.map((pose) => ({ q: pose.q.slice(), t: pose.t.slice() }))
    this.refreshRotations_()
  }

  refreshRotations_ () {
    this.rotations = this.poses.map((pose) => qToRotation(pose.q))
  }

  // apply a world-frame twist delta (6 per panel: omega, translation delta)
  applyStep_ (delta, alpha) {
    const n = this.panelCount_
    for (let p = 0; p < n; ++p) {
      const omega = [delta[6 * p] * alpha, delta[6 * p + 1] * alpha, delta[6 * p + 2] * alpha]
      const dv = [delta[6 * p + 3] * alpha, delta[6 * p + 4] * alpha, delta[6 * p + 5] * alpha]
      const angle = vnorm(omega)
      const pose = this.poses[p]
      if (angle > 0) {
        const inc = qAxisAngle(vscale(omega, 1 / angle), angle)
        pose.q = qNormalize(qMultiply(inc, pose.q))
      }
      pose.t = vadd(pose.t, dv)
    }
    this.refreshRotations_()
  }

  // Tangent predictor: at an already-converged pose, the normal equations built
  // for the next sub-target reduce to J'J v = J'(target-current), whose least
  // squares solution is the first-order (tangent) move along the solution path.
  // Returns false when the local Jacobian loses rank.
  predict_ (subDrivers) {
    const ev = this.evaluate_(subDrivers)
    if (ev.failed) return false
    const step = choleskySolve(ev.JtJ.map((row) => row.slice()), ev.Jtr, ev.cols)
    if (!step) return false
    this.applyStep_(step, 1)
    return true
  }

  // Newton correction on the working poses, consuming part of the shared
  // iteration budget. Returns { ok, iterations, reason, evaluation }.
  correct_ (drivers, budget, tolerance) {
    let iterations = 0
    let damping = 0
    let ev = this.evaluate_(drivers)
    const converged = (e) => !e.failed &&
      e.closureMax / this.scaleD <= tolerance &&
      e.angleMax <= tolerance &&
      e.rigidity <= RIGIDITY_TOLERANCE
    if (converged(ev)) return { ok: true, iterations: 0, evaluation: ev }

    while (iterations < budget) {
      let step = null
      let rankFailure = false
      while (damping <= 1e8) {
        const A = ev.JtJ.map((row) => row.slice())
        if (damping > 0) {
          for (let i = 0; i < ev.cols; ++i) {
            if (i >= 6) A[i][i] += damping * Math.max(1, ev.JtJ[i][i])
          }
        }
        step = choleskySolve(A, ev.Jtr, ev.cols)
        if (step) break
        rankFailure = true
        damping = damping === 0 ? 1e-12 : damping * 100
      }
      if (!step) {
        return { ok: false, iterations, reason: 'RANK_DEFICIENT', evaluation: ev }
      }

      const before = this.snapshotPoses_()
      const norm0 = ev.scaledNorm
      let accepted = false
      let alpha = 1
      for (let trial = 0; trial < 12; ++trial) {
        this.restorePoses_(before)
        this.applyStep_(step, alpha)
        const candidate = this.evaluate_(drivers)
        if (!candidate.failed && candidate.scaledNorm < norm0 - 1e-9 * alpha * norm0) {
          ev = candidate
          accepted = true
          break
        }
        alpha *= 0.5
      }
      if (!accepted) {
        this.restorePoses_(before)
        if (rankFailure) {
          return { ok: false, iterations, reason: 'RANK_DEFICIENT', evaluation: ev }
        }
        damping = damping === 0 ? 1e-12 : damping * 10
        if (damping > 1e8) {
          return { ok: false, iterations, reason: 'UNREACHABLE_TARGET', evaluation: ev }
        }
        continue
      }
      damping = Math.max(0, damping * 0.1)
      iterations += 1
      if (converged(ev)) return { ok: true, iterations, evaluation: ev }
    }
    return { ok: false, iterations, reason: 'ITERATION_BUDGET_EXHAUSTED', evaluation: ev }
  }

  // Continue from the committed pose along linear driven-angle paths.
  // driven: array of { hinge, angle } already validated by the session.
  advance (driven, options) {
    const m = this.hingeCount_
    const drivers = new Float64Array(m)
    drivers.fill(NaN)
    const startAngles = this.angles_.slice()
    let maxDelta = 0
    for (const { hinge, angle } of driven) {
      drivers[hinge] = angle
      maxDelta = Math.max(maxDelta, Math.abs(angle - startAngles[hinge]))
    }

    const initialH = maxDelta > 0 ? Math.min(1, options.maxAngleStep / maxDelta) : 1
    const committed = this.snapshotPoses_()

    // empty path: keep the committed pose and re-publish, still consuming a version
    if (driven.length === 0) {
      const free = new Float64Array(m)
      free.fill(NaN)
      const ev = this.evaluate_(free)
      this.diagnostics_ = {
        closureResidual: ev.closureMax / this.scaleD,
        angleResidual: 0,
        iterations: 0,
        acceptedSteps: 0,
        converged: true
      }
      return { ok: true, reason: '', diagnostics: this.diagnostics() }
    }

    // identical target: the committed pose already satisfies every driver, so
    // re-publish it without any predictor arithmetic (zero drift, zero work)
    const here = this.evaluate_(drivers)
    if (!here.failed &&
      here.closureMax / this.scaleD <= options.tolerance &&
      here.angleMax <= options.tolerance &&
      here.rigidity <= RIGIDITY_TOLERANCE) {
      this.diagnostics_ = {
        closureResidual: here.closureMax / this.scaleD,
        angleResidual: here.angleMax,
        iterations: 0,
        acceptedSteps: 0,
        converged: true
      }
      this.angles_ = Array.from(here.angles)
      return { ok: true, reason: '', diagnostics: this.diagnostics() }
    }

    const working = committed.map((pose) => ({ q: pose.q.slice(), t: pose.t.slice() }))
    this.poses = working
    this.refreshRotations_()

    let lambda = 0
    let h = initialH
    let acceptedSteps = 0
    let iterationsUsed = 0
    let prevAngles = startAngles.slice()
    let lastEvaluation = null

    const fail = (why, ev) => {
      this.restorePoses_(committed)
      const diag = {
        closureResidual: ev ? ev.closureMax / this.scaleD : this.diagnostics_.closureResidual,
        angleResidual: ev ? ev.angleMax : this.diagnostics_.angleResidual,
        iterations: iterationsUsed,
        acceptedSteps,
        converged: false
      }
      return { ok: false, reason: why, diagnostics: diag }
    }

    while (lambda < 1 - 1e-12) {
      if (acceptedSteps >= options.maxSteps) {
        return fail('STEP_BUDGET_EXHAUSTED', lastEvaluation)
      }
      h = Math.min(h, 1 - lambda)
      const nextLambda = lambda + h
      const subDrivers = new Float64Array(m)
      subDrivers.fill(NaN)
      for (const { hinge, angle } of driven) {
        subDrivers[hinge] = startAngles[hinge] + nextLambda * (angle - startAngles[hinge])
      }

      const remaining = options.maxIterations - iterationsUsed
      if (remaining <= 0) {
        return fail('ITERATION_BUDGET_EXHAUSTED', lastEvaluation)
      }
      const trialStart = this.snapshotPoses_()
      // tangent predictor, then damped-Newton correction on the same branch
      if (!this.predict_(subDrivers)) {
        this.restorePoses_(trialStart)
        h *= 0.5
        if (h < 1e-7) return fail('RANK_DEFICIENT', lastEvaluation)
        continue
      }
      const result = this.correct_(subDrivers, remaining, options.tolerance)
      iterationsUsed += result.iterations
      lastEvaluation = result.evaluation

      if (!result.ok) {
        // shrink the continuation step and retry from the last accepted pose
        this.restorePoses_(trialStart)
        h *= 0.5
        if (h < 1e-7) return fail(result.reason, result.evaluation)
        continue
      }

      // every hinge (driven or free) is limited to maxAngleStep per accepted step
      let angleJump = 0
      for (let k = 0; k < m; ++k) {
        angleJump = Math.max(angleJump, Math.abs(result.evaluation.angles[k] - prevAngles[k]))
      }
      if (angleJump > options.maxAngleStep * (1 + 1e-9)) {
        this.restorePoses_(trialStart)
        h *= 0.5
        if (h < 1e-7) return fail('STEP_SIZE_LIMIT', result.evaluation)
        continue
      }
      let outOfRange = false
      for (let k = 0; k < m; ++k) {
        if (!(Math.abs(result.evaluation.angles[k]) < ANGLE_LIMIT)) outOfRange = true
      }
      if (outOfRange) return fail('ANGLE_BRANCH_LIMIT', result.evaluation)

      lambda = nextLambda
      acceptedSteps += 1
      prevAngles = Array.from(result.evaluation.angles)
      h = initialH
    }

    // full path converged: publish the working pose
    const finalEv = this.evaluate_(drivers)
    if (finalEv.failed ||
      finalEv.closureMax / this.scaleD > options.tolerance ||
      finalEv.angleMax > options.tolerance ||
      finalEv.rigidity > RIGIDITY_TOLERANCE) {
      return fail('UNREACHABLE_TARGET', finalEv)
    }
    this.angles_ = Array.from(finalEv.angles)
    this.diagnostics_ = {
      closureResidual: finalEv.closureMax / this.scaleD,
      angleResidual: finalEv.angleMax,
      iterations: iterationsUsed,
      acceptedSteps,
      converged: true
    }
    return {
      ok: true,
      reason: '',
      diagnostics: this.diagnostics()
    }
  }
}

module.exports = RigidPanelState
