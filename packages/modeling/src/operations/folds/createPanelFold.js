'use strict'

// createPanelFold: a continuation-based rigid panel folding session for geom3.
//
// The session owns an independent, materialized "rest" snapshot of the source
// geometry. Every panel is moved by a single proper SE(3) transform; hinges are
// solved as hard closure + dihedral-angle constraints by the RigidPanelState
// predictor/corrector. See rigidPanelState.js for the numerical method and
// task_support/panel_api.md for the contracted interface.

const mat4 = require('../../maths/mat4')

const geom3 = require('../../geometries/geom3')
const geom3ApplyTransforms = require('../../geometries/geom3/applyTransforms')
const poly3 = require('../../geometries/poly3')

const RigidPanelState = require('./rigidPanelState')

const ANGLE_LIMIT = Math.PI - 0.05
const EPSILON = 1e-9

const isFiniteNumber = (v) => typeof v === 'number' && Number.isFinite(v)

const vecSubtract = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
const vecDot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const vecCross = (a, b) => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0]
]
const vecLength = (a) => Math.hypot(a[0], a[1], a[2])
const vecNormalize = (a) => {
  const l = vecLength(a)
  return [a[0] / l, a[1] / l, a[2] / l]
}
const cloneColor = (color) => (Array.isArray(color) ? color.slice() : undefined)

// Newell-style unit normal of a planar polygon in its stored winding.
const polygonNormal = (vertices) => {
  const n = [0, 0, 0]
  for (let i = 0; i < vertices.length; ++i) {
    const a = vertices[i]
    const b = vertices[(i + 1) % vertices.length]
    n[0] += (a[1] - b[1]) * (a[2] + b[2])
    n[1] += (a[2] - b[2]) * (a[0] + b[0])
    n[2] += (a[0] - b[0]) * (a[1] + b[1])
  }
  return vecNormalize(n)
}

// Validate convexity / planarity / positive area using the original winding.
const validatePanel = (vertices, scaleD, index) => {
  const n = vertices.length
  if (n < 3 || n > 8) throw new RangeError(`panel ${index} must have 3 to 8 vertices`)
  for (const v of vertices) {
    if (!Array.isArray(v) || v.length < 3 || v.some((x) => !isFiniteNumber(x))) {
      throw new TypeError(`panel ${index} has a non-finite vertex`)
    }
  }
  const normal = polygonNormal(vertices)
  if (!normal.every(isFiniteNumber)) {
    throw new RangeError(`panel ${index} has zero or invalid area`)
  }
  const ref = vertices[0]
  for (let i = 0; i < n; ++i) {
    const edge = vecSubtract(vertices[(i + 1) % n], vertices[i])
    if (vecLength(edge) <= EPSILON * scaleD) {
      throw new RangeError(`panel ${index} has a zero-length edge`)
    }
    const next = vecSubtract(vertices[(i + 2) % n], vertices[(i + 1) % n])
    const turn = vecDot(vecCross(edge, next), normal)
    if (turn < -EPSILON * vecLength(edge) * vecLength(next)) {
      throw new RangeError(`panel ${index} is not strictly convex in its winding`)
    }
    const outOfPlane = Math.abs(vecDot(vecSubtract(vertices[i], ref), normal))
    if (outOfPlane > 1e-7 * scaleD) {
      throw new RangeError(`panel ${index} is not planar`)
    }
  }
  return normal
}

// Deep-clone the source and materialize its lazy transform without ever
// writing through the caller's geometry or its polygon caches.
const materializeSnapshot = (source) => {
  if (!geom3.isA(source)) throw new TypeError('source must be a geom3')
  if (!Array.isArray(source.transforms) || source.transforms.length !== 16) {
    throw new TypeError('source geom3 has no valid transforms')
  }
  if (source.transforms.some((x) => !isFiniteNumber(x))) {
    throw new RangeError('source geom3 transform is not finite')
  }
  if (mat4.invert(mat4.create(), source.transforms) === null) {
    throw new RangeError('source geom3 transform is not invertible')
  }

  const polygons = source.polygons.map((polygon) => {
    const copy = poly3.create(polygon.vertices.map((v) => v.slice()))
    if (polygon.color) copy.color = polygon.color.slice()
    return copy
  })
  const snapshot = geom3.create(polygons)
  snapshot.transforms = source.transforms.slice()
  if (source.color) snapshot.color = source.color.slice()
  return geom3ApplyTransforms(snapshot)
}

const validateOptions = (options) => {
  const opts = options || {}
  const tolerance = opts.tolerance === undefined ? 1e-9 : opts.tolerance
  if (!isFiniteNumber(tolerance) || tolerance <= 0) {
    throw new RangeError('tolerance must be a positive finite number')
  }
  const positiveInt = (value, name, dflt) => {
    const v = value === undefined ? dflt : value
    if (!Number.isInteger(v) || v <= 0) throw new RangeError(`${name} must be a positive integer`)
    return v
  }
  const maxIterations = positiveInt(opts.maxIterations, 'maxIterations', 100)
  const maxSteps = positiveInt(opts.maxSteps, 'maxSteps', 128)
  const maxAngleStep = opts.maxAngleStep === undefined ? 0.1 : opts.maxAngleStep
  if (!isFiniteNumber(maxAngleStep) || maxAngleStep <= 0 || maxAngleStep > 0.25) {
    throw new RangeError('maxAngleStep must be within (0, 0.25] radians')
  }
  return { tolerance, maxIterations, maxSteps, maxAngleStep }
}

const createPanelFold = (source, parameters) => {
  if (!parameters || !Array.isArray(parameters.hinges)) {
    throw new TypeError('parameters.hinges must be an array')
  }
  const root = parameters.root
  const hingeInputs = parameters.hinges

  const rest = materializeSnapshot(source)
  const polygons = rest.polygons
  const panelCount = polygons.length
  // polygon colors are taken from the source because poly3.transform drops them
  const sourcePolygonColors = source.polygons.map((p) => cloneColor(p && p.color))
  if (panelCount < 1 || panelCount > 24) {
    throw new RangeError('createPanelFold expects between 1 and 24 panels')
  }
  if (!Number.isInteger(root) || root < 0 || root >= panelCount) {
    throw new RangeError('root panel index is not valid')
  }
  if (hingeInputs.length > 48) throw new RangeError('at most 48 hinges are supported')

  // bounding-box diagonal of the materialized rest geometry
  let min = [Infinity, Infinity, Infinity]
  let max = [-Infinity, -Infinity, -Infinity]
  for (const polygon of polygons) {
    for (const v of polygon.vertices) {
      for (let k = 0; k < 3; ++k) {
        min[k] = Math.min(min[k], v[k])
        max[k] = Math.max(max[k], v[k])
      }
    }
  }
  const scaleD = Math.max(1, vecLength(vecSubtract(max, min)))

  const restVertices = polygons.map((p) => p.vertices.map((v) => v.slice()))
  const restNormals = restVertices.map((vertices, i) => validatePanel(vertices, scaleD, i))

  const usedSides = new Set()
  const hingeDefs = hingeInputs.map((hinge, index) => {
    if (!hinge || !Number.isInteger(hinge.a) || !Number.isInteger(hinge.b) ||
      !Number.isInteger(hinge.edgeA) || !Number.isInteger(hinge.edgeB)) {
      throw new TypeError(`hinge ${index} needs integer a, b, edgeA and edgeB fields`)
    }
    const { a, b, edgeA, edgeB } = hinge
    if (a < 0 || a >= panelCount || b < 0 || b >= panelCount) {
      throw new RangeError(`hinge ${index} references a missing panel`)
    }
    if (a === b) throw new RangeError(`hinge ${index} cannot hinge a panel to itself`)
    const va = polygons[a].vertices
    const vb = polygons[b].vertices
    if (edgeA < 0 || edgeA >= va.length || edgeB < 0 || edgeB >= vb.length) {
      throw new RangeError(`hinge ${index} edge index is out of range`)
    }
    const pa0 = edgeA
    const pa1 = (edgeA + 1) % va.length
    const pb0 = edgeB
    const pb1 = (edgeB + 1) % vb.length
    const claimSide = (panel, i, j) => {
      const key = `${panel}:${Math.min(i, j)}:${Math.max(i, j)}`
      if (usedSides.has(key)) throw new RangeError(`panel ${panel} edge is used by more than one hinge`)
      usedSides.add(key)
    }
    claimSide(a, pa0, pa1)
    claimSide(b, pb0, pb1)

    const a0 = va[pa0]; const a1 = va[pa1]
    const b0 = vb[pb0]; const b1 = vb[pb1]
    // a edge start/end must coincide with b edge end/start respectively
    const coincide = (x, y) => vecLength(vecSubtract(x, y)) <= EPSILON * scaleD
    if (!coincide(a0, b1) || !coincide(a1, b0)) {
      throw new RangeError(`hinge ${index} shared edges do not meet end to end`)
    }
    const axisVector = vecSubtract(a1, a0)
    if (vecLength(axisVector) <= EPSILON * scaleD) {
      throw new RangeError(`hinge ${index} has a zero-length axis`)
    }
    return {
      a, b, pa0, pa1, pb0, pb1,
      p0: a0.slice(),
      p1: a1.slice(),
      axis: vecNormalize(axisVector)
    }
  })

  // connectivity of the panel graph through hinges
  const adjacency = restVertices.map(() => [])
  for (const h of hingeDefs) {
    adjacency[h.a].push(h.b)
    adjacency[h.b].push(h.a)
  }
  const seen = new Set([root])
  const queue = [root]
  while (queue.length) {
    const panel = queue.pop()
    for (const neighbor of adjacency[panel]) {
      if (!seen.has(neighbor)) {
        seen.add(neighbor)
        queue.push(neighbor)
      }
    }
  }
  if (seen.size !== panelCount) throw new RangeError('hinge graph must connect every panel to the root')

  const state = new RigidPanelState({
    restVertices,
    restNormals,
    root,
    hinges: hingeDefs,
    scaleD
  })
  state.initializeDiagnostics()

  let version = 1
  const geometryColor = cloneColor(rest.color)
  const polygonColors = sourcePolygonColors

  const validateTargets = (targets) => {
    if (!Array.isArray(targets)) throw new TypeError('advance targets must be an array')
    const driven = []
    const claimed = new Set()
    for (const target of targets) {
      if (!target || !Number.isInteger(target.hinge)) {
        throw new TypeError('each target needs an integer hinge index')
      }
      const { hinge, angle } = target
      if (hinge < 0 || hinge >= hingeDefs.length) {
        throw new RangeError(`target hinge ${hinge} is out of range`)
      }
      if (claimed.has(hinge)) throw new RangeError(`hinge ${hinge} is driven more than once`)
      if (!isFiniteNumber(angle)) throw new TypeError(`hinge ${hinge} angle must be a finite number`)
      if (Math.abs(angle) >= ANGLE_LIMIT) {
        throw new RangeError(`hinge ${hinge} angle crosses the +/-pi branch cut limit`)
      }
      claimed.add(hinge)
      driven.push({ hinge, angle })
    }
    return driven
  }

  // rebuild an independent geom3 in the current pose, with identity transforms
  const buildGeometry = () => {
    const transforms = state.panelTransforms()
    const outputPolygons = restVertices.map((vertices, panel) => {
      const matrix = transforms[panel]
      const moved = vertices.map((v) => [
        matrix[0] * v[0] + matrix[4] * v[1] + matrix[8] * v[2] + matrix[12],
        matrix[1] * v[0] + matrix[5] * v[1] + matrix[9] * v[2] + matrix[13],
        matrix[2] * v[0] + matrix[6] * v[1] + matrix[10] * v[2] + matrix[14]
      ])
      const polygon = poly3.create(moved)
      const color = polygonColors[panel]
      if (color) polygon.color = color.slice()
      return polygon
    })
    const geometry = geom3.create(outputPolygons)
    if (geometryColor) geometry.color = geometryColor.slice()
    return geometry
  }

  return {
    version () {
      return version
    },
    geometry () {
      return buildGeometry()
    },
    panelTransforms () {
      return state.panelTransforms()
    },
    angles () {
      return state.angles()
    },
    solver () {
      return state
    },
    advance (targets, options = {}) {
      const driven = validateTargets(targets)
      const opts = validateOptions(options)
      const result = state.advance(driven, opts)
      if (result.ok) version += 1
      return {
        ok: result.ok,
        reason: result.reason,
        diagnostics: result.diagnostics
      }
    }
  }
}

module.exports = createPanelFold
