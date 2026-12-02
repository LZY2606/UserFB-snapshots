/**
 * Marching Tetrahedra in Javascript
 *
 * Based on Paul Bourke's implementation
 *  http://local.wasp.uwa.edu.au/~pbourke/geometry/polygonise/
 *
 * (Several bug fixes were made to deal with oriented faces)
 *
 * Javascript port by Mikola Lysenko
 *
 * The cube/tetrahedron partition and the oriented cut table live in
 * ./tetrahedra.js and are shared with the contour-index path.  The
 * sampling, interpolation and emitted vertex/face ordering below are
 * unchanged from the original entry.
 */
var tetra = require("./tetrahedra.js");
var cube_vertices = tetra.CUBE_VERTICES;
var tetra_list = tetra.TETRA_LIST;
var cut_cases = tetra.TETRA_CUT_CASES;

exports.marchingTetrahedra = function(dims, potential, bounds) {

  if(!bounds) {
    bounds = [[0,0,0], dims];
  }

  var scale     = [0,0,0];
  var shift     = [0,0,0];
  for(var i=0; i<3; ++i) {
    scale[i] = (bounds[1][i] - bounds[0][i]) / dims[i];
    shift[i] = bounds[0][i];
  }

   var vertices = []
    , faces = []
    , n = 0
    , grid = new Float32Array(8)
    , x = [0,0,0];

  function interp(i0, i1) {
    var g0 = grid[i0]
      , g1 = grid[i1]
      , p0 = cube_vertices[i0]
      , p1 = cube_vertices[i1]
      , v  = [x[0], x[1], x[2]]
      , t = g0 - g1;
    if(Math.abs(t) > 1e-6) {
      t = g0 / t;
    }
    for(var i=0; i<3; ++i) {
      v[i] = scale[i] * (v[i] + p0[i] + t * (p1[i] - p0[i])) + shift[i];
    }
    vertices.push(v);
    return vertices.length - 1;
  }

  //March over the volume
  for(x[2]=0; x[2]<dims[2]-1; ++x[2], n+=dims[0])
  for(x[1]=0; x[1]<dims[1]-1; ++x[1], ++n)
  for(x[0]=0; x[0]<dims[0]-1; ++x[0], ++n) {
    //Read in cube
    for(var i=0; i<8; ++i) {
      var cube_vert = cube_vertices[i];
      grid[i] = potential(
        scale[0]*(x[0]+cube_vert[0])+shift[0],
        scale[1]*(x[1]+cube_vert[1])+shift[1],
        scale[2]*(x[2]+cube_vert[2])+shift[2]);
    }
    for(var i=0; i<tetra_list.length; ++i) {
      var T = tetra_list[i]
        , triindex = 0;
      if (grid[T[0]] < 0) triindex |= 1;
      if (grid[T[1]] < 0) triindex |= 2;
      if (grid[T[2]] < 0) triindex |= 4;
      if (grid[T[3]] < 0) triindex |= 8;

      var polygon = cut_cases[triindex];
      if(!polygon) {
        continue;
      }
      //Each mask produces exactly one oriented triangle/quad.  The corner
      //pairs preserve the original interp(T[a], T[b]) call order.
      for(var p=0; p<polygon.length; ++p) {
        var corners = polygon[p]
          , face = [];
        for(var k=0; k<corners.length; ++k) {
          var edge = corners[k];
          face.push(interp(T[edge[0]], T[edge[1]]));
        }
        faces.push(face);
      }
    }
  }

  return { positions: vertices, cells: faces };
}
