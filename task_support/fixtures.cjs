// Geometric input fixture only, not a folding implementation.
const { geometries } = require('../packages/modeling/src')
const squareTube = () => {
 const p = [[0, 0], [1, 0], [1, 1], [0, 1]]
 const g = geometries.geom3.fromPoints(p.map((a, i) => {
  const b = p[(i + 1) % 4]
  return [[...a, 0], [...b, 0], [...b, 1], [...a, 1]]
 }))
 g.color = [0.1, 0.2, 0.3, 1]
 g.polygons.forEach((f, i) => { f.color = [i / 4, 0.25, 0.75, 1] })
 return g
}
const hinges = () => [0, 1, 2, 3].map((a) => ({ a, b: (a + 1) % 4, edgeA: 1, edgeB: 3 }))
module.exports = { squareTube, hinges }
