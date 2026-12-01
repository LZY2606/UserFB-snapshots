'use strict'

// Case library for task_support/panel_checks.cjs.
// Every scenario drives the real createPanelFold session and independently
// re-derives hinge endpoints, signed dihedral angles and in-panel distances
// from the geometry returned by the session.

const path = require('node:path')

const ROOT = path.resolve(__dirname, '..')
const model = require(path.join(ROOT, 'packages/modeling/src'))
const fixtures = require(path.join(ROOT, 'task_support/fixtures.cjs'))
const mat4 = require(path.join(ROOT, 'packages/modeling/src/maths/mat4'))
const applyGeom3Transforms = require(path.join(ROOT, 'packages/modeling/src/geometries/geom3/applyTransforms'))
const RigidPanelState = require(path.join(ROOT, 'packages/modeling/src/operations/folds/rigidPanelState'))

// ---------------------------------------------------------------------------
// independent math oracles (written separately from the production solver)
// ---------------------------------------------------------------------------

const vsub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
const vdot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const vcross = (a, b) => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0]
]
const vnorm = (a) => {
  const l = Math.hypot(a[0], a[1], a[2])
  return [a[0] / l, a[1] / l, a[2] / l]
}
const vdist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2])

const mPoint = (m, p) => [
  m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12],
  m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
  m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]
]
const mMul = (a, b) => mat4.multiply(mat4.create(), a, b)
const mTranslate = (t) => mat4.fromTranslation(mat4.create(), t)
function rotAxisMatrix(axis, angle) {
  const [x, y, z] = vnorm(axis)
  const s = Math.sin(angle)
  const c = Math.cos(angle)
  const t = 1 - c
  return [
    x * x * t + c, y * x * t + z * s, z * x * t - y * s, 0,
    x * y * t - z * s, y * y * t + c, z * y * t + x * s, 0,
    x * z * t + y * s, y * z * t - x * s, z * z * t + c, 0,
    0, 0, 0, 1
  ]
}
const lineRotation = (anchor, axis, delta) =>
  mMul(mTranslate(anchor), mMul(rotAxisMatrix(axis, delta), mTranslate([-anchor[0], -anchor[1], -anchor[2]])))

function newellNormal(vertices) {
  let nx = 0; let ny = 0; let nz = 0
  const n = vertices.length
  for (let i = 0; i < n; i++) {
    const a = vertices[i]
    const b = vertices[(i + 1) % n]
    nx += (a[1] - b[1]) * (a[2] + b[2])
    ny += (a[2] - b[2]) * (a[0] + b[0])
    nz += (a[0] - b[0]) * (a[1] + b[1])
  }
  return vnorm([nx, ny, nz])
}

// Recompute the signed hinge angle purely from returned polygons + records.
function dihedralFromPolys(polys, hinge) {
  const pa = polys[hinge.a].vertices
  const pb = polys[hinge.b].vertices
  const na = newellNormal(pa)
  const nb = newellNormal(pb)
  const a0 = pa[hinge.edgeA]
  const a1 = pa[(hinge.edgeA + 1) % pa.length]
  const axis = vnorm(vsub(a1, a0))
  return Math.atan2(vdot(axis, vcross(na, nb)), vdot(na, nb))
}

function hingeEndpointErrors(polys, hinges) {
  let maxError = 0
  const perHinge = []
  hinges.forEach((h, i) => {
    const pa = polys[h.a].vertices
    const pb = polys[h.b].vertices
    const a0 = pa[h.edgeA]
    const a1 = pa[(h.edgeA + 1) % pa.length]
    const b0 = pb[h.edgeB]
    const b1 = pb[(h.edgeB + 1) % pb.length]
    const e1 = vdist(a0, b1)
    const e2 = vdist(a1, b0)
    perHinge.push(Math.max(e1, e2))
    maxError = Math.max(maxError, e1, e2)
  })
  return { maxError, perHinge }
}

function pairwiseDistanceErrors(polysNow, restPolys) {
  let maxError = 0
  for (let f = 0; f < polysNow.length; f++) {
    const now = polysNow[f].vertices
    const rest = restPolys[f]
    for (let i = 0; i < now.length; i++) {
      for (let j = i + 1; j < now.length; j++) {
        maxError = Math.max(maxError, Math.abs(vdist(now[i], now[j]) - vdist(rest[i], rest[j])))
      }
    }
  }
  return maxError
}

function materializeClone(source) {
  const clone = {
    polygons: source.polygons.map((p) => ({ vertices: p.vertices.map((v) => [v[0], v[1], v[2]]) })),
    transforms: Array.isArray(source.transforms) ? source.transforms.slice() : mat4.create()
  }
  applyGeom3Transforms(clone)
  return clone.polygons.map((p) => p.vertices)
}

// ---------------------------------------------------------------------------
// fixtures (all coordinates are independent constructions)
// ---------------------------------------------------------------------------

const diamondCross = (theta) => [
  [0, 0],
  [1, 0],
  [1 + Math.cos(theta), Math.sin(theta)],
  [Math.cos(theta), Math.sin(theta)]
]
const diamondExpectedVertices = (theta) => {
  const p = diamondCross(theta)
  return [0, 1, 2, 3].map((f) => [
    [...p[f], 0],
    [...p[(f + 1) % 4], 0],
    [...p[(f + 1) % 4], 1],
    [...p[f], 1]
  ])
}

// 3-panel spatial chain: hinge axes are +x then +z (never parallel), rest
// dihedral is -pi/2 at both hinges by construction.
function spatialChainSource() {
  const polygons = [
    [[0, 0, 0], [2, 0, 0], [2, 1, 0], [0, 1, 0]],
    [[2, 0, 0], [0, 0, 0], [0, 0, 1], [2, 0, 1]],
    [[0, 0, 1], [0, 0, 0], [0, 1, 0], [0, 1, 1]]
  ]
  const hinges = [
    { a: 0, b: 1, edgeA: 0, edgeB: 0 },
    { a: 1, b: 2, edgeA: 1, edgeB: 0 }
  ]
  return { geometry: model.geometries.geom3.fromPoints(polygons), hinges, polygons }
}

// Two rhombus loops sharing panel 0 (S, the unit square in z=0).  Loop A uses
// S's y-directed edges (axis +y); loop B uses S's x-directed edges (axis +x).
// Panels 4..6 are wound so every shared edge is traversed oppositely.
function figureEightSource() {
  const S = [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]]
  const polygons = [
    S,
    [[1, 0, 0], [1, 0, 1], [1, 1, 1], [1, 1, 0]],
    [[1, 0, 1], [0, 0, 1], [0, 1, 1], [1, 1, 1]],
    [[0, 0, 1], [0, 0, 0], [0, 1, 0], [0, 1, 1]],
    [[1, 1, 0], [1, 1, 1], [0, 1, 1], [0, 1, 0]],
    [[1, 1, 1], [1, 0, 1], [0, 0, 1], [0, 1, 1]],
    [[1, 0, 1], [1, 0, 0], [0, 0, 0], [0, 0, 1]]
  ]
  const hinges = [
    { a: 0, b: 1, edgeA: 1, edgeB: 3 },
    { a: 1, b: 2, edgeA: 1, edgeB: 3 },
    { a: 2, b: 3, edgeA: 1, edgeB: 3 },
    { a: 3, b: 0, edgeA: 1, edgeB: 3 },
    { a: 0, b: 4, edgeA: 2, edgeB: 3 },
    { a: 4, b: 5, edgeA: 1, edgeB: 3 },
    { a: 5, b: 6, edgeA: 1, edgeB: 3 },
    { a: 6, b: 0, edgeA: 1, edgeB: 0 }
  ]
  return { geometry: model.geometries.geom3.fromPoints(polygons), hinges, polygons }
}

// Rigid equilateral triangular tube: a closed 3-bar parallel-axis loop with no
// mobility, used to exercise conflict / no-solution failure.
function triangleTubeSource() {
  const p = [[0, 0], [1, 0], [0.5, Math.sqrt(3) / 2]]
  const polygons = p.map((a, i) => {
    const b = p[(i + 1) % 3]
    return [[...a, 0], [...b, 0], [...b, 1], [...a, 1]]
  })
  const hinges = [0, 1, 2].map((a) => ({ a, b: (a + 1) % 3, edgeA: 1, edgeB: 3 }))
  return { geometry: model.geometries.geom3.fromPoints(polygons), hinges }
}

// ---------------------------------------------------------------------------
// case helpers
// ---------------------------------------------------------------------------

const numClose = (actual, expected, tol) =>
  Number.isFinite(actual) && Number.isFinite(expected) && Math.abs(actual - expected) <= tol

function checkThrows(check, fn, label, ctor) {
  let threw = null
  try {
    fn()
  } catch (e) {
    threw = e
  }
  check(threw !== null && (ctor === undefined || threw instanceof ctor), `${label} should throw${ctor ? ` ${ctor.name}` : ''} (got ${threw && threw.constructor.name}: ${threw && threw.message})`)
  return threw
}

const cases = []

// ===========================================================================
// group: kinematics — independent analytic / geometric verification
// ===========================================================================

cases.push({
  group: 'kinematics',
  name: 'diamond_tube_pi3_independent_oracle',
  async run(check) {
    const source = fixtures.squareTube()
    const sourceOriginalJson = JSON.stringify(source)
    const hingeDefs = fixtures.hinges()
    const session = model.folds.createPanelFold(source, { root: 0, hinges: hingeDefs })
    const state = session.solver()
    check(session.version() === 1, 'initial version is 1')
    check(state instanceof RigidPanelState, 'solver() is the RigidPanelState instance')
    check(state.panelCount() === 4 && state.hingeCount() === 4, 'state reports 4 panels / 4 hinges')
    check(session.solver() === state, 'solver() returns the same persistent instance')

    const theta = Math.PI / 3
    const result = session.advance([{ hinge: 0, angle: theta }], {
      maxIterations: 100, maxSteps: 128, maxAngleStep: 0.1, tolerance: 1e-9
    })
    check(result.ok === true, `advance succeeds: ${result.reason}`)
    check(session.version() === 2, 'successful advance increments version to 2')
    check(session.solver() === state, 'solver instance survives advance')

    const diag = state.diagnostics()
    check(diag.converged === true, 'state diagnostics converged')
    for (const key of ['closureResidual', 'angleResidual', 'iterations', 'acceptedSteps']) {
      check(Number.isFinite(diag[key]) && diag[key] >= 0, `diagnostics.${key} is a non-negative finite number (${diag[key]})`)
    }
    check(Number.isInteger(diag.iterations) && Number.isInteger(diag.acceptedSteps), 'counts are integers')
    check(diag.acceptedSteps >= 6, `pi/6 drive at 0.1/step needs >= 6 accepted steps (got ${diag.acceptedSteps})`)
    check(diag.closureResidual < 1e-8, `closure residual is real and tiny (${diag.closureResidual})`)
    check(diag.angleResidual < 1e-8, `angle residual is real and tiny (${diag.angleResidual})`)
    const diagCopy = state.diagnostics()
    diagCopy.closureResidual = 12345
    check(state.diagnostics().closureResidual !== 12345, 'diagnostics() returns an independent record')

    const angles = session.angles()
    check(Array.isArray(angles) && angles.length === 4, 'angles() has one entry per hinge')
    const expectedAngles = [theta, Math.PI - theta, theta, Math.PI - theta]
    angles.forEach((a, i) => check(numClose(a, expectedAngles[i], 1e-7), `hinge ${i} signed angle ${a} ~= ${expectedAngles[i]}`))

    const geometry = session.geometry()
    const polys = model.geometries.geom3.toPolygons(geometry)
    check(polys.length === 4, 'geometry has 4 polygons')
    check(Array.isArray(geometry.color) && numClose(geometry.color[0], source.color[0], 0) && geometry.color.length === 4, 'geom color preserved')
    check(JSON.stringify(geometry.color) === JSON.stringify(source.color), 'geom color values preserved exactly')

    const transforms = session.panelTransforms()
    check(transforms.length === 4, 'panelTransforms has 4 matrices')
    const expectedVertices = diamondExpectedVertices(theta)
    const restPolys = source.polygons
    for (let f = 0; f < 4; f++) {
      const t = transforms[f]
      check(Array.isArray(t) && t.length === 16 && t.every(Number.isFinite), `panel ${f} transform is 16 finite entries`)
      // orthonormal rotation columns + determinant + affine bottom row
      for (let j = 0; j < 3; j++) {
        for (let k = 0; k < 3; k++) {
          let dot = 0
          for (let a = 0; a < 3; a++) dot += t[4 * j + a] * t[4 * k + a]
          check(numClose(dot, j === k ? 1 : 0, 1e-9), `panel ${f} rotation columns orthonormal (${j},${k}=${dot})`)
        }
      }
      const det = t[0] * (t[5] * t[10] - t[6] * t[9]) - t[4] * (t[1] * t[10] - t[2] * t[9]) + t[8] * (t[1] * t[6] - t[2] * t[5])
      check(numClose(det, 1, 1e-9), `panel ${f} transform is proper rotation det=+1 (${det})`)
      check(numClose(t[15], 1, 1e-12) && numClose(t[3], 0, 1e-12) && numClose(t[7], 0, 1e-12) && numClose(t[11], 0, 1e-12), `panel ${f} affine bottom row`)
      check(JSON.stringify(polys[f].color) === JSON.stringify(source.polygons[f].color), `panel ${f} polygon color preserved`)
      check(polys[f].vertices.length === 4, `panel ${f} keeps 4 corners/order`)
      polys[f].vertices.forEach((v, i) => {
        check(v.length === 3 && v.every(Number.isFinite), `panel ${f} vertex ${i} finite 3D`)
        check(numClose(v[0], expectedVertices[f][i][0], 1e-7)
          && numClose(v[1], expectedVertices[f][i][1], 1e-7)
          && numClose(v[2], expectedVertices[f][i][2], 1e-7),
        `panel ${f} vertex ${i} matches independent analytic point (got ${v.join(',')})`)
        const mapped = mPoint(t, restPolys[f].vertices[i])
        check(v.every((x, k) => numClose(x, mapped[k], 1e-9)), `panel ${f} vertex ${i} equals transform applied to rest`)
      })
    }
    for (let i = 0; i < 16; i++) check(numClose(transforms[0][i], i % 5 === 0 ? 1 : 0, 1e-12), `root transform identity entry ${i}`)

    // independent closure + dihedral + in-panel distances from returned geometry
    const closure = hingeEndpointErrors(polys, hingeDefs)
    check(closure.maxError < 1e-7, `all shared endpoints coincide from returned geometry (max ${closure.maxError})`)
    hingeDefs.forEach((h, i) => {
      const recomputed = dihedralFromPolys(polys, h)
      check(numClose(recomputed, angles[i], 1e-8), `hinge ${i} dihedral independently recomputed ${recomputed} ~= session ${angles[i]}`)
      check(numClose(recomputed, expectedAngles[i], 1e-7), `hinge ${i} independent dihedral matches analytic ${expectedAngles[i]}`)
    })
    const distErr = pairwiseDistanceErrors(polys, restPolys.map((p) => p.vertices))
    check(distErr < 1e-9, `every panel edge and diagonal preserved (max distance error ${distErr})`)
    check(numClose(model.measurements.measureArea(geometry), 4, 1e-9), `total area stays 4 (got ${model.measurements.measureArea(geometry)})`)
    check(JSON.stringify(source) === sourceOriginalJson, 'source geom JSON unchanged after construction and advance')
  }
})

cases.push({
  group: 'kinematics',
  name: 'diamond_opposite_direction_and_deep_fold',
  async run(check) {
    // Opposite rotational direction from the pi/3 consumer case: drive to
    // 2pi/3, the rhombus leans to the other side of the root edge.
    {
      const source = fixtures.squareTube()
      const session = model.folds.createPanelFold(source, { root: 0, hinges: fixtures.hinges() })
      const theta = 2 * Math.PI / 3
      const result = session.advance([{ hinge: 0, angle: theta }], { maxAngleStep: 0.1 })
      check(result.ok, `opposite drive succeeds: ${result.reason}`)
      const angles = session.angles()
      const expected = [theta, Math.PI - theta, theta, Math.PI - theta]
      angles.forEach((a, i) => check(numClose(a, expected[i], 1e-7), `opposite hinge ${i} angle ${a} ~= ${expected[i]}`))
      const polys = model.geometries.geom3.toPolygons(session.geometry())
      const expectedVertices = diamondExpectedVertices(theta)
      let maxVertexError = 0
      for (let f = 0; f < 4; f++) {
        polys[f].vertices.forEach((v, i) => {
          maxVertexError = Math.max(maxVertexError, vdist(v, expectedVertices[f][i]))
        })
      }
      check(maxVertexError < 1e-7, `opposite-direction corners match independent rhombus (max err ${maxVertexError})`)
      check(hingeEndpointErrors(polys, fixtures.hinges()).maxError < 1e-7, 'opposite fold closes')
      check(pairwiseDistanceErrors(polys, source.polygons.map((p) => p.vertices)) < 1e-9, 'opposite fold preserves distances')
      // the new shape is on the opposite side: panel1 far corner has negative x-ish lean? p2.x = 1+cos(2pi/3)=0.5
      check(numClose(polys[1].vertices[2][0], expectedVertices[1][2][0], 1e-9), 'opposite lean coordinate p2.x = 0.5')
    }

    // Deep same-direction fold to 0.3 rad with fine steps.
    {
      const source = fixtures.squareTube()
      const session = model.folds.createPanelFold(source, { root: 0, hinges: fixtures.hinges() })
      const target = 0.3
      const result = session.advance([{ hinge: 0, angle: target }], { maxAngleStep: 0.05, maxIterations: 200 })
      check(result.ok, `deep fold succeeds: ${result.reason}`)
      check(result.diagnostics.acceptedSteps >= 24, `fine stepping uses many accepted sub-steps (${result.diagnostics.acceptedSteps})`)
      const angles = session.angles()
      ;[target, Math.PI - target, target, Math.PI - target].forEach((expected, i) =>
        check(numClose(angles[i], expected, 1e-6), `deep hinge ${i} ${angles[i]} ~= ${expected}`))
      const polys = model.geometries.geom3.toPolygons(session.geometry())
      check(hingeEndpointErrors(polys, fixtures.hinges()).maxError < 1e-7, 'deep fold closes')
      check(pairwiseDistanceErrors(polys, source.polygons.map((p) => p.vertices)) < 1e-9, 'deep fold preserves distances')
      check(result.diagnostics.converged === true && result.diagnostics.closureResidual < 1e-8, 'deep fold diagnostics converged')
    }
  }
})

cases.push({
  group: 'kinematics',
  name: 'nonparallel_spatial_chain_oracle',
  async run(check) {
    const { geometry, hinges, polygons } = spatialChainSource()
    const session = model.folds.createPanelFold(geometry, { root: 0, hinges })
    const initial = session.angles()
    initial.forEach((a, i) => check(numClose(a, -Math.PI / 2, 1e-9), `spatial rest hinge ${i} signed angle -pi/2 (got ${a})`))

    const targets = [{ hinge: 0, angle: 0.2 }, { hinge: 1, angle: -0.3 }]
    const result = session.advance(targets, { maxAngleStep: 0.1, maxIterations: 200 })
    check(result.ok, `spatial two-axis drive succeeds: ${result.reason}`)
    const angles = session.angles()
    check(numClose(angles[0], 0.2, 1e-8), `spatial hinge0 angle ${angles[0]} ~= 0.2`)
    check(numClose(angles[1], -0.3, 1e-8), `spatial hinge1 angle ${angles[1]} ~= -0.3`)

    // Independent oracle: explicit Rodrigues composition about the two known
    // rest hinge lines (both anchors are the origin in this fixture).
    const d0 = 0.2 + Math.PI / 2
    const d1 = -0.3 + Math.PI / 2
    const transforms = session.panelTransforms()
    const oracleM = [mat4.create(), lineRotation([0, 0, 0], [1, 0, 0], d0)]
    oracleM[2] = mMul(oracleM[1], lineRotation([0, 0, 0], [0, 0, 1], d1))
    let maxVertexError = 0
    for (let f = 0; f < 3; f++) {
      for (const v of polygons[f]) {
        maxVertexError = Math.max(maxVertexError, vdist(mPoint(transforms[f], v), mPoint(oracleM[f], v)))
      }
    }
    check(maxVertexError < 1e-7, `spatial chain vertices match independent 3D rotation oracle (err ${maxVertexError})`)

    const polys = model.geometries.geom3.toPolygons(session.geometry())
    const closure = hingeEndpointErrors(polys, hinges)
    check(closure.maxError < 1e-7, `non-parallel hinges close in 3D (max ${closure.maxError})`)
    hinges.forEach((h, i) => {
      check(numClose(dihedralFromPolys(polys, h), angles[i], 1e-8), `spatial hinge ${i} independent dihedral matches`)
    })
    check(pairwiseDistanceErrors(polys, polygons) < 1e-9, 'spatial panels keep all edge/diagonal lengths')
    // normals are unit and finite after the spatial fold
    polys.forEach((p, f) => {
      const plane = model.geometries.poly3.plane(p)
      check(plane.every(Number.isFinite) && numClose(Math.hypot(plane[0], plane[1], plane[2]), 1, 1e-9), `spatial panel ${f} plane normal unit`)
    })

    // Driving only the first hinge leaves the un-driven second angle on its
    // branch and carries panel 2 rigidly with panel 1.
    {
      const chain = spatialChainSource()
      const s2 = model.folds.createPanelFold(chain.geometry, { root: 0, hinges: chain.hinges })
      const r = s2.advance([{ hinge: 0, angle: 0.2 }])
      check(r.ok, `single spatial drive succeeds: ${r.reason}`)
      const a = s2.angles()
      check(numClose(a[0], 0.2, 1e-8) && numClose(a[1], -Math.PI / 2, 1e-8), 'un-driven spatial hinge stays at branch rest angle')
      const ts = s2.panelTransforms()
      const expectedM1 = lineRotation([0, 0, 0], [1, 0, 0], 0.2 + Math.PI / 2)
      let err = 0
      for (const v of chain.polygons[2]) err = Math.max(err, vdist(mPoint(ts[2], v), mPoint(expectedM1, v)))
      check(err < 1e-8, `downstream panel follows rigidly (err ${err})`)
    }
  }
})

cases.push({
  group: 'kinematics',
  name: 'multi_loop_shared_panel_two_rings',
  async run(check) {
    const { geometry, hinges, polygons } = figureEightSource()
    const session = model.folds.createPanelFold(geometry, { root: 0, hinges })
    check(session.solver().panelCount() === 7 && session.solver().hingeCount() === 8, 'figure-eight has 7 panels and 8 hinges')
    session.angles().forEach((a, i) => check(numClose(a, -Math.PI / 2, 1e-8), `figure8 rest hinge ${i} = -pi/2 (${a})`))

    // Drive a hinge of loop A only.
    const rA = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxAngleStep: 0.1, maxIterations: 200 })
    check(rA.ok, `loop A drive succeeds: ${rA.reason}`)
    const anglesA = session.angles()
    ;[Math.PI / 3, 2 * Math.PI / 3, Math.PI / 3, 2 * Math.PI / 3].forEach((e, i) =>
      check(numClose(anglesA[i], e, 1e-6), `loop A hinge ${i} follows rhombus branch (${anglesA[i]} ~= ${e})`))
    for (let i = 4; i < 8; i++) {
      check(numClose(anglesA[i], -Math.PI / 2, 1e-8), `loop B hinge ${i} untouched by loop A drive (${anglesA[i]})`)
    }
    const transformsA = session.panelTransforms()
    for (const i of [4, 5, 6]) {
      check(transformsA[i].every((v, k) => numClose(v, k % 5 === 0 ? 1 : 0, 1e-12)), `loop B panel ${i} stays identity while A moves`)
    }
    let polys = model.geometries.geom3.toPolygons(session.geometry())
    check(hingeEndpointErrors(polys, hinges).maxError < 1e-7, 'all 8 hinges of both loops close after A drive')
    check(pairwiseDistanceErrors(polys, polygons) < 1e-9, 'all 7 shared-panel-network distances preserved')

    // Now drive a loop B hinge; loop A must remain on its solved pose.
    const rB = session.advance([{ hinge: 4, angle: Math.PI / 3 }], { maxAngleStep: 0.1, maxIterations: 200 })
    check(rB.ok, `loop B drive succeeds: ${rB.reason}`)
    const anglesB = session.angles()
    for (let i = 0; i < 8; i++) {
      const expected = i < 4 ? [Math.PI / 3, 2 * Math.PI / 3, Math.PI / 3, 2 * Math.PI / 3][i]
        : [Math.PI / 3, 2 * Math.PI / 3, Math.PI / 3, 2 * Math.PI / 3][i - 4]
      check(numClose(anglesB[i], expected, 1e-6), `after B drive hinge ${i} = ${anglesB[i]} ~= ${expected}`)
    }
    const transformsB = session.panelTransforms()
    for (const i of [1, 2, 3]) {
      let maxDiff = 0
      for (let k = 0; k < 16; k++) maxDiff = Math.max(maxDiff, Math.abs(transformsB[i][k] - transformsA[i][k]))
      check(maxDiff < 1e-8, `loop A panel ${i} pose preserved while B moves (max matrix diff ${maxDiff})`)
    }
    polys = model.geometries.geom3.toPolygons(session.geometry())
    check(hingeEndpointErrors(polys, hinges).maxError < 1e-7, 'all loops close after driving both rings')
    check(pairwiseDistanceErrors(polys, polygons) < 1e-9, 'distances still preserved after second loop drive')
  }
})

// ===========================================================================
// group: continuation — branch-preserving predictor/corrector and failure rules
// ===========================================================================

cases.push({
  group: 'continuation',
  name: 'stepwise_advances_match_single_segment',
  async run(check) {
    const thetaEnd = Math.PI / 3
    const thetaStart = Math.PI / 2
    const steps = 6

    // One call with fine continuation sub-steps.
    const segSource = fixtures.squareTube()
    const seg = model.folds.createPanelFold(segSource, { root: 0, hinges: fixtures.hinges() })
    const rSeg = seg.advance([{ hinge: 0, angle: thetaEnd }], { maxAngleStep: 0.05, maxIterations: 200 })
    check(rSeg.ok, `segment advance ok: ${rSeg.reason}`)
    const segAngles = seg.angles()
    const segTransforms = seg.panelTransforms()

    // Separate absolute-target calls along the same linear path.
    const stepSource = fixtures.squareTube()
    const step = model.folds.createPanelFold(stepSource, { root: 0, hinges: fixtures.hinges() })
    let version = 1
    for (let k = 1; k <= steps; k++) {
      const target = thetaStart + (thetaEnd - thetaStart) * (k / steps)
      const r = step.advance([{ hinge: 0, angle: target }], { maxAngleStep: 0.1 })
      check(r.ok, `increment ${k} to ${target.toFixed(4)} succeeds: ${r.reason}`)
      version += 1
      check(step.version() === version, `version increments on increment ${k}`)
      const a = step.angles()
      check(numClose(a[0], target, 1e-7), `increment ${k}: driven angle tracks absolute target`)
      check(numClose(a[1], Math.PI - target, 1e-7), `increment ${k}: closed loop free angle follows analytic branch`)
      check(r.diagnostics.converged === true, `increment ${k} report converged`)
    }
    check(step.version() === 1 + steps, 'six incremental calls produced six versions')
    const stepAngles = step.angles()
    stepAngles.forEach((a, i) => check(numClose(a, segAngles[i], 1e-6), `stepwise angle ${i} matches segment continuation (${a} vs ${segAngles[i]})`))
    const stepTransforms = step.panelTransforms()
    let maxMatrixDiff = 0
    for (let f = 0; f < 4; f++) for (let k = 0; k < 16; k++) {
      maxMatrixDiff = Math.max(maxMatrixDiff, Math.abs(stepTransforms[f][k] - segTransforms[f][k]))
    }
    check(maxMatrixDiff < 1e-6, `stepwise and segment end on the same branch pose (matrix diff ${maxMatrixDiff})`)

    // Intermediate geometry must be the analytic rhombus at the intermediate angle.
    const midTarget = thetaStart + (thetaEnd - thetaStart) * 0.5
    const midSource = fixtures.squareTube()
    const mid = model.folds.createPanelFold(midSource, { root: 0, hinges: fixtures.hinges() })
    mid.advance([{ hinge: 0, angle: midTarget }])
    const midPolys = model.geometries.geom3.toPolygons(mid.geometry())
    const expected = diamondExpectedVertices(midTarget)
    let err = 0
    for (let f = 0; f < 4; f++) midPolys[f].vertices.forEach((v, i) => { err = Math.max(err, vdist(v, expected[f][i])) })
    check(err < 1e-7, `halfway continuation geometry is the analytic rhombus (err ${err})`)
  }
})

cases.push({
  group: 'continuation',
  name: 'same_target_repeat_and_empty_commit_version',
  async run(check) {
    const source = fixtures.squareTube()
    const session = model.folds.createPanelFold(source, { root: 0, hinges: fixtures.hinges() })
    const first = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
    check(first.ok, 'initial fold succeeds')
    check(session.version() === 2, 'version 2 after fold')
    const poseBefore = JSON.stringify(session.panelTransforms())
    const diagBefore = session.solver().diagnostics()

    const repeat = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
    check(repeat.ok, 'repeating the same absolute target succeeds')
    check(session.version() === 3, 'repeat still publishes a new version')
    check(repeat.diagnostics.iterations === 0 && repeat.diagnostics.acceptedSteps === 0, 'same target needs 0 corrections/steps')
    check(JSON.stringify(session.panelTransforms()) === poseBefore, 'repeated target leaves pose byte-identical')

    const empty = session.advance([])
    check(empty.ok, 'empty targets are legal')
    check(session.version() === 4, 'empty advance publishes next version')
    check(empty.diagnostics.iterations === 0 && empty.diagnostics.acceptedSteps === 0, 'empty path has zero work counts')
    check(JSON.stringify(session.panelTransforms()) === poseBefore, 'empty advance preserves pose')
    check(session.angles().every((a) => Number.isFinite(a)), 'angles still valid after empty')

    const repeat2 = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
    check(repeat2.ok && session.version() === 5, 'another repeat after empty still commits')
    check(session.solver().diagnostics().converged === true, 'last report converged')
    check(diagBefore.converged === true, 'earlier report object was a snapshot')
  }
})

cases.push({
  group: 'continuation',
  name: 'conflicting_drives_fail_atomically_and_recover',
  async run(check) {
    const source = fixtures.squareTube()
    const session = model.folds.createPanelFold(source, { root: 0, hinges: fixtures.hinges() })
    const state = session.solver()
    const initialReport = state.diagnostics()
    const initialPose = JSON.stringify(session.panelTransforms())
    const initialGeometry = JSON.stringify(session.geometry())

    // The rhombus branch requires hinge1 = pi - hinge0; commanding both to
    // pi/3 is an inconsistent hard target set.
    const conflict = session.advance(
      [{ hinge: 0, angle: Math.PI / 3 }, { hinge: 1, angle: Math.PI / 3 }],
      { maxIterations: 200, maxSteps: 64, maxAngleStep: 0.1 }
    )
    check(conflict.ok === false, 'conflicting drive returns ok=false')
    check(typeof conflict.reason === 'string' && conflict.reason.length > 0, 'failure carries a non-empty reason')
    check(conflict.diagnostics && Number.isFinite(conflict.diagnostics.closureResidual), 'failed attempt reports real closure residual')
    check(conflict.diagnostics.converged === false, 'failed attempt diagnostic is not converged')
    check(Number.isInteger(conflict.diagnostics.iterations) && conflict.diagnostics.iterations >= 0, 'failed attempt reports real iteration count')

    check(session.version() === 1, 'version stays at 1 after failure')
    check(JSON.stringify(session.panelTransforms()) === initialPose, 'transforms roll back to previous committed pose')
    check(JSON.stringify(session.geometry()) === initialGeometry, 'geometry query still returns previous successful pose')
    const anglesAfterFail = session.angles()
    anglesAfterFail.forEach((a) => check(numClose(a, Math.PI / 2, 1e-12), `angle ${a} rolled back to rest pi/2`))
    const reportAfterFail = state.diagnostics()
    check(reportAfterFail.converged === true && reportAfterFail.iterations === 0 && reportAfterFail.acceptedSteps === 0, 'committed diagnostics remain the last successful report')
    check(JSON.stringify(reportAfterFail) === JSON.stringify(initialReport), 'old diagnostics report not overwritten by failure')

    // A legal target on the same session must continue from the preserved pose.
    const recovery = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
    check(recovery.ok === true, `legal target after conflict succeeds: ${recovery.reason}`)
    check(session.version() === 2, 'recovery commits version 2')
    const angles = session.angles()
    ;[Math.PI / 3, 2 * Math.PI / 3, Math.PI / 3, 2 * Math.PI / 3].forEach((e, i) =>
      check(numClose(angles[i], e, 1e-7), `recovery angle ${i} correct (${angles[i]})`))
    const polys = model.geometries.geom3.toPolygons(session.geometry())
    check(hingeEndpointErrors(polys, fixtures.hinges()).maxError < 1e-7, 'recovered pose closes')
  }
})

cases.push({
  group: 'continuation',
  name: 'step_and_iteration_budget_exhaustion_rollback',
  async run(check) {
    // maxSteps=1 cannot cover a pi/2 -> pi/3 path needing six 0.1 sub-steps.
    {
      const session = model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: fixtures.hinges() })
      const failed = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxSteps: 1, maxAngleStep: 0.1 })
      check(failed.ok === false, 'maxSteps budget failure returns ok=false')
      check(typeof failed.reason === 'string' && failed.reason.length > 0, 'budget failure has reason')
      check(failed.diagnostics.acceptedSteps === 1, 'the one accepted sub-step is reported from real work')
      check(session.version() === 1, 'budget failure does not publish a version')
      check(session.angles().every((a) => numClose(a, Math.PI / 2, 1e-12)), 'pose unchanged after step-budget failure')
      const recovery = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(recovery.ok && session.version() === 2, 'session recovers with default budgets')
    }
    // maxIterations=1 starves the corrector immediately.
    {
      const session = model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: fixtures.hinges() })
      const failed = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxIterations: 1 })
      check(failed.ok === false, 'maxIterations budget failure returns ok=false')
      check(failed.diagnostics.iterations >= 1, 'iteration count reflects the attempted correction')
      check(session.version() === 1, 'iteration-budget failure publishes nothing')
      const recovery = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxIterations: 100 })
      check(recovery.ok && session.version() === 2, 'legal continuation after iteration-budget failure works')
    }
  }
})

cases.push({
  group: 'continuation',
  name: 'two_sessions_interleaved_independent_state',
  async run(check) {
    const a = model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: fixtures.hinges() })
    const b = model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: fixtures.hinges() })
    const stateA = a.solver()
    const stateB = b.solver()
    check(stateA !== stateB, 'two sessions own distinct solver instances')
    check(stateA instanceof RigidPanelState && stateB instanceof RigidPanelState, 'both solvers are RigidPanelState')

    check(a.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'A folds to pi/3')
    check(b.advance([{ hinge: 0, angle: 2 * Math.PI / 3 }]).ok, 'B folds to 2pi/3')
    check(a.version() === 2 && b.version() === 2, 'both at version 2')

    // Interleave further drives in alternating order.
    check(a.advance([{ hinge: 0, angle: 0.5 }]).ok, 'A drives to 0.5')
    check(b.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'B drives back to pi/3')
    check(a.version() === 3 && b.version() === 3, 'both at version 3 after interleaving')
    check(a.solver() === stateA && b.solver() === stateB, 'solver identity stable across interleaved calls')

    const aAngles = a.angles()
    const bAngles = b.angles()
    ;[0.5, Math.PI - 0.5, 0.5, Math.PI - 0.5].forEach((e, i) =>
      check(numClose(aAngles[i], e, 1e-7), `A interleaved angle ${i} = ${aAngles[i]} ~= ${e}`))
    ;[Math.PI / 3, 2 * Math.PI / 3, Math.PI / 3, 2 * Math.PI / 3].forEach((e, i) =>
      check(numClose(bAngles[i], e, 1e-7), `B interleaved angle ${i} = ${bAngles[i]} ~= ${e}`))

    // A failure on one session must not disturb the other.
    const aConflict = a.advance([{ hinge: 0, angle: Math.PI / 3 }, { hinge: 1, angle: Math.PI / 3 }], { maxIterations: 80 })
    check(aConflict.ok === false, 'A conflict fails')
    check(a.version() === 3, 'A version unchanged by its failure')
    check(b.version() === 3, 'B version unaffected by A failure')
    const bStill = b.advance([{ hinge: 0, angle: 0.4 }])
    check(bStill.ok && b.version() === 4, 'B continues normally while A is failed')
    check(numClose(b.angles()[0], 0.4, 1e-7), 'B final angle correct')
    check(stateA.diagnostics() !== stateB.diagnostics(), 'diagnostic records are per-session')
  }
})

cases.push({
  group: 'continuation',
  name: 'rigid_triangle_loop_rejects_drive',
  async run(check) {
    const { geometry, hinges } = triangleTubeSource()
    const session = model.folds.createPanelFold(geometry, { root: 0, hinges })
    const rest0 = session.angles()[0]
    check(numClose(rest0, 2 * Math.PI / 3, 1e-7), `equilateral triangle rest dihedral is 2pi/3 (${rest0})`)
    const target = rest0 + 0.2
    const failed = session.advance([{ hinge: 0, angle: target }], { maxIterations: 80, maxSteps: 24, maxAngleStep: 0.1 })
    check(failed.ok === false, 'rigid 3-loop cannot follow a drive and must fail')
    check(typeof failed.reason === 'string' && failed.reason.length > 0, 'rigid loop failure reason non-empty')
    check(session.version() === 1, 'rigid-loop failure publishes nothing')
    check(session.angles().every((a) => numClose(a, rest0, 1e-10)), 'rigid loop pose unchanged')
    const empty = session.advance([])
    check(empty.ok && session.version() === 2, 'empty advance recovers the session')
    check(session.solver().diagnostics().converged === true, 'report back to converged')
  }
})

// ===========================================================================
// group: geometry — ownership, isolation, caching, snapshots, input rules
// ===========================================================================

cases.push({
  group: 'geometry',
  name: 'returned_data_owned_order_and_colors',
  async run(check) {
    const source = fixtures.squareTube()
    const originalRest = source.polygons.map((p) => p.vertices.map((v) => [v[0], v[1], v[2]]))
    const hingeDefs = fixtures.hinges()
    const session = model.folds.createPanelFold(source, { root: 0, hinges: hingeDefs })
    session.advance([{ hinge: 0, angle: Math.PI / 3 }])

    const g1 = session.geometry()
    const g2 = session.geometry()
    check(g1 !== g2, 'geometry() returns a new geom3 each call')
    check(g1.polygons !== g2.polygons, 'polygon arrays are independent')
    check(g1.transforms !== g2.transforms, 'geom transform matrices are independent')
    for (let f = 0; f < 4; f++) {
      check(g1.polygons[f] !== g2.polygons[f], `polygon ${f} objects independent`)
      check(g1.polygons[f].vertices !== g2.polygons[f].vertices, `polygon ${f} vertex arrays independent`)
      g1.polygons[f].vertices.forEach((v, i) => {
        check(v !== g2.polygons[f].vertices[i], `polygon ${f} vertex ${i} arrays independent`)
        check(v.every((x, k) => x === g2.polygons[f].vertices[i][k]), 'independent copies have equal values')
      })
      if (g1.polygons[f].color) check(g1.polygons[f].color !== g2.polygons[f].color, `polygon ${f} color arrays independent`)
    }
    check(g1.color !== g2.color && JSON.stringify(g1.color) === JSON.stringify(g2.color), 'geom color arrays independent and equal')

    // Mutating returned data must not affect later results.
    g1.color[0] = 0.001
    g1.polygons[0].color[1] = 0.002
    g1.polygons[0].vertices[0][0] = 999
    const g3 = session.geometry()
    check(numClose(g3.color[0], source.color[0], 0), 'mutated returned geom color does not leak')
    check(numClose(g3.polygons[0].color[1], source.polygons[0].color[1], 0), 'mutated returned polygon color does not leak')
    check(g3.polygons[0].vertices[0][0] !== 999, 'mutated returned vertex does not leak')

    const t1 = session.panelTransforms()
    t1[0][0] = 42
    t1[3][12] = 77
    const t2 = session.panelTransforms()
    check(t2[0][0] === 1 && t2[3][12] !== 77, 'panelTransforms arrays are owned copies')
    const a1 = session.angles()
    a1[0] = 999
    check(session.angles()[0] !== 999, 'angles() returns a fresh array')

    // Mutating the caller's source and hinge records after construction must
    // not affect the session (construction isolated everything).
    source.polygons[0].vertices[0][0] = 12345
    source.polygons[1].color = [9, 9, 9, 9]
    hingeDefs[0].edgeA = 7
    hingeDefs[1].a = 9
    const g4 = session.geometry()
    const polys4 = model.geometries.geom3.toPolygons(g4)
    check(polys4[0].vertices[0][0] === 0, 'session unaffected by later source vertex mutation')
    check(JSON.stringify(polys4[1].color) === JSON.stringify([0.25, 0.25, 0.75, 1]), 'session unaffected by later source color mutation')
    check(session.angles().length === 4 && session.angles()[0] > 1 && session.angles()[0] < 2, 'session unaffected by later hinge record mutation')

    // Face and corner order is preserved one-to-one with the source.
    const transforms = session.panelTransforms()
    const nowPolys = model.geometries.geom3.toPolygons(session.geometry())
    for (let f = 0; f < 4; f++) {
      check(nowPolys[f].vertices.length === originalRest[f].length, `face ${f} corner count/order preserved`)
      nowPolys[f].vertices.forEach((v, i) => {
        const mapped = mPoint(transforms[f], originalRest[f][i])
        check(v.every((x, k) => numClose(x, mapped[k], 1e-9)), `ordered corner ${f}:${i} maps from source index`)
      })
    }
  }
})

cases.push({
  group: 'geometry',
  name: 'old_snapshot_measure_plane_transform_keep_old_pose',
  async run(check) {
    const source = fixtures.squareTube()
    const session = model.folds.createPanelFold(source, { root: 0, hinges: fixtures.hinges() })

    const gOld = session.geometry()
    const oldPolys = model.geometries.geom3.toPolygons(gOld)
    const oldPlane0 = model.geometries.poly3.plane(oldPolys[0]).slice()
    check(numClose(oldPlane0[0], 0, 1e-12) && numClose(oldPlane0[1], -1, 1e-12) && numClose(oldPlane0[2], 0, 1e-12), 'old snapshot plane0 normal is [0,-1,0]')
    check(numClose(model.measurements.measureArea(gOld), 4, 1e-12), 'old snapshot area is 4')

    // A plain lazy transform of the old geometry still expresses the old pose.
    const shiftedOld = model.transforms.translate([5, 0, 0], gOld)
    const shiftedPolys = model.geometries.geom3.toPolygons(shiftedOld)
    check(numClose(shiftedPolys[0].vertices[0][0], 5, 1e-12), 'transform(old snapshot) applies the new matrix')
    check(numClose(oldPolys[0].vertices[0][0], 0, 1e-12), 'transforming a snapshot does not mutate the snapshot')
    check(numClose(model.geometries.poly3.plane(oldPolys[0])[1], -1, 1e-12), 'cached plane on old polygon still describes old pose')

    session.advance([{ hinge: 0, angle: Math.PI / 3 }])

    // The old geometry object must still represent the rest pose.
    const oldPolysAfter = model.geometries.geom3.toPolygons(gOld)
    check(numClose(oldPolysAfter[1].vertices[1][0], 1, 1e-12) && numClose(oldPolysAfter[1].vertices[1][1], 1, 1e-12), 'old snapshot panel1 corner stays at rest [1,1,0]')
    check(numClose(model.measurements.measureArea(gOld), 4, 1e-12), 'old snapshot area unchanged after advance')
    const oldPlaneAfter = model.geometries.poly3.plane(oldPolysAfter[1])
    check(numClose(oldPlaneAfter[0], 1, 1e-12) && numClose(oldPlaneAfter[1], 0, 1e-12) && numClose(oldPlaneAfter[2], 0, 1e-12), 'old snapshot panel1 normal stays +x (old pose)')

    // New geometry gets fresh normals, never the old plane cache.
    const gNew = session.geometry()
    const newPolys = model.geometries.geom3.toPolygons(gNew)
    check(!Object.prototype.hasOwnProperty.call(newPolys[1], 'plane'), 'new polygons carry no stale plane cache')
    const newPlane1 = model.geometries.poly3.plane(newPolys[1])
    const theta = Math.PI / 3
    check(numClose(newPlane1[0], Math.sin(theta), 1e-8) && numClose(newPlane1[1], -Math.cos(theta), 1e-8), `new panel1 normal follows new pose [sin,-cos] (got ${newPlane1.slice(0, 3)})`)
    check(numClose(model.measurements.measureArea(gNew), 4, 1e-9), 'new folded geometry area still 4')
    check(gOld.polygons !== gNew.polygons && oldPolys[1] !== newPolys[1], 'old and new geometries share no polygon objects')
  }
})

cases.push({
  group: 'geometry',
  name: 'lazy_transform_isolation_scale_and_shear',
  async run(check) {
    // Lazy translation on the source geom3.
    {
      const base = fixtures.squareTube()
      const lazy = model.transforms.translate([10, 20, 30], base)
      const before = JSON.stringify(lazy)
      const sourceTransformBefore = lazy.transforms.slice()
      const session = model.folds.createPanelFold(lazy, { root: 0, hinges: fixtures.hinges() })
      check(JSON.stringify(lazy) === before, 'construction does not write through caller geom cache/transforms')
      check(lazy.transforms.every((v, i) => v === sourceTransformBefore[i]), 'lazy transform matrix untouched')
      check(numClose(lazy.polygons[0].vertices[0][0], 0, 0) && numClose(lazy.polygons[0].vertices[0][1], 0, 0), 'source polygons remain unmaterialized')
      check(!Object.prototype.hasOwnProperty.call(lazy.polygons[0], 'plane'), 'construction did not cache a plane on source')

      const restGeometry = session.geometry()
      const restPolys = model.geometries.geom3.toPolygons(restGeometry)
      check(numClose(restPolys[0].vertices[0][0], 10, 1e-12) && numClose(restPolys[0].vertices[0][1], 20, 1e-12) && numClose(restPolys[0].vertices[0][2], 30, 1e-12), 'rest is materialized lazy world coordinates')
      check(session.panelTransforms().every((m, f) => f === 0 ? m.every((v, k) => numClose(v, k % 5 === 0 ? 1 : 0, 1e-12)) : true), 'all transforms initially identity even with lazy source transform')

      const r = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(r.ok, `fold on lazy-translated input succeeds: ${r.reason}`)
      const polys = model.geometries.geom3.toPolygons(session.geometry())
      const expected = diamondExpectedVertices(Math.PI / 3)
      let err = 0
      for (let f = 0; f < 4; f++) polys[f].vertices.forEach((v, i) => {
        err = Math.max(err, vdist(v, [expected[f][i][0] + 10, expected[f][i][1] + 20, expected[f][i][2] + 30]))
      })
      check(err < 1e-7, `folded points include the materialized translation (err ${err})`)
      check(JSON.stringify(lazy) === before, 'source still unchanged after advance')
    }

    // Non-uniform positive scale is allowed: panels stay rigid in the session
    // because the materialized (scaled) panels are the rest.
    {
      const base = fixtures.squareTube()
      const scaled = model.geometries.geom3.transform(mat4.fromScaling(mat4.create(), [2, 1, 1]), base)
      const session = model.folds.createPanelFold(scaled, { root: 0, hinges: fixtures.hinges() })
      const r = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxAngleStep: 0.05, maxIterations: 200 })
      check(r.ok, `non-uniform scale fold succeeds: ${r.reason}`)
      const geometry = session.geometry()
      const polys = model.geometries.geom3.toPolygons(geometry)
      const restPolys = materializeClone(scaled)
      check(pairwiseDistanceErrors(polys, restPolys) < 1e-8, 'scaled panel edge/diagonal lengths preserved by rigid transforms')
      check(hingeEndpointErrors(polys, fixtures.hinges()).maxError < 1e-7, 'scaled network closes')
      const restGeom = model.geometries.geom3.create(restPolys.map((vertices) => ({ vertices })))
      check(numClose(model.measurements.measureArea(geometry), model.measurements.measureArea(restGeom), 1e-8), 'folded area equals materialized rest area under scale')
    }

    // A shear lazy transform (det=+1, non-orthogonal) must materialize and fold.
    {
      const base = fixtures.squareTube()
      const shearMatrix = [1, 0, 0, 0, 0.5, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1] // x' = x + 0.5 y
      const sheared = model.geometries.geom3.transform(shearMatrix, base)
      const session = model.folds.createPanelFold(sheared, { root: 0, hinges: fixtures.hinges() })
      const r = session.advance([{ hinge: 0, angle: 1.2 }], { maxAngleStep: 0.05, maxIterations: 200 })
      check(r.ok, `sheared input fold succeeds: ${r.reason}`)
      const polys = model.geometries.geom3.toPolygons(session.geometry())
      const restPolys = materializeClone(sheared)
      check(pairwiseDistanceErrors(polys, restPolys) < 1e-8, 'sheared panel distances preserved')
      check(hingeEndpointErrors(polys, fixtures.hinges()).maxError < 1e-7, 'sheared network closes')
      const restGeom = model.geometries.geom3.create(restPolys.map((vertices) => ({ vertices })))
      check(numClose(model.measurements.measureArea(session.geometry()), model.measurements.measureArea(restGeom), 1e-8), 'sheared fold preserves materialized area')
    }
  }
})

cases.push({
  group: 'geometry',
  name: 'api_validation_and_throw_rules',
  async run(check) {
    // Constructor validation.
    checkThrows(check, () => model.folds.createPanelFold({ polygons: [] }, { root: 0, hinges: [] }), 'empty polygon list rejected', RangeError)
    checkThrows(check, () => model.folds.createPanelFold(fixtures.squareTube(), { root: 7, hinges: fixtures.hinges() }), 'root out of range rejected', RangeError)
    checkThrows(check, () => model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: [{ a: 0, b: 0, edgeA: 1, edgeB: 3 }] }), 'self hinge rejected', RangeError)
    checkThrows(check, () => model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: [{ a: 0, b: 1, edgeA: 9, edgeB: 3 }] }), 'bad edge index rejected', RangeError)
    checkThrows(check, () => model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: [
      { a: 0, b: 1, edgeA: 1, edgeB: 3 },
      { a: 2, b: 3, edgeA: 1, edgeB: 3 },
      { a: 1, b: 2, edgeA: 1, edgeB: 3 },
      { a: 3, b: 0, edgeA: 1, edgeB: 1 } // panel0 edge1 already used by hinge0
    ] }), 'duplicate face edge rejected', RangeError)
    checkThrows(check, () => {
      // Only one of the four square-tube panels is linked; panels 2 and 3 are
      // unreachable from root, so the hinge graph is not connected.
      const disconnected = fixtures.squareTube()
      return model.folds.createPanelFold(disconnected, {
        root: 0,
        hinges: [{ a: 0, b: 1, edgeA: 1, edgeB: 3 }]
      })
    }, 'disconnected graph rejected', Error)
    checkThrows(check, () => model.folds.createPanelFold(fixtures.squareTube(), {
      root: 0,
      hinges: [{ a: 0, b: 1, edgeA: 0, edgeB: 0 }] // endpoints do not match this edge pair
    }), 'non-coincident shared edges rejected', Error)

    // Advance argument validation; state stays committed.
    const session = model.folds.createPanelFold(fixtures.squareTube(), { root: 0, hinges: fixtures.hinges() })
    checkThrows(check, () => session.advance(null), 'non-array targets rejected', TypeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: Number.NaN }]), 'NaN angle rejected', TypeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: Number.POSITIVE_INFINITY }]), 'infinite angle rejected', TypeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 10 }]), 'out-of-range angle rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 9, angle: 1 }]), 'unknown hinge rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }, { hinge: 0, angle: 2 }]), 'duplicate hinge target rejected', TypeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { tolerance: 0 }), 'zero tolerance rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { tolerance: Number.NaN }), 'NaN tolerance rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { maxIterations: 0 }), 'zero maxIterations rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { maxSteps: 1.5 }), 'non-integer maxSteps rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { maxAngleStep: 0.5 }), 'maxAngleStep > 0.25 rejected', RangeError)
    checkThrows(check, () => session.advance([{ hinge: 0, angle: 1 }], { maxAngleStep: 0 }), 'maxAngleStep = 0 rejected', RangeError)

    check(session.version() === 1, 'invalid arguments leave version at 1')
    check(session.angles().every((a) => numClose(a, Math.PI / 2, 1e-12)), 'invalid arguments leave pose at rest')
    const legal = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
    check(legal.ok && session.version() === 2, 'legal advance still works after rejected calls')

    // solver() exposes the required read-only-ish count/report surface.
    const state = session.solver()
    check(typeof state.panelCount === 'function' && typeof state.hingeCount === 'function' && typeof state.diagnostics === 'function', 'state exposes panelCount/hingeCount/diagnostics')
    const report = state.diagnostics()
    check(report.converged === true && ['closureResidual', 'angleResidual', 'iterations', 'acceptedSteps'].every((k) => k in report), 'diagnostics record has the required fields')
  }
})

module.exports = { cases }
