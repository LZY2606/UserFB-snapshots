'use strict'

// Task test suite for folds.createPanelFold.
// Every geometric quantity asserted here is recomputed independently from the
// returned geom3 / matrices; solver-reported diagnostics are never treated as
// proof of closure, rigidity or angle correctness.

const model = require('../packages/modeling/src')
const { squareTube, hinges: tubeHinges } = require('../task_support/fixtures.cjs')

const geom3 = model.geometries.geom3
const mat4 = model.maths.mat4

const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const cross = (a, b) => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0]
]
const norm = (a) => Math.hypot(a[0], a[1], a[2])
const normalize = (a) => { const l = norm(a); return [a[0] / l, a[1] / l, a[2] / l] }
const distance = (a, b) => norm(sub(a, b))

// unit normal from the current stored winding (Newell), independent of any cache
const polygonNormal = (vertices) => {
  const n = [0, 0, 0]
  for (let i = 0; i < vertices.length; i++) {
    const a = vertices[i]; const b = vertices[(i + 1) % vertices.length]
    n[0] += (a[1] - b[1]) * (a[2] + b[2])
    n[1] += (a[2] - b[2]) * (a[0] + b[0])
    n[2] += (a[0] - b[0]) * (a[1] + b[1])
  }
  return normalize(n)
}

// signed dihedral angle recomputed only from current world polygons
const worldDihedral = (polygons, hinge) => {
  const pa = polygons[hinge.a]; const pb = polygons[hinge.b]
  const na = polygonNormal(pa.vertices); const nb = polygonNormal(pb.vertices)
  const v0 = pa.vertices[hinge.edgeA]
  const v1 = pa.vertices[(hinge.edgeA + 1) % pa.vertices.length]
  const axis = normalize(sub(v1, v0))
  return Math.atan2(dot(axis, cross(na, nb)), dot(na, nb))
}

// max world gap of the two shared endpoints of a hinge
const hingeGap = (polygons, hinge) => {
  const pa = polygons[hinge.a]; const pb = polygons[hinge.b]
  const a0 = pa.vertices[hinge.edgeA]
  const a1 = pa.vertices[(hinge.edgeA + 1) % pa.vertices.length]
  const b0 = pb.vertices[hinge.edgeB]
  const b1 = pb.vertices[(hinge.edgeB + 1) % pb.vertices.length]
  return Math.max(distance(a0, b1), distance(a1, b0))
}

// maximum change of every in-panel pairwise distance against the rest panels
const rigidityError = (restPanels, foldedPolygons) => {
  let worst = 0
  for (let f = 0; f < restPanels.length; f++) {
    const rv = restPanels[f]; const fv = foldedPolygons[f].vertices
    for (let i = 0; i < rv.length; i++) {
      for (let j = i + 1; j < rv.length; j++) {
        worst = Math.max(worst, Math.abs(distance(rv[i], rv[j]) - distance(fv[i], fv[j])))
      }
    }
  }
  return worst
}

const isOrthogonalDetOne = (t) => {
  for (let i = 0; i < 3; i++) {
    for (let j = 0; j < 3; j++) {
      let d = 0
      for (let k = 0; k < 3; k++) d += t[4 * i + k] * t[4 * j + k]
      if (Math.abs(d - (i === j ? 1 : 0)) > 1e-9) return false
    }
  }
  const det = t[0] * (t[5] * t[10] - t[6] * t[9]) - t[4] * (t[1] * t[10] - t[2] * t[9]) +
    t[8] * (t[1] * t[6] - t[2] * t[5])
  return Math.abs(det - 1) <= 1e-9
}

// ---- spatial mesh: three triangles, the second hinge axis is non-parallel ----
const buildSpatial = () => {
  const O = [0, 0, 0]; const X = [1, 0, 0]; const Y = [0, 1, 0]; const P = [0, 0, 1]
  const panels = [[O, X, Y], [X, O, P], [P, O, Y]]
  const hinges = [
    { a: 0, b: 1, edgeA: 0, edgeB: 0 },
    { a: 1, b: 2, edgeA: 1, edgeB: 0 }
  ]
  return { panels, hinges, geometry: geom3.fromPoints(panels) }
}

// ---- two independent 4-bar loops sharing one wall panel ----
const buildTwoLoop = () => {
  const S = [[0, 0, 0], [1, 0, 0], [1, 0, 1], [0, 0, 1]]
  const W1 = [[1, 0, 0], [1, 1, 0], [1, 1, 1], [1, 0, 1]]
  const W2 = [[1, 1, 0], [0, 1, 0], [0, 1, 1], [1, 1, 1]]
  const W3 = [[0, 1, 0], [0, 0, 0], [0, 0, 1], [0, 1, 1]]
  const U0 = [[0, 0, 0], [0, 1, 0], [1, 1, 0], [1, 0, 0]]
  const U1 = [[0, 1, 0], [0, 1, 1], [1, 1, 1], [1, 1, 0]]
  const U2 = [[0, 1, 1], [0, 0, 1], [1, 0, 1], [1, 1, 1]]
  const panels = [S, W1, W2, W3, U0, U1, U2]
  const hinges = [
    { a: 0, b: 1, edgeA: 1, edgeB: 3 }, { a: 1, b: 2, edgeA: 1, edgeB: 3 },
    { a: 2, b: 3, edgeA: 1, edgeB: 3 }, { a: 3, b: 0, edgeA: 1, edgeB: 3 },
    { a: 0, b: 4, edgeA: 0, edgeB: 3 }, { a: 4, b: 5, edgeA: 1, edgeB: 3 },
    { a: 5, b: 6, edgeA: 1, edgeB: 3 }, { a: 6, b: 0, edgeA: 1, edgeB: 2 }
  ]
  return { panels, hinges, geometry: geom3.fromPoints(panels) }
}

const TUBE_TOL = 1e-8

const cases = [
  // ============================================================ kinematics
  {
    group: 'kinematics',
    name: 'diamond-closure-angles-and-rigid-transforms',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const theta = Math.PI / 3
      const result = session.advance([{ hinge: 0, angle: theta }])
      check(result.ok === true, 'regular drive must succeed')
      const polygons = geom3.toPolygons(session.geometry())
      const hingeTables = tubeHinges()
      for (const h of hingeTables) {
        check(hingeGap(polygons, h) <= TUBE_TOL, 'every hinge endpoint pair coincides (tree and loop)')
      }
      const reported = session.angles()
      check(reported.length === 4, 'one signed angle per hinge')
      hingeTables.forEach((h, i) => {
        const independent = worldDihedral(polygons, h)
        check(Math.abs(independent - reported[i]) <= TUBE_TOL, 'reported angle matches independently recomputed dihedral')
        const expected = i % 2 ? Math.PI - theta : theta
        check(Math.abs(independent - expected) <= TUBE_TOL, `diamond hinge ${i} follows the closed-loop pattern`)
      })
      for (const t of session.panelTransforms()) check(isOrthogonalDetOne(t), 'each panel transform is a proper SE(3) rotation')
      check(rigidityError(squareTube().polygons.map((p) => p.vertices), polygons) <= 1e-9, 'all edge and diagonal lengths are preserved')
    }
  },
  {
    group: 'kinematics',
    name: 'diamond-corners-area-and-footprint',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const theta = Math.PI / 3
      check(session.advance([{ hinge: 0, angle: theta }]).ok, 'fold succeeds')
      const polygons = geom3.toPolygons(session.geometry())
      // independently derived closed footprint of a unit four-panel diamond tube
      const footprint = [
        [0, 0], [1, 0], [1 + Math.cos(theta), Math.sin(theta)], [Math.cos(theta), Math.sin(theta)]
      ]
      for (let f = 0; f < 4; f++) {
        const expected = [
          [...footprint[f], 0], [...footprint[(f + 1) % 4], 0],
          [...footprint[(f + 1) % 4], 1], [...footprint[f], 1]
        ]
        polygons[f].vertices.forEach((v, i) => {
          for (let k = 0; k < 3; k++) check(Math.abs(v[k] - expected[i][k]) <= TUBE_TOL, 'corner lands on the analytically derived diamond point')
        })
      }
      // area of four 1x1 rigid walls, summed from the returned geometry
      check(Math.abs(model.measurements.measureArea(session.geometry()) - 4) <= 1e-9, 'total wall area stays four')
      // cross section area derived from the footprint, independently
      const section = 0.5 * Math.abs(
        footprint.reduce((acc, pnt, i) => {
          const q = footprint[(i + 1) % footprint.length]
          return acc + pnt[0] * q[1] - q[0] * pnt[1]
        }, 0))
      check(Math.abs(section - Math.sin(theta)) <= 1e-9, 'cross section matches sin(theta)')
    }
  },
  {
    group: 'kinematics',
    name: 'opposite-drive-directions-and-branch-cut',
    run (check) {
      const decreasing = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(decreasing.advance([{ hinge: 0, angle: Math.PI / 6 }]).ok, 'folding toward smaller angles is a regular branch')
      const pd = geom3.toPolygons(decreasing.geometry())
      check(Math.abs(worldDihedral(pd, tubeHinges()[0]) - Math.PI / 6) <= TUBE_TOL, 'smaller signed angle is reached')

      const increasing = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(increasing.advance([{ hinge: 0, angle: 2 * Math.PI / 3 }]).ok, 'folding toward larger angles is a regular branch')
      const pi = geom3.toPolygons(increasing.geometry())
      check(Math.abs(worldDihedral(pi, tubeHinges()[0]) - 2 * Math.PI / 3) <= TUBE_TOL, 'larger signed angle is reached')

      // a negative drive forces the opposite hinge across the +-pi cut / flat state
      const across = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const failed = across.advance([{ hinge: 0, angle: -Math.PI / 4 }], { maxIterations: 400 })
      check(failed.ok === false, 'path crossing the branch cut is not published')
      check(typeof failed.reason === 'string' && failed.reason.length > 0, 'failure carries a reason')
      check(across.version() === 1, 'branch-cut failure leaves the rest pose committed')
    }
  },
  {
    group: 'kinematics',
    name: 'spatial-nonparallel-hinge-mesh',
    run (check) {
      const mesh = buildSpatial()
      const session = model.folds.createPanelFold(mesh.geometry, { root: 0, hinges: mesh.hinges })
      const result = session.advance([{ hinge: 0, angle: 0.7 }, { hinge: 1, angle: -0.6 }])
      check(result.ok, 'spatial mesh with non-parallel hinges folds')
      const polygons = geom3.toPolygons(session.geometry())
      // the two rest hinge axes are perpendicular, proving non-parallel hinges
      const axis0 = normalize(sub(mesh.panels[0][1], mesh.panels[0][0]))
      const axis1 = normalize(sub(mesh.panels[1][2], mesh.panels[1][1]))
      check(Math.abs(dot(axis0, axis1)) <= 1e-12, 'hinge axes are non-parallel in the rest mesh')
      mesh.hinges.forEach((h, i) => {
        check(hingeGap(polygons, h) <= 1e-10, 'spatial hinge endpoints close exactly')
        check(Math.abs(worldDihedral(polygons, h) - [0.7, -0.6][i]) <= 1e-8, 'driven spatial dihedral is a hard constraint')
      })
      check(rigidityError(mesh.panels, polygons) <= 1e-10, 'spatial panels stay rigid')
      session.panelTransforms().forEach((t) => check(isOrthogonalDetOne(t), 'spatial panel transform stays in proper SE(3)'))
    }
  },
  {
    group: 'kinematics',
    name: 'multi-loop-shared-panel',
    run (check) {
      const mesh = buildTwoLoop()
      const session = model.folds.createPanelFold(mesh.geometry, { root: 0, hinges: mesh.hinges })
      check(mesh.hinges.length - mesh.panels.length + 1 === 2, 'mesh genuinely contains two independent loops')
      const result = session.advance([{ hinge: 0, angle: Math.PI / 3 }, { hinge: 4, angle: 0.6 }])
      check(result.ok, 'both loops of a shared-panel mesh fold together')
      const polygons = geom3.toPolygons(session.geometry())
      let worstGap = 0
      mesh.hinges.forEach((h, i) => {
        worstGap = Math.max(worstGap, hingeGap(polygons, h))
        const target = i === 0 ? Math.PI / 3 : i === 4 ? 0.6 : null
        if (target !== null) check(Math.abs(worldDihedral(polygons, h) - target) <= 1e-8, 'each loop honors its own driver')
      })
      check(worstGap <= 1e-10, 'all eight hinges including both loops close')
      check(rigidityError(mesh.panels, polygons) <= 1e-10, 'shared panel keeps every length and diagonal')
    }
  },
  {
    group: 'kinematics',
    name: 'conflicting-drivers-are-rejected-not-soft-fit',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: 1.0 }]).ok, 'single driver is feasible')
      const committedAngles = session.angles().slice()
      // closed diamond requires hinge1 = pi - hinge0; demanding both equal 1 is inconsistent
      const conflict = session.advance([{ hinge: 0, angle: 1.0 }, { hinge: 1, angle: 1.0 }])
      check(conflict.ok === false, 'mutually conflicting hard angles cannot both be satisfied')
      check(conflict.diagnostics.angleResidual > 1e-6, 'a real nonzero angle residual is reported, not a soft fit')
      check(conflict.diagnostics.closureResidual >= 0, 'failure diagnostics still carry measured closure')
      check(session.version() === 2, 'conflict does not publish a new pose')
      check(session.angles().every((a, i) => Math.abs(a - committedAngles[i]) <= 1e-12), 'committed angles survive the conflict')
      // a consistent pair of drivers does succeed
      const consistent = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(consistent.advance([{ hinge: 0, angle: 1.0 }, { hinge: 2, angle: 1.0 }]).ok, 'mutually consistent drivers succeed')
    }
  },

  // ============================================================ continuation
  {
    group: 'continuation',
    name: 'same-target-repeat-commits-with-zero-correction',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'first advance succeeds')
      const versionBefore = session.version()
      const geometryBefore = JSON.stringify(geom3.toPolygons(session.geometry()))
      const repeat = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(repeat.ok, 'repeating the identical target succeeds')
      check(repeat.diagnostics.iterations === 0, 'identical target needs no correction iteration')
      check(session.version() === versionBefore + 1, 'the repeat still commits a new version')
      check(JSON.stringify(geom3.toPolygons(session.geometry())) === geometryBefore, 'repeated target leaves the pose unchanged')
    }
  },
  {
    group: 'continuation',
    name: 'stepwise-and-whole-paths-reach-the-same-branch',
    run (check) {
      const whole = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const stepwise = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(whole.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'whole path succeeds')
      check(stepwise.advance([{ hinge: 0, angle: Math.PI / 6 }]).ok, 'first sub-path succeeds')
      check(stepwise.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'second sub-path continues from the last success')
      const gw = geom3.toPolygons(whole.geometry()); const gs = geom3.toPolygons(stepwise.geometry())
      let diff = 0
      gw.forEach((poly, f) => poly.vertices.forEach((v, i) => v.forEach((x, k) => { diff = Math.max(diff, Math.abs(x - gs[f].vertices[i][k])) })))
      check(diff <= 1e-12, 'stepwise continuation lands on the same solution branch as the single path')
      check(stepwise.version() === whole.version() + 1, 'the stepwise run records one extra committed version')
    }
  },
  {
    group: 'continuation',
    name: 'accepted-step-angle-change-is-bounded',
    run (check) {
      const coarse = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const fine = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const target = Math.PI / 6
      const delta = Math.PI / 2 - target
      const rc = coarse.advance([{ hinge: 0, angle: target }], { maxAngleStep: 0.2 })
      const rf = fine.advance([{ hinge: 0, angle: target }], { maxAngleStep: 0.02 })
      check(rc.ok && rf.ok, 'both step limits complete the path')
      check(rc.diagnostics.acceptedSteps >= Math.ceil(delta / 0.2), 'coarse run uses enough steps for its angle budget')
      check(rf.diagnostics.acceptedSteps >= Math.ceil(delta / 0.02), 'fine run uses enough steps for its smaller angle budget')
      check(rf.diagnostics.acceptedSteps > rc.diagnostics.acceptedSteps, 'a tighter angle limit forces more accepted sub-steps')
      check(Math.abs(fine.angles()[0] - target) <= 1e-10, 'the bounded path still reaches the exact target')
    }
  },
  {
    group: 'continuation',
    name: 'exhausted-budget-fails-atomically-and-recovers',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const starved = session.advance([{ hinge: 0, angle: Math.PI / 3 }], { maxIterations: 1, maxSteps: 2 })
      check(starved.ok === false, 'a starved iteration/step budget is reported as failure')
      check(typeof starved.reason === 'string' && starved.reason.length > 0, 'budget failure carries a reason')
      check(session.version() === 1, 'no intermediate pose is published on failure')
      check(session.solver().diagnostics().converged === true, 'the last successful (initial) report remains in place')
      check(session.angles().every((a) => Math.abs(a - Math.PI / 2) <= 1e-12), 'angles remain at the committed rest values')
      const recovered = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(recovered.ok, 'a later legal target continues from the last committed pose')
      check(Math.abs(session.angles()[0] - Math.PI / 3) <= 1e-10, 'recovery reaches the requested angle')
    }
  },
  {
    group: 'continuation',
    name: 'failure-keeps-last-success-and-allows-continuation',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 4 }]).ok, 'establish a committed folded pose')
      const snapshot = JSON.stringify(geom3.toPolygons(session.geometry()))
      const failed = session.advance([{ hinge: 0, angle: 1.0 }, { hinge: 1, angle: 1.0 }])
      check(failed.ok === false, 'infeasible segment fails')
      check(JSON.stringify(geom3.toPolygons(session.geometry())) === snapshot, 'queried geometry is still the previous success')
      const continued = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(continued.ok, 'a legal target after failure continues the session')
      check(Math.abs(session.angles()[0] - Math.PI / 3) <= 1e-10, 'continuation advances beyond the last success')
    }
  },
  {
    group: 'continuation',
    name: 'empty-targets-commit-unchanged-pose',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const before = session.angles().slice()
      const versionBefore = session.version()
      const result = session.advance([])
      check(result.ok, 'an empty target list is legal')
      check(session.version() === versionBefore + 1, 'empty advance still commits a version')
      check(session.angles().every((a, i) => Math.abs(a - before[i]) <= 1e-15), 'empty advance preserves every angle')
      check(result.diagnostics.iterations === 0 && result.diagnostics.acceptedSteps === 0, 'empty path spends no iteration budget')
    }
  },
  {
    group: 'continuation',
    name: 'two-sessions-interleave-independently',
    run (check) {
      const a = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const b = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(a.advance([{ hinge: 0, angle: Math.PI / 4 }]).ok, 'session A moves')
      check(b.advance([{ hinge: 0, angle: 2 * Math.PI / 3 }]).ok, 'session B moves to a different branch point')
      check(Math.abs(a.angles()[0] - Math.PI / 4) <= 1e-12, 'A keeps its own angle')
      check(a.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'A interleaves a second advance')
      check(Math.abs(a.angles()[0] - Math.PI / 3) <= 1e-12, 'A advances independently')
      check(Math.abs(b.angles()[0] - 2 * Math.PI / 3) <= 1e-12, 'B is unaffected by the interleaved A advance')
      check(a.solver() !== b.solver(), 'the two sessions own distinct solver states')
    }
  },
  {
    group: 'continuation',
    name: 'invalid-arguments-throw-without-touching-state',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const versionBefore = session.version()
      const throws = (fn) => { try { fn(); return false } catch (e) { return e instanceof TypeError || e instanceof RangeError } }
      check(throws(() => session.advance([{ hinge: 0, angle: NaN }])), 'non-finite angle throws')
      check(throws(() => session.advance([{ hinge: 0, angle: Math.PI }])), 'out-of-range angle throws')
      check(throws(() => session.advance([{ hinge: 0, angle: 0.5 }, { hinge: 0, angle: 0.6 }])), 'duplicate hinge throws')
      check(throws(() => session.advance([{ hinge: 9, angle: 0.5 }])), 'unknown hinge throws')
      check(throws(() => session.advance([{ hinge: 0, angle: 0.5 }], { tolerance: 0 })), 'bad tolerance throws')
      check(throws(() => session.advance([{ hinge: 0, angle: 0.5 }], { maxIterations: 1.5 })), 'non-integer budget throws')
      check(throws(() => session.advance([{ hinge: 0, angle: 0.5 }], { maxAngleStep: 0.3 })), 'oversized angle step throws')
      check(session.version() === versionBefore, 'throwing calls never change the committed version')
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'session remains usable after rejected arguments')
    }
  },

  // ============================================================ geometry
  {
    group: 'geometry',
    name: 'face-order-vertex-order-and-colors-are-preserved',
    run (check) {
      const source = squareTube()
      const session = model.folds.createPanelFold(source, { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'fold succeeds')
      const out = session.geometry()
      check(Array.isArray(out.color) && out.color.length === 4, 'geometry color is retained')
      check(out.color.every((c, i) => Math.abs(c - source.color[i]) <= 1e-12), 'geometry color values match the source')
      const polygons = geom3.toPolygons(out)
      check(polygons.length === source.polygons.length, 'panel count and face order are retained')
      polygons.forEach((poly, f) => {
        check(poly.vertices.length === source.polygons[f].vertices.length, `panel ${f} keeps its vertex count`)
        check(Array.isArray(poly.color) && poly.color.length === 4, `panel ${f} keeps a color`)
        check(poly.color.every((c, i) => Math.abs(c - source.polygons[f].color[i]) <= 1e-12), `panel ${f} color matches the source`)
      })
      check(mat4.isIdentity(out.transforms), 'returned geometry carries an identity transform')
    }
  },
  {
    group: 'geometry',
    name: 'all-pairwise-panel-distances-and-diagonals-rigid',
    run (check) {
      const restVertices = squareTube().polygons.map((p) => p.vertices)
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: 2 * Math.PI / 3 }]).ok, 'fold to a strongly non-flat pose')
      const polygons = geom3.toPolygons(session.geometry())
      let checks = 0
      for (let f = 0; f < restVertices.length; f++) {
        for (let i = 0; i < restVertices[f].length; i++) {
          for (let j = i + 1; j < restVertices[f].length; j++) {
            const rest = distance(restVertices[f][i], restVertices[f][j])
            const folded = distance(polygons[f].vertices[i], polygons[f].vertices[j])
            check(Math.abs(rest - folded) <= 1e-9, 'every edge and diagonal of every panel is preserved')
            checks++
          }
        }
      }
      check(checks === 4 * 6, 'all six pairwise distances of each quad panel were tested')
    }
  },
  {
    group: 'geometry',
    name: 'transforms-are-proper-se3-and-map-rest-to-current-points',
    run (check) {
      const rest = squareTube()
      const session = model.folds.createPanelFold(rest, { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'fold succeeds')
      const transforms = session.panelTransforms()
      check(transforms.length === 4, 'one matrix per panel')
      transforms.forEach((t, f) => {
        check(t.length === 16 && t.every((x) => Number.isFinite(x)), 'matrix is a finite 16-entry column-major array')
        check(Math.abs(t[3]) <= 1e-15 && Math.abs(t[7]) <= 1e-15 && Math.abs(t[11]) <= 1e-15 && t[15] === 1, 'last column is affine (0,0,0,1)')
        check(isOrthogonalDetOne(t), 'rotation block is orthogonal with determinant +1')
        const polygons = geom3.toPolygons(session.geometry())
        rest.polygons[f].vertices.forEach((v, i) => {
          const mapped = [
            t[0] * v[0] + t[4] * v[1] + t[8] * v[2] + t[12],
            t[1] * v[0] + t[5] * v[1] + t[9] * v[2] + t[13],
            t[2] * v[0] + t[6] * v[1] + t[10] * v[2] + t[14]
          ]
          mapped.forEach((x, k) => check(Math.abs(x - polygons[f].vertices[i][k]) <= 1e-10, 'matrix maps the materialized rest point to the current world point'))
        })
      })
      check(transforms[0].every((x, i) => Math.abs(x - (i % 5 === 0 ? 1 : 0)) <= 1e-15), 'the root panel transform stays identity')
    }
  },
  {
    group: 'geometry',
    name: 'returned-arrays-and-source-are-independently-owned',
    run (check) {
      const source = squareTube()
      const originalSource = JSON.stringify(source)
      const session = model.folds.createPanelFold(source, { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'fold succeeds')
      const g1 = session.geometry(); const t1 = session.panelTransforms(); const a1 = session.angles()
      geom3.toPolygons(g1)[0].vertices[0][0] = 12345
      t1[0][0] = 999
      a1[0] = 999
      const g2 = session.geometry(); const t2 = session.panelTransforms(); const a2 = session.angles()
      check(Math.abs(geom3.toPolygons(g2)[0].vertices[0][0] - 12345) > 1e-6, 'mutating a returned geometry does not reach the session')
      check(Math.abs(t2[0][0] - 1) <= 1e-15, 'mutating a returned transform does not reach the session')
      check(Math.abs(a2[0] - 999) > 1e-6, 'mutating returned angles does not reach the session')
      const d1 = session.solver().diagnostics(); d1.closureResidual = 7
      check(session.solver().diagnostics().closureResidual !== 7, 'diagnostics records are independent copies')
      source.polygons[0].vertices[0][0] = 42
      check(JSON.stringify(session.geometry()).length > 0 && Math.abs(geom3.toPolygons(session.geometry())[0].vertices[0][0] - 42) > 1e-6, 'later source mutation cannot change the session rest snapshot')
      check(originalSource.length > 0, 'test exercised the serialized source baseline')
    }
  },
  {
    group: 'geometry',
    name: 'lazy-source-transform-is-materialized-on-a-snapshot',
    run (check) {
      const source = squareTube()
      const serialized = JSON.stringify(source)
      const shifted = model.transforms.translate([2, 3, 4], source)
      check(shifted.polygons === source.polygons, 'lazy translate shares the source polygon array')
      const session = model.folds.createPanelFold(shifted, { root: 0, hinges: tubeHinges() })
      check(JSON.stringify(source) === serialized, 'constructing the session never writes through the source cache')
      check(shifted.polygons === source.polygons, 'the source lazy transform is still unmaterialized')
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'fold on a lazily transformed source succeeds')
      const polygons = geom3.toPolygons(session.geometry())
      const expectedOrigin = [2, 3, 4]
      polygons[0].vertices[0].forEach((x, k) => check(Math.abs(x - expectedOrigin[k]) <= 1e-9, 'the materialized rest offset carries into the folded pose'))
      check(Math.abs(model.measurements.measureArea(session.geometry()) - 4) <= 1e-9, 'area is unchanged by the rigid translation')
    }
  },
  {
    group: 'geometry',
    name: 'old-snapshot-stays-valid-and-frozen',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      check(session.advance([{ hinge: 0, angle: Math.PI / 3 }]).ok, 'first fold')
      const oldGeometry = session.geometry()
      const oldPoint = geom3.toPolygons(oldGeometry)[2].vertices[2].slice()
      check(session.advance([{ hinge: 0, angle: Math.PI / 6 }]).ok, 'second fold changes the live pose')
      check(Math.abs(geom3.toPolygons(oldGeometry)[2].vertices[2][0] - oldPoint[0]) <= 1e-15, 'the old geometry snapshot is frozen at the old pose')
      // the old snapshot still supports the standard consumers
      check(Math.abs(model.measurements.measureArea(oldGeometry) - 4) <= 1e-9, 'measureArea works on the old snapshot')
      const plane = model.geometries.poly3.plane(geom3.toPolygons(oldGeometry)[0])
      check(Math.abs(norm(plane.slice(0, 3)) - 1) <= 1e-12, 'poly3.plane works on the old snapshot and yields a unit normal')
      const rotated = model.transforms.rotateZ(Math.PI / 2, oldGeometry)
      check(geom3.toPolygons(rotated).length === 4, 'the old snapshot still accepts an ordinary affine transform')
      check(Math.abs(geom3.toPolygons(oldGeometry)[2].vertices[2][0] - oldPoint[0]) <= 1e-15, 'consuming the old snapshot never moves it')
    }
  },
  {
    group: 'geometry',
    name: 'diagnostics-are-measured-and-cached-normals-are-fresh',
    run (check) {
      const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: tubeHinges() })
      const initial = session.solver().diagnostics()
      check(initial.converged === true, 'initial diagnostics report convergence on the closed rest pose')
      check(Number.isFinite(initial.closureResidual) && initial.closureResidual >= 0, 'initial closure residual is finite and non-negative')
      check(Number.isFinite(initial.angleResidual) && initial.angleResidual >= 0, 'initial angle residual is finite and non-negative')
      check(Number.isInteger(initial.iterations) && Number.isInteger(initial.acceptedSteps), 'counters are integers')
      const result = session.advance([{ hinge: 0, angle: Math.PI / 3 }])
      check(result.diagnostics.converged === true, 'successful advance reports convergence')
      check(result.diagnostics.closureResidual <= 1e-9, 'reported closure residual meets the tolerance')
      check(result.diagnostics.angleResidual <= 1e-9, 'reported angle residual meets the tolerance')
      check(result.diagnostics.acceptedSteps >= 1 && result.diagnostics.iterations >= 0, 'real work is counted')
      const polygons = geom3.toPolygons(session.geometry())
      check(polygons.every((p) => p.plane === undefined), 'no polygon plane/normal cache is carried from the rest panels')
      const fresh = model.geometries.poly3.plane(polygons[0])
      check(norm(fresh.slice(0, 3)) === 1 || Math.abs(norm(fresh.slice(0, 3)) - 1) <= 1e-12, 'the new panel computes its own valid plane')
    }
  }
]

module.exports = { cases }
