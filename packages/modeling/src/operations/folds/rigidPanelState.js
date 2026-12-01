'use strict'

/*
 * RigidPanelState — persistent solving state for createPanelFold sessions.
 *
 * Kinematic model
 * ---------------
 * Every convex source polygon is materialized (lazy geom3 transforms are applied
 * to an isolated snapshot) and becomes one zero-thickness rigid panel in a common
 * "rest" coordinate frame.  A session stores one proper SE(3) matrix per panel
 * mapping materialized rest points to the current world pose; the root panel is
 * always identity.
 *
 * Hinge h of record {a, b, edgeA, edgeB} defines its directed axis from the
 * start of a's edgeA to its end.  The two shared edges coincide with swapped
 * correspondence (a-start == b-end, a-end == b-start).  The signed dihedral
 * angle is
 *
 *   phi = atan2(axis . (n_a x n_b), n_a . n_b)
 *
 * with the unit normals taken from the original (materialized) winding, so the
 * sign is meaningful and is never replaced by an absolute value.
 *
 * For a chosen spanning tree of the hinge graph, every hinge angle phi[h]
 * determines the child panel pose through the exact revolute joint relation
 *
 *   T_b = T_a * H_h(phi[h]),
 *
 * where H_h(phi) is the rigid transform rotating the rest frame about a's
 * directed hinge line by (phi - phi0[h]), phi0 being the rest dihedral angle.
 * Non-tree (loop) hinges then supply six-dimensional relative-pose closure
 * residuals.  advance() drives a linear path in the driven angles with a
 * tangent predictor and a damped Gauss-Newton corrector, accepting only small
 * continuation sub-steps and committing the whole path atomically.
 */

const mat4 = require('../../maths/mat4')
const geom3Create = require('../../geometries/geom3/create')
const applyGeom3Transforms = require('../../geometries/geom3/applyTransforms')

const MAX_PANELS = 24
const MAX_VERTICES = 8
const MAX_HINGES = 48
const RIGIDITY_TOL = 1e-9
const ANGLE_LIMIT = Math.PI
const COINCIDENCE_REL_TOL = 1e-8
const CONVEX_REL_TOL = 1e-7
const FD_STEP = 1e-6
const SUBSTEP_ITER_CAP = 12
const MAX_HALVING = 6

// ---------------------------------------------------------------------------
// plain vector helpers (all vectors are plain number arrays)
// ---------------------------------------------------------------------------

const vSub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
const vAdd = (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
const vScale = (a, s) => [a[0] * s, a[1] * s, a[2] * s]
const vDot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const vCross = (a, b) => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0]
]
const vLength = (a) => Math.hypot(a[0], a[1], a[2])
const vDistance = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2])
const vNormalize = (a) => {
  const l = Math.hypot(a[0], a[1], a[2])
  if (!(l > 0) || !Number.isFinite(l)) return [0, 0, 0]
  return [a[0] / l, a[1] / l, a[2] / l]
}
const isFiniteNumber = (x) => typeof x === 'number' && Number.isFinite(x)

// Column-major mat4 helpers -------------------------------------------------

const transformPoint = (m, p) => [
  m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12],
  m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
  m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]
]

const transformDirection = (m, v) => [
  m[0] * v[0] + m[4] * v[1] + m[8] * v[2],
  m[1] * v[0] + m[5] * v[1] + m[9] * v[2],
  m[2] * v[0] + m[6] * v[1] + m[10] * v[2]
]

const multiplyMatrix = (a, b) => mat4.multiply(mat4.create(), a, b)

const invertMatrix = (m) => {
  const out = mat4.create()
  const result = mat4.invert(out, m)
  return result === null ? null : out
}

// Rotation about the directed line (anchor + unit axis) by delta radians,
// expressed in the common rest coordinate frame.
const hingeLineMatrix = (anchor, axis, delta) => {
  if (delta === 0) return mat4.create()
  const rotation = mat4.fromRotation(mat4.create(), delta, axis)
  const toAnchor = mat4.fromTranslation(mat4.create(), anchor)
  const fromAnchor = mat4.fromTranslation(mat4.create(), [-anchor[0], -anchor[1], -anchor[2]])
  const rotated = multiplyMatrix(rotation, fromAnchor)
  return multiplyMatrix(toAnchor, rotated)
}

// Rotation vector (axis * angle, signed) encoded by the upper 3x3 of a matrix.
const rotationVectorFromMatrix = (m) => {
  const trace = m[0] + m[5] + m[10]
  // Half of the antisymmetric part; for a pure rotation this equals sin(theta)*u.
  const qx = (m[8] - m[6]) * 0.5
  const qy = (m[2] - m[8]) * 0.5
  const qz = (m[1] - m[4]) * 0.5
  const qn = Math.hypot(qx, qy, qz)
  const cosAngle = Math.max(-1, Math.min(1, (trace - 1) * 0.5))
  const theta = Math.atan2(qn, cosAngle)
  if (qn < 1e-14 || theta < 1e-14) return [qx, qy, qz]
  const scale = theta / qn
  return [qx * scale, qy * scale, qz * scale]
}

// Newell normal of an ordered polygon (unit length).
const polygonNormal = (vertices) => {
  let nx = 0
  let ny = 0
  let nz = 0
  const n = vertices.length
  for (let i = 0; i < n; i++) {
    const a = vertices[i]
    const b = vertices[(i + 1) % n]
    nx += (a[1] - b[1]) * (a[2] + b[2])
    ny += (a[2] - b[2]) * (a[0] + b[0])
    nz += (a[0] - b[0]) * (a[1] + b[1])
  }
  return vNormalize([nx, ny, nz])
}

const signedDihedral = (axis, normalA, normalB) =>
  Math.atan2(vDot(axis, vCross(normalA, normalB)), vDot(normalA, normalB))

// Gaussian elimination with partial pivoting for a square system.
const gaussSolve = (matrix, rhs, pivotTol) => {
  const n = rhs.length
  const aug = matrix.map((row, i) => row.concat(rhs[i]))
  let scale = 0
  for (let i = 0; i < n; i++) for (let j = 0; j < n; j++) scale = Math.max(scale, Math.abs(aug[i][j]))
  const pivotThreshold = pivotTol * Math.max(1, scale)
  for (let col = 0; col < n; col++) {
    let pivot = col
    for (let row = col + 1; row < n; row++) {
      if (Math.abs(aug[row][col]) > Math.abs(aug[pivot][col])) pivot = row
    }
    if (Math.abs(aug[pivot][col]) <= pivotThreshold) return null
    if (pivot !== col) {
      const tmp = aug[col]
      aug[col] = aug[pivot]
      aug[pivot] = tmp
    }
    const pivotValue = aug[col][col]
    for (let row = col + 1; row < n; row++) {
      const factor = aug[row][col] / pivotValue
      if (factor === 0) continue
      for (let k = col; k <= n; k++) aug[row][k] -= factor * aug[col][k]
    }
  }
  const solution = new Array(n)
  for (let i = n - 1; i >= 0; i--) {
    let value = aug[i][n]
    for (let j = i + 1; j < n; j++) value -= aug[i][j] * solution[j]
    solution[i] = value / aug[i][i]
  }
  return solution
}

class RigidPanelState {
  /**
   * Build the persistent solver state from an isolated, materialized copy of a
   * geom3-like source and validated hinge records.  The caller's source is
   * never mutated: all vertices, colors, matrices and hinge fields are copied.
   */
  constructor(source, options = {}) {
    if (!source || typeof source !== 'object' || !Array.isArray(source.polygons)) {
      throw new TypeError('createPanelFold: source must be a geom3 object with a polygons array')
    }
    const root = options.root
    if (!Number.isInteger(root)) {
      throw new TypeError('createPanelFold: options.root must be an integer panel index')
    }
    const hingeInput = options.hinges
    if (!Array.isArray(hingeInput)) {
      throw new TypeError('createPanelFold: options.hinges must be an array')
    }
    if (hingeInput.length > MAX_HINGES) {
      throw new RangeError(`createPanelFold: at most ${MAX_HINGES} hinges are supported`)
    }

    // --- isolate the geom3 before materializing lazy transforms -------------
    const isolated = this._isolateSource(source)
    const panelCount = isolated.polygons.length
    if (panelCount < 1 || panelCount > MAX_PANELS) {
      throw new RangeError(`createPanelFold: expected 1..${MAX_PANELS} panels, got ${panelCount}`)
    }
    if (root < 0 || root >= panelCount) {
      throw new RangeError(`createPanelFold: root index ${root} is out of range (0..${panelCount - 1})`)
    }

    // Materialize on the private snapshot only.  applyTransforms() mutates the
    // geometry it is given, which is why the source itself must never be passed.
    applyGeom3Transforms(isolated)

    this.panelCountValue = panelCount
    this.root = root
    this.geomColor = Array.isArray(source.color) ? source.color.map((c) => c) : undefined
    this.faceColors = new Array(panelCount)
    this.rest = new Array(panelCount)

    let bboxDiag = 0
    const min = [Infinity, Infinity, Infinity]
    const max = [-Infinity, -Infinity, -Infinity]
    for (let i = 0; i < panelCount; i++) {
      const sourcePolygon = source.polygons[i]
      const materialized = isolated.polygons[i]
      if (!materialized || !Array.isArray(materialized.vertices)) {
        throw new Error(`createPanelFold: panel ${i} has no vertices after transform materialization`)
      }
      const vertices = materialized.vertices.map((v) => {
        if (!Array.isArray(v) || v.length < 3 || !isFiniteNumber(v[0]) || !isFiniteNumber(v[1]) || !isFiniteNumber(v[2])) {
          throw new TypeError(`createPanelFold: panel ${i} contains a non-finite 3D vertex`)
        }
        return [v[0], v[1], v[2]]
      })
      if (vertices.length < 3 || vertices.length > MAX_VERTICES) {
        throw new RangeError(`createPanelFold: panel ${i} must have 3..${MAX_VERTICES} corners, got ${vertices.length}`)
      }
      const normal = polygonNormal(vertices)
      if (vLength(normal) === 0 || !normal.every(Number.isFinite)) {
        throw new Error(`createPanelFold: panel ${i} is degenerate (zero area or non-finite normal)`)
      }
      this._validateConvexPlanar(i, vertices, normal)
      for (const p of vertices) {
        for (let k = 0; k < 3; k++) {
          if (p[k] < min[k]) min[k] = p[k]
          if (p[k] > max[k]) max[k] = p[k]
        }
      }
      this.rest[i] = { vertices, normal }
      if (sourcePolygon && Array.isArray(sourcePolygon.color)) {
        this.faceColors[i] = sourcePolygon.color.map((c) => c)
      }
    }
    bboxDiag = Math.hypot(max[0] - min[0], max[1] - min[1], max[2] - min[2])
    this.scaleD = Math.max(1, bboxDiag)

    // --- validate and normalize hinge records -----------------------------
    this.hinges = []
    const usedFaceEdges = new Set()
    for (let h = 0; h < hingeInput.length; h++) {
      const raw = hingeInput[h]
      if (!raw || typeof raw !== 'object') throw new TypeError(`hinges[${h}] must be an object`)
      const a = raw.a
      const b = raw.b
      const edgeA = raw.edgeA
      const edgeB = raw.edgeB
      if (!Number.isInteger(a) || !Number.isInteger(b)) {
        throw new TypeError(`hinges[${h}]: a and b must be integer panel indices`)
      }
      if (a < 0 || a >= panelCount || b < 0 || b >= panelCount) {
        throw new RangeError(`hinges[${h}]: panel index out of range`)
      }
      if (a === b) throw new RangeError(`hinges[${h}]: a panel cannot hinge to itself`)
      const na = this.rest[a].vertices.length
      const nb = this.rest[b].vertices.length
      if (!Number.isInteger(edgeA) || edgeA < 0 || edgeA >= na) {
        throw new RangeError(`hinges[${h}]: edgeA ${edgeA} is not a valid edge of panel ${a}`)
      }
      if (!Number.isInteger(edgeB) || edgeB < 0 || edgeB >= nb) {
        throw new RangeError(`hinges[${h}]: edgeB ${edgeB} is not a valid edge of panel ${b}`)
      }
      const keyA = `${a}:${edgeA}`
      const keyB = `${b}:${edgeB}`
      if (usedFaceEdges.has(keyA) || usedFaceEdges.has(keyB)) {
        throw new RangeError(`hinges[${h}]: a face edge can belong to at most one hinge`)
      }
      usedFaceEdges.add(keyA)
      usedFaceEdges.add(keyB)

      const va = this.rest[a].vertices
      const vb = this.rest[b].vertices
      const a0 = va[edgeA]
      const a1 = va[(edgeA + 1) % na]
      const b0 = vb[edgeB]
      const b1 = vb[(edgeB + 1) % nb]

      const lengthA = vDistance(a0, a1)
      const lengthB = vDistance(b0, b1)
      if (!(lengthA > 1e-12) || !(lengthB > 1e-12) || !Number.isFinite(lengthA) || !Number.isFinite(lengthB)) {
        throw new RangeError(`hinges[${h}]: shared edge has zero or non-finite length`)
      }
      // Swapped correspondence: a-start coincides with b-end, a-end with b-start.
      const tol = COINCIDENCE_REL_TOL * this.scaleD
      if (vDistance(a0, b1) > tol || vDistance(a1, b0) > tol) {
        throw new RangeError(
          `hinges[${h}]: shared edge endpoints do not coincide with the required swapped correspondence`
        )
      }
      const axis = vNormalize(vSub(a1, a0))
      if (vLength(axis) === 0) throw new Error(`hinges[${h}]: zero-length hinge axis`)
      const phi0 = signedDihedral(axis, this.rest[a].normal, this.rest[b].normal)

      this.hinges.push({
        a,
        b,
        edgeA,
        edgeB,
        axis,
        anchor: [a0[0], a0[1], a0[2]],
        a0: [a0[0], a0[1], a0[2]],
        a1: [a1[0], a1[1], a1[2]],
        b0: [b0[0], b0[1], b0[2]],
        b1: [b1[0], b1[1], b1[2]],
        phi0
      })
    }
    this.hingeCountValue = this.hinges.length

    // --- hinge graph, connectivity and spanning tree ------------------------
    const adjacency = Array.from({ length: panelCount }, () => [])
    this.hinges.forEach((hinge, h) => {
      adjacency[hinge.a].push({ h, other: hinge.b })
      adjacency[hinge.b].push({ h, other: hinge.a })
    })
    this.parent = new Array(panelCount).fill(-1)
    this.parentHinge = new Array(panelCount).fill(-1)
    this.traversal = [root]
    const visited = new Array(panelCount).fill(false)
    visited[root] = true
    const queue = [root]
    while (queue.length > 0) {
      const panel = queue.shift()
      for (const link of adjacency[panel]) {
        if (visited[link.other]) continue
        visited[link.other] = true
        this.parent[link.other] = panel
        this.parentHinge[link.other] = link.h
        this.traversal.push(link.other)
        queue.push(link.other)
      }
    }
    if (!visited.every(Boolean)) {
      throw new Error('createPanelFold: hinge graph is not connected (every panel must reach root)')
    }
    this.treeHinge = new Array(this.hinges.length).fill(false)
    for (let i = 1; i < this.traversal.length; i++) {
      this.treeHinge[this.parentHinge[this.traversal[i]]] = true
    }
    this.loopHinges = []
    for (let h = 0; h < this.hinges.length; h++) {
      if (!this.treeHinge[h]) this.loopHinges.push(h)
    }

    // --- committed state: the input pose is the initial branch --------------
    this.phi = this.hinges.map((h) => h.phi0)
    this.matrices = this.rest.map(() => mat4.create())
    this.version = 1
    const initialMetrics = this.evaluate(this.matrices, [])
    this.report = {
      closureResidual: initialMetrics.closure,
      angleResidual: 0,
      iterations: 0,
      acceptedSteps: 0,
      converged: initialMetrics.closure <= 1e-9 && initialMetrics.rigidity <= RIGIDITY_TOL
    }
  }

  // Deep-ish isolation of a geom3-like source: fresh polygon vertex arrays and
  // colors plus a cloned lazy transform matrix.  Nothing owned by the caller is
  // passed to applyTransforms or mutated.
  _isolateSource(source) {
    const polygons = source.polygons.map((polygon) => {
      if (!polygon || !Array.isArray(polygon.vertices)) {
        throw new TypeError('createPanelFold: every source polygon must have a vertices array')
      }
      const vertices = polygon.vertices.map((v) => {
        if (!Array.isArray(v) || v.length < 3) {
          throw new TypeError('createPanelFold: polygon vertices must be 3D arrays')
        }
        return [Number(v[0]), Number(v[1]), Number(v[2])]
      })
      return { vertices }
    })
    let transforms = mat4.create()
    if (Array.isArray(source.transforms)) {
      if (source.transforms.length !== 16 || !source.transforms.every(isFiniteNumber)) {
        throw new TypeError('createPanelFold: source.transforms must be a finite 16-entry matrix')
      }
      transforms = source.transforms.slice()
      const probe = mat4.create()
      if (mat4.invert(probe, transforms) === null) {
        throw new RangeError('createPanelFold: source.transforms must be finite and invertible')
      }
    }
    return { polygons, transforms }
  }

  _validateConvexPlanar(panelIndex, vertices, normal) {
    const n = vertices.length
    const scale = Math.max(1, ...vertices.flatMap((p) => p.map(Math.abs)))
    const planeTol = 1e-9 * scale * scale
    for (let i = 0; i < n; i++) {
      const d = vDot(vSub(vertices[i], vertices[0]), normal)
      if (Math.abs(d) > planeTol) {
        throw new Error(`createPanelFold: panel ${panelIndex} is not planar (vertex ${i} off plane by ${d})`)
      }
    }
    let sign = 0
    for (let i = 0; i < n; i++) {
      const e0 = vSub(vertices[(i + 1) % n], vertices[i])
      const e1 = vSub(vertices[(i + 2) % n], vertices[(i + 1) % n])
      const turn = vDot(vCross(e0, e1), normal)
      const magnitude = vLength(e0) * vLength(e1)
      if (magnitude > 0 && Math.abs(turn) > CONVEX_REL_TOL * magnitude) {
        const s = Math.sign(turn)
        if (sign === 0) sign = s
        else if (s !== sign) {
          throw new Error(`createPanelFold: panel ${panelIndex} is not convex (inconsistent turn at corner ${i})`)
        }
      }
    }
    // Positive area check via the Newell normal magnitude.
    if (vLength(normal) < 1e-12) {
      throw new Error(`createPanelFold: panel ${panelIndex} has zero area`)
    }
  }

  // -- public state accessors ------------------------------------------------

  panelCount() {
    return this.panelCountValue
  }

  hingeCount() {
    return this.hingeCountValue
  }

  diagnostics() {
    return { ...this.report }
  }

  // Signed hinge angles recomputed from the committed world geometry.
  angles() {
    return this.anglesFromMatrices(this.matrices)
  }

  // Independent owned geom3 in the current pose (identity output transform).
  geometry() {
    const geometry = geom3Create()
    if (this.geomColor !== undefined) geometry.color = this.geomColor.slice()
    geometry.polygons = this.rest.map((panel, i) => {
      const matrix = this.matrices[i]
      const vertices = panel.vertices.map((v) => transformPoint(matrix, v))
      const polygon = { vertices }
      const color = this.faceColors[i]
      if (color !== undefined) polygon.color = color.slice()
      return polygon
    })
    return geometry
  }

  // Fresh array of fresh column-major 16-entry matrices.
  panelTransforms() {
    return this.matrices.map((m) => Array.from(m))
  }

  // -- kinematics ------------------------------------------------------------

  // Exact forward kinematics for a complete angle vector using the spanning
  // tree.  Returns fresh matrices; M[root] is identity.
  forwardKinematics(phi) {
    const matrices = new Array(this.panelCountValue)
    matrices[this.root] = mat4.create()
    for (let i = 1; i < this.traversal.length; i++) {
      const panel = this.traversal[i]
      const h = this.parentHinge[panel]
      const hinge = this.hinges[h]
      const joint = hingeLineMatrix(hinge.anchor, hinge.axis, phi[h] - hinge.phi0)
      const parentMatrix = matrices[this.parent[panel]]
      if (hinge.a === this.parent[panel]) {
        // Record orientation a=parent, b=child: T_b = T_a * H.
        matrices[panel] = multiplyMatrix(parentMatrix, joint)
      } else {
        // Record orientation a=child, b=parent: T_a = T_b * H^{-1}.
        const inverse = invertMatrix(joint)
        if (inverse === null) throw new Error('internal: hinge joint matrix is not invertible')
        matrices[panel] = multiplyMatrix(parentMatrix, inverse)
      }
    }
    return matrices
  }

  anglesFromMatrices(matrices) {
    const result = new Array(this.hinges.length)
    for (let h = 0; h < this.hinges.length; h++) {
      const hinge = this.hinges[h]
      const axis = vNormalize(transformDirection(matrices[hinge.a], hinge.axis))
      const normalA = vNormalize(transformDirection(matrices[hinge.a], this.rest[hinge.a].normal))
      const normalB = vNormalize(transformDirection(matrices[hinge.b], this.rest[hinge.b].normal))
      result[h] = signedDihedral(axis, normalA, normalB)
    }
    return result
  }

  // Real spec metrics for a matrix set.  driveSpec is [{h, value}] for the
  // angles that are hard-driven at the current path parameter.
  evaluate(matrices, driveSpec) {
    const angles = this.anglesFromMatrices(matrices)
    let closure = 0
    for (let h = 0; h < this.hinges.length; h++) {
      const hinge = this.hinges[h]
      const ma = matrices[hinge.a]
      const mb = matrices[hinge.b]
      const d1 = vDistance(transformPoint(ma, hinge.a0), transformPoint(mb, hinge.b1))
      const d2 = vDistance(transformPoint(ma, hinge.a1), transformPoint(mb, hinge.b0))
      closure = Math.max(closure, d1 / this.scaleD, d2 / this.scaleD)
    }
    let angleResidual = 0
    for (const drive of driveSpec) {
      angleResidual = Math.max(angleResidual, Math.abs(angles[drive.h] - drive.value))
    }
    let rigidity = 0
    for (let i = 0; i < this.panelCountValue; i++) {
      const m = matrices[i]
      const c0 = [m[0], m[1], m[2]]
      const c1 = [m[4], m[5], m[6]]
      const c2 = [m[8], m[9], m[10]]
      rigidity = Math.max(
        rigidity,
        Math.abs(vDot(c0, c0) - 1),
        Math.abs(vDot(c1, c1) - 1),
        Math.abs(vDot(c2, c2) - 1),
        Math.abs(vDot(c0, c1)),
        Math.abs(vDot(c0, c2)),
        Math.abs(vDot(c1, c2)),
        Math.abs(m[3]), Math.abs(m[7]), Math.abs(m[11]), Math.abs(m[15] - 1)
      )
      const det = m[0] * (m[5] * m[10] - m[6] * m[9])
        - m[4] * (m[1] * m[10] - m[2] * m[9])
        + m[8] * (m[1] * m[6] - m[2] * m[5])
      rigidity = Math.max(rigidity, Math.abs(det - 1))
    }
    return { angles, closure, angleResidual, rigidity }
  }

  // Constraint residual vector at angle vector phi and current path values.
  // Rows: six relative-pose closure rows per non-tree hinge, then one absolute
  // angle row per driven hinge (in driveSpec order).
  residual(phi, driveSpec) {
    const matrices = this.forwardKinematics(phi)
    const rows = []
    for (const h of this.loopHinges) {
      const hinge = this.hinges[h]
      const joint = hingeLineMatrix(hinge.anchor, hinge.axis, phi[h] - hinge.phi0)
      const predictedB = multiplyMatrix(matrices[hinge.a], joint)
      const inversePredicted = invertMatrix(predictedB)
      if (inversePredicted === null) throw new Error('internal: predicted hinge pose is not invertible')
      const error = multiplyMatrix(inversePredicted, matrices[hinge.b])
      const rotationVector = rotationVectorFromMatrix(error)
      rows.push(rotationVector[0], rotationVector[1], rotationVector[2])
      rows.push(error[12] / this.scaleD, error[13] / this.scaleD, error[14] / this.scaleD)
    }
    for (const drive of driveSpec) {
      rows.push(phi[drive.h] - drive.value)
    }
    return { rows, matrices }
  }

  // Central-difference Jacobian of residual(phi, driveSpec) w.r.t. phi.
  jacobian(phi, driveSpec, baseRows) {
    const n = phi.length
    const m = baseRows.length
    const jacobian = Array.from({ length: m }, () => new Array(n).fill(0))
    const plus = phi.slice()
    const minus = phi.slice()
    for (let j = 0; j < n; j++) {
      plus[j] = phi[j] + FD_STEP
      minus[j] = phi[j] - FD_STEP
      const rp = this.residual(plus, driveSpec).rows
      const rm = this.residual(minus, driveSpec).rows
      for (let i = 0; i < m; i++) jacobian[i][j] = (rp[i] - rm[i]) / (2 * FD_STEP)
      plus[j] = phi[j]
      minus[j] = phi[j]
    }
    return jacobian
  }

  // Damped least-squares step solving J delta ~= rhs (rhs is the desired
  // residual target; for GN call with rhs = -r).
  _leastSquaresStep(jacobian, rhs, damping) {
    const n = this.hingeCountValue
    const a = Array.from({ length: n }, () => new Array(n).fill(0))
    const b = new Array(n).fill(0)
    for (let i = 0; i < jacobian.length; i++) {
      const row = jacobian[i]
      const ri = rhs[i]
      for (let j = 0; j < n; j++) {
        const jij = row[j]
        b[j] += jij * ri
        for (let k = j; k < n; k++) a[j][k] += jij * row[k]
      }
    }
    for (let j = 0; j < n; j++) {
      for (let k = 0; k < j; k++) a[j][k] = a[k][j]
    }
    let damp = damping
    for (let attempt = 0; attempt < 5; attempt++) {
      const matrix = a.map((row) => row.slice())
      for (let j = 0; j < n; j++) {
        const diagonal = Math.max(1, a[j][j])
        matrix[j][j] += 1e-12 * diagonal + damp * diagonal
      }
      const solution = gaussSolve(matrix, b.map((value) => -value), 1e-12)
      if (solution !== null) return solution
      damp *= 10
    }
    return null
  }

  // Correct one continuation sub-step at fixed path values.  Every actual
  // nonlinear correction (one Jacobian build + damped solve + line search)
  // consumes one unit of the shared iteration budget; plain convergence
  // evaluations do not.
  _correctSubstep(phiStart, driveSpec, tol, budget) {
    const solveTol = Math.min(tol, 1e-13)
    let phi = phiStart.slice()
    let damping = 1e-12
    let metrics = null
    let residualResult = this.residual(phi, driveSpec)
    metrics = this.evaluate(residualResult.matrices, driveSpec)

    if (metrics.closure <= solveTol && metrics.angleResidual <= solveTol && metrics.rigidity <= RIGIDITY_TOL) {
      return { status: 'converged', phi, metrics }
    }

    let stallRounds = 0
    let previousMerit = residualResult.rows.reduce((sum, r) => sum + r * r, 0)

    for (let correction = 0; correction < SUBSTEP_ITER_CAP; correction++) {
      if (budget.used >= budget.max) return { status: 'budget', phi, metrics }
      budget.used += 1

      const merit = previousMerit
      const jacobian = this.jacobian(phi, driveSpec, residualResult.rows)
      const step = this._leastSquaresStep(jacobian, residualResult.rows, damping)
      if (step === null) return { status: 'stalled', phi, metrics }

      // Backtracking line search on the residual merit.
      let accepted = false
      let trialPhi = null
      let trialResidual = null
      let trialMerit = Infinity
      let alpha = 1
      for (let line = 0; line < 8; line++) {
        const candidate = phi.map((value, j) => value + alpha * step[j])
        const candidateResidual = this.residual(candidate, driveSpec)
        const candidateMerit = candidateResidual.rows.reduce((sum, r) => sum + r * r, 0)
        if (Number.isFinite(candidateMerit) && candidateMerit < merit * (1 - 1e-4 * alpha) + 1e-30) {
          trialPhi = candidate
          trialResidual = candidateResidual
          trialMerit = candidateMerit
          accepted = true
          break
        }
        alpha *= 0.5
      }

      if (!accepted) {
        damping *= 10
        stallRounds += 1
        if (stallRounds >= 3) return { status: 'stalled', phi, metrics }
        continue
      }

      phi = trialPhi
      residualResult = trialResidual
      metrics = this.evaluate(residualResult.matrices, driveSpec)
      previousMerit = trialMerit
      damping = Math.max(damping / 3, 1e-14)

      if (metrics.closure <= solveTol && metrics.angleResidual <= solveTol && metrics.rigidity <= RIGIDITY_TOL) {
        return { status: 'converged', phi, metrics }
      }
      if (trialMerit >= merit * (1 - 1e-10)) {
        stallRounds += 1
        if (stallRounds >= 4) return { status: 'stalled', phi, metrics }
      } else {
        stallRounds = 0
      }
    }
    return { status: 'not-converged', phi, metrics }
  }

  // Validate and normalize advance options.  Throws on bad arguments.
  _normalizeOptions(options) {
    const o = options || {}
    if (typeof o !== 'object') throw new TypeError('advance: options must be an object')
    let tolerance = 1e-9
    if (o.tolerance !== undefined) {
      if (!isFiniteNumber(o.tolerance) || o.tolerance <= 0) {
        throw new RangeError('advance: options.tolerance must be a positive finite number')
      }
      tolerance = o.tolerance
    }
    let maxIterations = 100
    if (o.maxIterations !== undefined) {
      if (!Number.isInteger(o.maxIterations) || o.maxIterations <= 0) {
        throw new RangeError('advance: options.maxIterations must be a positive integer')
      }
      maxIterations = o.maxIterations
    }
    let maxSteps = 128
    if (o.maxSteps !== undefined) {
      if (!Number.isInteger(o.maxSteps) || o.maxSteps <= 0) {
        throw new RangeError('advance: options.maxSteps must be a positive integer')
      }
      maxSteps = o.maxSteps
    }
    let maxAngleStep = 0.1
    if (o.maxAngleStep !== undefined) {
      if (!isFiniteNumber(o.maxAngleStep) || o.maxAngleStep <= 0 || o.maxAngleStep > 0.25) {
        throw new RangeError('advance: options.maxAngleStep must be a finite number in (0, 0.25]')
      }
      maxAngleStep = o.maxAngleStep
    }
    return { tolerance, maxIterations, maxSteps, maxAngleStep }
  }

  // Main continuation entry point.  Commits only after the entire path has
  // been followed and independently verified; every failure leaves the committed
  // pose, matrices, angles, version and diagnostics untouched.
  advance(targets, options) {
    const opts = this._normalizeOptions(options)
    if (!Array.isArray(targets)) throw new TypeError('advance: targets must be an array')

    const driveHinges = []
    const seen = new Set()
    for (let i = 0; i < targets.length; i++) {
      const target = targets[i]
      if (!target || typeof target !== 'object') throw new TypeError(`targets[${i}] must be {hinge, angle}`)
      const hinge = target.hinge
      const angle = target.angle
      if (!Number.isInteger(hinge) || hinge < 0 || hinge >= this.hingeCountValue) {
        throw new RangeError(`targets[${i}]: hinge ${hinge} is out of range (0..${this.hingeCountValue - 1})`)
      }
      if (seen.has(hinge)) throw new TypeError(`advance: duplicate target for hinge ${hinge}`)
      seen.add(hinge)
      if (!isFiniteNumber(angle)) throw new TypeError(`targets[${i}]: angle must be a finite number`)
      if (angle < -ANGLE_LIMIT - 1e-12 || angle > ANGLE_LIMIT + 1e-12) {
        throw new RangeError(`targets[${i}]: angle ${angle} is outside the supported [-pi, pi] range`)
      }
      driveHinges.push({ h: hinge, end: angle })
    }

    // Empty (or effectively zero-motion) drive: keep the committed pose and
    // still publish a new version with a real report.
    const driveStart = driveHinges.map((d) => this.phi[d.h])
    const driveDelta = driveHinges.map((d, i) => d.end - driveStart[i])
    const maxDriveDelta = driveDelta.reduce((m, d) => Math.max(m, Math.abs(d)), 0)

    const committedMetrics = this.evaluate(this.matrices, driveHinges.map((d) => ({ h: d.h, value: d.end })))
    const committedMeetsTolerance = committedMetrics.closure <= opts.tolerance
      && committedMetrics.angleResidual <= opts.tolerance
      && committedMetrics.rigidity <= RIGIDITY_TOL
    // A target that coincides with the committed branch angle (within solver
    // precision) and already satisfies the tolerance is a zero-length path:
    // publish a new version without any correction and without touching the
    // committed pose.  Otherwise fall through to the continuation solver.
    if (targets.length === 0 || (maxDriveDelta < 1e-10 && committedMeetsTolerance)) {
      const diag = {
        closureResidual: committedMetrics.closure,
        angleResidual: targets.length === 0 ? 0 : committedMetrics.angleResidual,
        iterations: 0,
        acceptedSteps: 0,
        converged: committedMetrics.closure <= opts.tolerance
          && committedMetrics.angleResidual <= opts.tolerance
          && committedMetrics.rigidity <= RIGIDITY_TOL
      }
      this.report = diag
      this.version += 1
      return { ok: true, reason: null, diagnostics: { ...diag } }
    }

    const budget = { used: 0, max: opts.maxIterations }
    let phi = this.phi.slice()
    const previousAcceptedPhi = this.phi.slice()
    let t = 0
    let acceptedSteps = 0
    let lastMetrics = committedMetrics

    const attemptDiagnostics = (converged) => ({
      closureResidual: lastMetrics.closure,
      angleResidual: lastMetrics.angleResidual,
      iterations: budget.used,
      acceptedSteps,
      converged
    })

    const fail = (reason) => ({ ok: false, reason, diagnostics: attemptDiagnostics(false) })

    while (t < 1 - 1e-15) {
      if (acceptedSteps >= opts.maxSteps) {
        return fail(`advance: accepted step budget maxSteps=${opts.maxSteps} exhausted before reaching the target path`)
      }

      const remaining = 1 - t
      const stepParameterCap = opts.maxAngleStep / maxDriveDelta
      let dt = Math.min(remaining, stepParameterCap * 0.995)
      let substepAccepted = false
      let subPhi = phi
      let subMetrics = null

      for (let halving = 0; halving <= MAX_HALVING; halving++) {
        if (budget.used >= opts.maxIterations) {
          return fail(`advance: nonlinear iteration budget maxIterations=${opts.maxIterations} exhausted`)
        }
        const tNext = Math.min(1, t + dt)
        const dtActual = tNext - t
        const driveSpecAt = driveHinges.map((d, i) => ({ h: d.h, value: driveStart[i] + tNext * driveDelta[i] }))
        const driveSpecAtCurrent = driveHinges.map((d, i) => ({ h: d.h, value: driveStart[i] + t * driveDelta[i] }))

        // --- tangent predictor: linearize R(phi, t) and step along the path --
        let predictedPhi = phi
        try {
          const current = this.residual(phi, driveSpecAtCurrent)
          const currentJacobian = this.jacobian(phi, driveSpecAtCurrent, current.rows)
          const tangentRhs = new Array(current.rows.length).fill(0)
          const loopRowCount = this.loopHinges.length * 6
          for (let k = 0; k < driveHinges.length; k++) {
            // Linearization gives J delta = -R_t dt = driveDelta[k] * dtActual.
            tangentRhs[loopRowCount + k] = driveDelta[k] * dtActual
          }
          // _leastSquaresStep solves the correction convention J delta = -r,
          // so negate the tangent RHS to obtain J delta = tangentRhs.
          const tangentStep = this._leastSquaresStep(
            currentJacobian,
            tangentRhs.map((value) => -value),
            1e-12
          )
          if (tangentStep !== null && tangentStep.every(Number.isFinite)) {
            predictedPhi = phi.map((value, j) => value + tangentStep[j])
          }
        } catch (error) {
          predictedPhi = phi.slice()
        }

        // --- damped Gauss-Newton corrector at the new path parameter --------
        const corrected = this._correctSubstep(predictedPhi, driveSpecAt, opts.tolerance, budget)
        if (corrected.status === 'budget') {
          return fail(`advance: nonlinear iteration budget maxIterations=${opts.maxIterations} exhausted`)
        }
        subMetrics = corrected.metrics
        if (subMetrics) lastMetrics = subMetrics

        if (corrected.status !== 'converged') {
          dt *= 0.5
          if (dt < 1e-11 || halving === MAX_HALVING) {
            return fail('advance: no regular closed solution on the continuation branch '
              + '(conflicting drive angles, rank change, or insufficient corrector progress)')
          }
          continue
        }

        // Hard per-substep angle-change limit over ALL hinge angles.
        let maxAngleChange = 0
        for (let j = 0; j < phi.length; j++) {
          maxAngleChange = Math.max(maxAngleChange, Math.abs(corrected.phi[j] - previousAcceptedPhi[j]))
        }
        if (maxAngleChange > opts.maxAngleStep + 1e-10) {
          dt *= Math.min(0.5, (opts.maxAngleStep / maxAngleChange) * 0.9)
          if (dt < 1e-11 || halving === MAX_HALVING) {
            return fail('advance: continuation sub-step could not satisfy the maxAngleStep limit')
          }
          continue
        }

        subPhi = corrected.phi
        substepAccepted = true
        break
      }

      if (!substepAccepted) {
        return fail('advance: continuation sub-step failed after step-size reduction')
      }

      phi = subPhi
      for (let j = 0; j < phi.length; j++) previousAcceptedPhi[j] = phi[j]
      t = Math.min(1, t + dt)
      if (t >= 1 - 1e-15) t = 1
      acceptedSteps += 1
    }

    // --- final independent verification against the absolute targets --------
    const finalMatrices = this.forwardKinematics(phi)
    const finalDriveSpec = driveHinges.map((d) => ({ h: d.h, value: d.end }))
    const finalMetrics = this.evaluate(finalMatrices, finalDriveSpec)
    lastMetrics = finalMetrics

    if (![finalMetrics.closure, finalMetrics.angleResidual, finalMetrics.rigidity].every(Number.isFinite)) {
      return fail('advance: non-finite residuals at final pose')
    }
    if (finalMetrics.closure > opts.tolerance
      || finalMetrics.angleResidual > opts.tolerance
      || finalMetrics.rigidity > RIGIDITY_TOL) {
      return fail('advance: final pose did not meet closure/angle tolerance (no soft fit accepted)')
    }

    // --- atomic commit of the complete path ---------------------------------
    this.phi = phi
    this.matrices = finalMatrices
    this.report = {
      closureResidual: finalMetrics.closure,
      angleResidual: finalMetrics.angleResidual,
      iterations: budget.used,
      acceptedSteps,
      converged: true
    }
    this.version += 1
    return { ok: true, reason: null, diagnostics: { ...this.report } }
  }
}

module.exports = RigidPanelState
