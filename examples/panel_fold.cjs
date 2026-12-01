#!/usr/bin/env node
'use strict'

/*
 * examples/panel_fold.cjs
 *
 * Drives the four-rectangle variable diamond tube (a closed ring of panels
 * with one non-tree loop hinge) through a real continuation trajectory:
 *
 *   1. fold hinge 0 from the rest right-angle pose (pi/2) to pi/3 in small
 *      absolute-target steps, recording every advance report;
 *   2. write the final folded geometry to folded.obj;
 *   3. drive the same hinge back to pi/2 and write restored.obj;
 *   4. write trajectory.json with the full recorded path and final metrics.
 *
 * Usage: node examples/panel_fold.cjs <output-directory>
 *
 * Only Node standard library modules and the bundled @jscad/modeling source
 * are used.
 */

const fs = require('node:fs')
const path = require('node:path')

const ROOT = path.resolve(__dirname, '..')
const model = require(path.join(ROOT, 'packages/modeling/src'))
const { squareTube, hinges } = require(path.join(ROOT, 'task_support/fixtures.cjs'))

const outputDir = process.argv[2] || path.join(ROOT, '.task-build', 'example-output')
fs.mkdirSync(outputDir, { recursive: true })

const THETA_REST = Math.PI / 2
const THETA_FOLDED = Math.PI / 3
const STEPS = 8

function writeObj(fileName, geometry, header) {
  const polygons = model.geometries.geom3.toPolygons(geometry)
  const lines = [
    '# panel_fold example OBJ',
    `# ${header}`,
    `# panels=${polygons.length}`,
    'o panel_fold'
  ]
  let offset = 1
  for (const polygon of polygons) {
    for (const vertex of polygon.vertices) {
      lines.push(`v ${vertex[0].toFixed(12)} ${vertex[1].toFixed(12)} ${vertex[2].toFixed(12)}`)
    }
    const face = polygon.vertices.map((_, i) => offset + i)
    lines.push(`f ${face.join(' ')}`)
    offset += polygon.vertices.length
  }
  fs.writeFileSync(path.join(outputDir, fileName), `${lines.join('\n')}\n`, 'utf8')
  return polygons.length
}

const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: hinges() })
const trajectory = {
  generator: 'examples/panel_fold.cjs',
  convention: 'signed dihedral atan2(axis dot (n_a x n_b), n_a dot n_b), axis = a-edge start->end',
  restAngle: THETA_REST,
  foldedAngle: THETA_FOLDED,
  stepsPerLeg: STEPS,
  records: []
}

function advanceAndRecord(phase, step, target) {
  const result = session.advance([{ hinge: 0, angle: target }], {
    maxIterations: 100,
    maxSteps: 128,
    maxAngleStep: 0.1,
    tolerance: 1e-9
  })
  if (!result.ok) {
    throw new Error(`panel_fold example: ${phase} step ${step} failed: ${result.reason}`)
  }
  trajectory.records.push({
    phase,
    step,
    targetAngle: target,
    version: session.version(),
    angles: session.angles().map((a) => Number(a.toFixed(12))),
    diagnostics: result.diagnostics
  })
  return result
}

// --- fold leg: pi/2 -> pi/3 in STEPS absolute targets ---------------------
for (let k = 1; k <= STEPS; k++) {
  const target = THETA_REST + (THETA_FOLDED - THETA_REST) * (k / STEPS)
  advanceAndRecord('fold', k, target)
}
const foldedGeometry = session.geometry()
const foldedPanelCount = writeObj('folded.obj', foldedGeometry, `diamond tube folded to hinge0=${THETA_FOLDED.toFixed(6)}`)
const foldedAngles = session.angles()
const foldedArea = model.measurements.measureArea(foldedGeometry)

// --- restore leg: pi/3 -> pi/2 ---------------------------------------------
for (let k = 1; k <= STEPS; k++) {
  const target = THETA_FOLDED + (THETA_REST - THETA_FOLDED) * (k / STEPS)
  advanceAndRecord('restore', k, target)
}
const restoredGeometry = session.geometry()
const restoredPanelCount = writeObj('restored.obj', restoredGeometry, `diamond tube restored to hinge0=${THETA_REST.toFixed(6)}`)
const restoredAngles = session.angles()
const restoredArea = model.measurements.measureArea(restoredGeometry)

trajectory.summary = {
  folded: {
    panelCount: foldedPanelCount,
    angles: foldedAngles.map((a) => Number(a.toFixed(12))),
    area: foldedArea,
    expectedAngles: [THETA_FOLDED, Math.PI - THETA_FOLDED, THETA_FOLDED, Math.PI - THETA_FOLDED].map((a) => Number(a.toFixed(12)))
  },
  restored: {
    panelCount: restoredPanelCount,
    angles: restoredAngles.map((a) => Number(a.toFixed(12))),
    area: restoredArea,
    expectedAngles: [THETA_REST, THETA_REST, THETA_REST, THETA_REST].map((a) => Number(a.toFixed(12)))
  },
  finalVersion: session.version(),
  solverDiagnostics: session.solver().diagnostics()
}

fs.writeFileSync(path.join(outputDir, 'trajectory.json'), `${JSON.stringify(trajectory, null, 2)}\n`, 'utf8')

console.log(`PANEL_FOLD_EXAMPLE_OK out=${outputDir}`)
console.log(`  folded.obj   panels=${foldedPanelCount} area=${foldedArea.toFixed(9)} angles=${foldedAngles.map((a) => a.toFixed(6)).join(',')}`)
console.log(`  restored.obj panels=${restoredPanelCount} area=${restoredArea.toFixed(9)} angles=${restoredAngles.map((a) => a.toFixed(6)).join(',')}`)
console.log(`  trajectory.json records=${trajectory.records.length} finalVersion=${session.version()}`)
