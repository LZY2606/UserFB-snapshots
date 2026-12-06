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
 * The cube/tetrahedron partition and the oriented cut-face table live in
 * `./tetra-topology.js` and are shared with the contour-tree index so both
 * paths cut the very same six-tetrahedron complex.  The original sampling,
 * interpolation (including its historical threshold) and per-entry vertex
 * emission order are preserved here.
 */
"use strict";

var topology = require("./tetra-topology.js");
var cube_vertices = topology.CUBE_CORNERS;
var tetra_list = topology.TETRA_LIST;
var tetra_cut_faces = topology.TETRA_CUT_FACES;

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
    , edges = new Int32Array(12)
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

      //The shared cut table encodes the original switch cases: one oriented
      //triangle/quad per cut tetra, with edge records in emission order.
      var cutFace = tetra_cut_faces[triindex];
      if(!cutFace) {
        continue;
      }
      var face = [];
      for(var e=0; e<cutFace.length; ++e) {
        var edgeRecord = cutFace[e];
        face.push(interp(T[edgeRecord[0]], T[edgeRecord[1]]));
      }
      faces.push(face);
    }
  }

  return { positions: vertices, cells: faces };
}
