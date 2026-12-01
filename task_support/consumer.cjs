const assert = require('node:assert/strict')
const model = require('../packages/modeling/src')
const fold = require('../packages/modeling/src/operations/folds')
const RigidPanelState = require('../packages/modeling/src/operations/folds/rigidPanelState')
const { squareTube, hinges } = require('./fixtures.cjs')
const finite = (v) => assert.ok(Number.isFinite(v), `CONSUMER_FINITE ${v}`)
const close = (a, b, tol = 1e-8) => { finite(a); finite(b); assert.ok(Math.abs(a - b) <= tol, `CONSUMER_VALUE ${a} != ${b}`) }
assert.equal(typeof model.folds.createPanelFold, 'function')
assert.equal(fold.createPanelFold, model.folds.createPanelFold)
const input = squareTube(); const original = JSON.stringify(input)
const s = model.folds.createPanelFold(input, { root: 0, hinges: hinges() })
assert.equal(s.version(), 1)
const state = s.solver(); assert.ok(state instanceof RigidPanelState)
assert.equal(state.panelCount(), 4); assert.equal(state.hingeCount(), 4)
const theta = Math.PI / 3
const result = s.advance([{ hinge: 0, angle: theta }], { maxIterations: 100, maxSteps: 128, maxAngleStep: 0.1, tolerance: 1e-9 })
assert.equal(result.ok, true); assert.equal(s.version(), 2); assert.equal(s.solver(), state)
const diag = state.diagnostics()
assert.equal(diag.converged, true)
for (const key of ['closureResidual', 'angleResidual', 'iterations', 'acceptedSteps']) { finite(diag[key]); assert.ok(diag[key] >= 0) }
close(diag.closureResidual, 0); close(diag.angleResidual, 0)
assert.ok(Number.isInteger(diag.iterations) && Number.isInteger(diag.acceptedSteps) && diag.acceptedSteps >= 6)
const angles = s.angles(); assert.equal(angles.length, 4)
angles.forEach((a, i) => close(a, i % 2 ? Math.PI - theta : theta))
const g = s.geometry(); const polys = model.geometries.geom3.toPolygons(g)
assert.equal(polys.length, 4); g.color.forEach(finite); assert.deepEqual(g.color, input.color)
const transforms = s.panelTransforms(); assert.equal(transforms.length, 4)
const p = [[0, 0], [1, 0], [1 + Math.cos(theta), Math.sin(theta)], [Math.cos(theta), Math.sin(theta)]]
const normals = []
for (let f = 0; f < 4; ++f) {
 const t = transforms[f]; assert.equal(t.length, 16); t.forEach(finite)
 for (let j = 0; j < 4; ++j) close(t[4 * j + 3], j === 3 ? 1 : 0)
 for (let j = 0; j < 3; ++j) for (let k = 0; k < 3; ++k) { let dot = 0; for (let a = 0; a < 3; ++a) dot += t[4 * j + a] * t[4 * k + a]; close(dot, j === k ? 1 : 0) }
 const det = t[0] * (t[5]*t[10]-t[6]*t[9]) - t[4] * (t[1]*t[10]-t[2]*t[9]) + t[8]*(t[1]*t[6]-t[2]*t[5]); close(det, 1)
 polys[f].color.forEach(finite); assert.deepEqual(polys[f].color, input.polygons[f].color); assert.equal(polys[f].vertices.length, 4)
 const expected = [[...p[f], 0], [...p[(f + 1) % 4], 0], [...p[(f + 1) % 4], 1], [...p[f], 1]]
 polys[f].vertices.forEach((v, i) => { assert.equal(v.length, 3); for (let k = 0; k < 3; ++k) { close(v[k], expected[i][k]); let projected = t[12 + k]; for (let j = 0; j < 3; ++j) projected += t[4*j+k]*input.polygons[f].vertices[i][j]; close(v[k], projected) } })
 const plane = model.geometries.poly3.plane(polys[f]); plane.forEach(finite); close(Math.hypot(...plane.slice(0, 3)), 1); normals.push(plane.slice(0, 3))
}
for (let i = 0; i < 16; ++i) close(transforms[0][i], i % 5 === 0 ? 1 : 0)
close(model.measurements.measureArea(g), 4)
assert.equal(JSON.stringify(input), original)
console.log('PANEL_API_CONSUMER_OK')
