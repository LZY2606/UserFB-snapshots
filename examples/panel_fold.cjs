'use strict'

// End-to-end example: fold the four-panel variable diamond tube along a real
// continuation path, write the folded and restored meshes as Wavefront OBJ and
// the recorded trajectory as JSON. No dependencies beyond Node's standard
// library and the bundled modeling source.

const fs = require('node:fs')
const path = require('node:path')

const model = require('../packages/modeling/src')
const { squareTube, hinges } = require('../task_support/fixtures.cjs')

const geom3 = model.geometries.geom3

// Serialize a geom3 to OBJ. Polygons keep their own vertex lists (shared hinge
// points are duplicated), which is valid Wavefront OBJ.
const toObj = (geometry) => {
  const polygons = geom3.toPolygons(geometry)
  const lines = ['# folded panel geometry written by examples/panel_fold.cjs']
  let index = 1
  for (const polygon of polygons) {
    for (const v of polygon.vertices) {
      lines.push(`v ${v[0].toFixed(10)} ${v[1].toFixed(10)} ${v[2].toFixed(10)}`)
    }
    const face = polygon.vertices.map(() => index++).join(' ')
    lines.push(`f ${face}`)
  }
  return lines.join('\n') + '\n'
}

const main = () => {
  const outDir = process.argv[2]
  if (!outDir) throw new Error('usage: node examples/panel_fold.cjs <output-directory>')
  fs.mkdirSync(outDir, { recursive: true })

  const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: hinges() })
  const restAngle = Math.PI / 2
  const foldedAngle = Math.PI / 3

  // drive the tube through a real piecewise continuation path, recording each
  // committed pose independently of the session internals
  const pathAngles = [1.45, 1.3, 1.15, foldedAngle]
  const trajectory = [{
    step: 0,
    drivenAngle: restAngle,
    angles: session.angles(),
    diagnostics: session.solver().diagnostics()
  }]
  for (let i = 0; i < pathAngles.length; i++) {
    const result = session.advance([{ hinge: 0, angle: pathAngles[i] }])
    if (!result.ok) throw new Error(`trajectory step ${i} failed: ${result.reason}`)
    trajectory.push({
      step: i + 1,
      drivenAngle: pathAngles[i],
      angles: session.angles(),
      diagnostics: result.diagnostics
    })
  }

  const folded = session.geometry()
  fs.writeFileSync(path.join(outDir, 'folded.obj'), toObj(folded))

  // continue back along the same branch to the rest pose
  const restore = session.advance([{ hinge: 0, angle: restAngle }])
  if (!restore.ok) throw new Error(`restore failed: ${restore.reason}`)
  const restored = session.geometry()
  fs.writeFileSync(path.join(outDir, 'restored.obj'), toObj(restored))

  fs.writeFileSync(path.join(outDir, 'trajectory.json'), JSON.stringify({
    restAngle,
    foldedAngle,
    panelCount: session.solver().panelCount(),
    hingeCount: session.solver().hingeCount(),
    points: trajectory
  }, null, 2) + '\n')

  console.log(`panel_fold example wrote folded.obj, restored.obj, trajectory.json to ${outDir}`)
}

main()
