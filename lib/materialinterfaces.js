/**
 * Multi-material interface extraction.
 *
 * Uses the same regular grid and cube-to-tetrahedron decomposition as
 * marchingtetrahedra.js, but every sample carries one score per material
 * instead of a single signed scalar. Inside a tetrahedron the scores are
 * interpolated linearly from the four corner samples.
 *
 * The material with the highest score owns a point; when several materials
 * tie for the highest score the smallest material index wins ownership.
 * For every material pair (a, b), a < b, the interface is the surface
 * s[a] == s[b], restricted to the region where both a and b attain the
 * current maximum score. A face is only emitted when the two sides of the
 * surface are actually dominated by a and b (a material that only ties on
 * a plane and owns no volume on either side produces no face), and no
 * shell is generated on the domain boundary.
 *
 * Interface vertices inside a tetrahedron lie on its boundary:
 *   - on tetrahedron edges, where the interpolated scores of a pair meet
 *   - in the interior of tetrahedron faces, where three materials meet
 * The same physical point on a shared tetrahedron face, including across
 * voxel boundaries, always maps to one shared mesh index, so junction
 * lines stitch together exactly.
 */

var cube_vertices = [
        [0, 0, 0]
      , [1, 0, 0]
      , [1, 1, 0]
      , [0, 1, 0]
      , [0, 0, 1]
      , [1, 0, 1]
      , [1, 1, 1]
      , [0, 1, 1] ]
  , tetra_list = [
        [0, 2, 3, 7]
      , [0, 6, 2, 7]
      , [0, 4, 6, 7]
      , [0, 6, 1, 2]
      , [0, 1, 6, 4]
      , [5, 6, 1, 4] ]
  , tetra_edges = [
        [0, 1], [0, 2], [0, 3], [1, 2], [1, 3], [2, 3] ]
  , tetra_faces = [
        [0, 1, 2], [0, 1, 3], [0, 2, 3], [1, 2, 3] ];

var EPS = 1e-12;
var KEY_SCALE = 1e10;

function winnerIndex(values) {
  var hi = -Infinity
    , best = 0;
  for (var i = 0; i < values.length; ++i) {
    if (values[i] > hi + EPS) {
      hi = values[i];
      best = i;
    }
  }
  return best;
}

function winnerList(values) {
  var hi = -Infinity
    , out = [];
  for (var i = 0; i < values.length; ++i) {
    if (values[i] > hi + EPS) {
      hi = values[i];
      out = [i];
    } else if (Math.abs(values[i] - hi) <= EPS) {
      out.push(i);
    }
  }
  return out;
}

function contains(list, value) {
  for (var i = 0; i < list.length; ++i) {
    if (list[i] === value) return true;
  }
  return false;
}

function solve2(A, b) {
  var det = A[0][0] * A[1][1] - A[0][1] * A[1][0];
  if (Math.abs(det) < 1e-14) return null;
  return [
    (b[0] * A[1][1] - A[0][1] * b[1]) / det,
    (A[0][0] * b[1] - b[0] * A[1][0]) / det
  ];
}

function solve3(A, b) {
  var m00 = A[0][0], m01 = A[0][1], m02 = A[0][2]
    , m10 = A[1][0], m11 = A[1][1], m12 = A[1][2]
    , m20 = A[2][0], m21 = A[2][1], m22 = A[2][2]
    , det = m00 * (m11 * m22 - m12 * m21)
          - m01 * (m10 * m22 - m12 * m20)
          + m02 * (m10 * m21 - m11 * m20);
  if (Math.abs(det) < 1e-14) return null;
  var inv = 1 / det;
  return [
    ((m11 * m22 - m12 * m21) * b[0]
      + (m02 * m21 - m01 * m22) * b[1]
      + (m01 * m12 - m02 * m11) * b[2]) * inv,
    ((m12 * m20 - m10 * m22) * b[0]
      + (m00 * m22 - m02 * m20) * b[1]
      + (m02 * m10 - m00 * m12) * b[2]) * inv,
    ((m10 * m21 - m11 * m20) * b[0]
      + (m01 * m20 - m00 * m21) * b[1]
      + (m00 * m11 - m01 * m10) * b[2]) * inv
  ];
}

function pointKey(p) {
  return Math.round(p[0] * KEY_SCALE) + ','
       + Math.round(p[1] * KEY_SCALE) + ','
       + Math.round(p[2] * KEY_SCALE);
}

function faceKeyOf(ids) {
  return ids.slice().sort(function (a, b) { return a - b; }).join('/');
}

exports.materialInterfaces = function (dims, scores, bounds) {

  if (!bounds) {
    bounds = [[0, 0, 0], dims];
  }

  var scale = [0, 0, 0]
    , shift = [0, 0, 0];
  for (var i = 0; i < 3; ++i) {
    scale[i] = (bounds[1][i] - bounds[0][i]) / dims[i];
    shift[i] = bounds[0][i];
  }

  var nx = dims[0], ny = dims[1], nz = dims[2];

  function gridId(gx, gy, gz) {
    return (gz * ny + gy) * nx + gx;
  }

  function worldPoint(gx, gy, gz) {
    return [
      scale[0] * gx + shift[0],
      scale[1] * gy + shift[1],
      scale[2] * gz + shift[2]
    ];
  }

  // Sample the score of every material on the grid vertices.
  var grid = new Array(nx * ny * nz)
    , materialCount = 0;
  for (var gz = 0; gz < nz; ++gz)
  for (var gy = 0; gy < ny; ++gy)
  for (var gx = 0; gx < nx; ++gx) {
    var wp = worldPoint(gx, gy, gz)
      , sample = scores(wp[0], wp[1], wp[2]);
    var arr = Array.prototype.slice.call(sample);
    grid[gridId(gx, gy, gz)] = arr;
    if (arr.length > materialCount) materialCount = arr.length;
  }
  // A material missing from a shorter score array can never attain the
  // maximum; pad with -Infinity so every sample has a uniform length.
  for (var gi = 0; gi < grid.length; ++gi) {
    while (grid[gi].length < materialCount) grid[gi].push(-Infinity);
  }

  // Build every tetrahedron of the grid and register the tetrahedron
  // faces. A face shared by two tetrahedra maps to both records; a face
  // with a single record lies on the domain boundary.
  var tets = []
    , faceMap = new Map();
  for (var x = 0; x < nx - 1; ++x)
  for (var y = 0; y < ny - 1; ++y)
  for (var z = 0; z < nz - 1; ++z) {
    var cornerId = new Array(8)
      , cornerP = new Array(8);
    for (var c = 0; c < 8; ++c) {
      var cv = cube_vertices[c];
      cornerId[c] = gridId(x + cv[0], y + cv[1], z + cv[2]);
      cornerP[c] = worldPoint(x + cv[0], y + cv[1], z + cv[2]);
    }
    for (var ti = 0; ti < tetra_list.length; ++ti) {
      var T = tetra_list[ti]
        , rec = {
            ids: [T[0], T[1], T[2], T[3]].map(function (k) { return cornerId[k]; }),
            P: [cornerP[T[0]], cornerP[T[1]], cornerP[T[2]], cornerP[T[3]]],
            S: [grid[cornerId[T[0]]], grid[cornerId[T[1]]],
                grid[cornerId[T[2]]], grid[cornerId[T[3]]]]
          };
      var tetIndex = tets.length;
      tets.push(rec);
      for (var fj = 0; fj < tetra_faces.length; ++fj) {
        var ff = tetra_faces[fj]
          , key = faceKeyOf([rec.ids[ff[0]], rec.ids[ff[1]], rec.ids[ff[2]]])
          , list = faceMap.get(key);
        if (!list) {
          list = [];
          faceMap.set(key, list);
        }
        list.push(tetIndex);
      }
    }
  }

  // Cached geometry derived per tetrahedron: edge matrix M (edge vectors
  // as columns, mapping barycentric slopes to world displacements), its
  // transpose, and score interpolation.
  function tetGeometry(rec) {
    if (rec._geo) return rec._geo;
    var P = rec.P
      , E = [
          [P[1][0] - P[0][0], P[1][1] - P[0][1], P[1][2] - P[0][2]],
          [P[2][0] - P[0][0], P[2][1] - P[0][1], P[2][2] - P[0][2]],
          [P[3][0] - P[0][0], P[3][1] - P[0][1], P[3][2] - P[0][2]]
        ]
      , M = [
          [E[0][0], E[1][0], E[2][0]],
          [E[0][1], E[1][1], E[2][1]],
          [E[0][2], E[1][2], E[2][2]]
        ]
      , Mt = [
          [M[0][0], M[1][0], M[2][0]],
          [M[0][1], M[1][1], M[2][1]],
          [M[0][2], M[1][2], M[2][2]]
        ];

    function barycentric(p) {
      var sol = solve3(M, [p[0] - P[0][0], p[1] - P[0][1], p[2] - P[0][2]]);
      if (!sol) return null;
      return [1 - sol[0] - sol[1] - sol[2], sol[0], sol[1], sol[2]];
    }

    function scoreAt(lambda) {
      var out = new Array(materialCount);
      for (var m = 0; m < materialCount; ++m) {
        out[m] = lambda[0] * rec.S[0][m] + lambda[1] * rec.S[1][m]
               + lambda[2] * rec.S[2][m] + lambda[3] * rec.S[3][m];
      }
      return out;
    }

    // World-space gradient of the score difference s[a] - s[b].
    function pairGradient(a, b) {
      var delta = [
            rec.S[1][a] - rec.S[1][b] - (rec.S[0][a] - rec.S[0][b]),
            rec.S[2][a] - rec.S[2][b] - (rec.S[0][a] - rec.S[0][b]),
            rec.S[3][a] - rec.S[3][b] - (rec.S[0][a] - rec.S[0][b])
          ];
      return solve3(Mt, delta);
    }

    rec._geo = {
      barycentric: barycentric,
      scoreAt: scoreAt,
      pairGradient: pairGradient
    };
    return rec._geo;
  }

  // Winner of a world point, walking across shared tetrahedron faces when
  // the point leaves the current tetrahedron. A walk through a domain
  // boundary face fails (no material owns the outside).
  function ownerAt(tetIndex, p) {
    for (var hop = 0; hop < 8; ++hop) {
      var rec = tets[tetIndex]
        , geo = tetGeometry(rec)
        , lambda = geo.barycentric(p);
      if (!lambda) return -1;
      var outside = -1;
      for (var i = 0; i < 4; ++i) {
        if (lambda[i] < -EPS) {
          if (outside < 0 || lambda[i] < lambda[outside]) outside = i;
        }
      }
      if (outside < 0) {
        return winnerIndex(geo.scoreAt(lambda));
      }
      var faceIds = [];
      for (var j = 0; j < 4; ++j) {
        if (j !== outside) faceIds.push(rec.ids[j]);
      }
      var neighbors = faceMap.get(faceKeyOf(faceIds));
      if (!neighbors) return -1;
      var next = -1;
      for (var k = 0; k < neighbors.length; ++k) {
        if (neighbors[k] !== tetIndex) { next = neighbors[k]; break; }
      }
      if (next < 0) return -1; // domain boundary: no region on that side
      tetIndex = next;
    }
    return -1;
  }

  var vertices = []
    , vertexIndex = new Map()
    , faces = []
    , faceSeen = new Set();

  function vertexFor(p) {
    var key = pointKey(p);
    var idx = vertexIndex.get(key);
    if (idx === undefined) {
      idx = vertices.length;
      vertexIndex.set(key, idx);
      vertices.push([p[0], p[1], p[2]]);
    }
    return idx;
  }

  function emitFace(points, a, b, planeGradient) {
    var ids = points.map(vertexFor);

    // Orient the winding so the normal points from material a (low)
    // towards material b (high): grad(s[a]-s[b]) points towards a, so
    // the required normal is its negation.
    var glen = Math.hypot(planeGradient[0], planeGradient[1], planeGradient[2]);
    if (glen <= EPS) return;
    var target = [
      -planeGradient[0] / glen,
      -planeGradient[1] / glen,
      -planeGradient[2] / glen
    ];

    for (var k = 1; k + 1 < ids.length; ++k) {
      var tri = [ids[0], ids[k], ids[k + 1]];
      var p0 = vertices[tri[0]]
        , p1 = vertices[tri[1]]
        , p2 = vertices[tri[2]]
        , u = [p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]]
        , v = [p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]]
        , n = [
            u[1] * v[2] - u[2] * v[1],
            u[2] * v[0] - u[0] * v[2],
            u[0] * v[1] - u[1] * v[0]
          ]
        , nlen = Math.hypot(n[0], n[1], n[2]);
      if (nlen <= EPS) continue; // drop zero-area patches
      if (n[0] * target[0] + n[1] * target[1] + n[2] * target[2] < 0) {
        var tmp = tri[1];
        tri[1] = tri[2];
        tri[2] = tmp;
      }
      var faceKey = tri.slice().sort(function (q, r) { return q - r; }).join('/')
                  + '#' + a + ',' + b;
      if (faceSeen.has(faceKey)) continue;
      faceSeen.add(faceKey);
      faces.push({ indices: tri, materials: [a, b] });
    }
  }

  for (var tetI = 0; tetI < tets.length; ++tetI) {
    var rec = tets[tetI]
      , P = rec.P
      , S = rec.S
      , geo = tetGeometry(rec);

    // All interface vertices of this tetrahedron, keyed by position,
    // each carrying the materials tied for the maximum there.
    var candidates = new Map();

    function addCandidate(p, values) {
      var w = winnerList(values)
        , key = pointKey(p)
        , entry = candidates.get(key);
      if (!entry) {
        candidates.set(key, { p: p, w: w });
      } else {
        for (var k = 0; k < w.length; ++k) {
          if (!contains(entry.w, w[k])) entry.w.push(w[k]);
        }
      }
    }

    // --- Points on tetrahedron edges: pair equality crossings ---
    for (var ei = 0; ei < tetra_edges.length; ++ei) {
      var e0 = tetra_edges[ei][0]
        , e1 = tetra_edges[ei][1];
      for (var a = 0; a < materialCount; ++a)
      for (var b = a + 1; b < materialCount; ++b) {
        var d0 = S[e0][a] - S[e0][b]
          , d1 = S[e1][a] - S[e1][b];
        if (!isFinite(d0) || !isFinite(d1)) continue;
        if (Math.abs(d0) <= EPS && Math.abs(d1) <= EPS) {
          // The whole edge lies in the equality plane: its endpoints are
          // part of the interface polygon (the winner filter keeps only
          // those where a and b actually attain the maximum).
          var wA = winnerList(S[e0])
            , wB = winnerList(S[e1]);
          if (contains(wA, a) && contains(wA, b)) addCandidate(P[e0], S[e0]);
          if (contains(wB, a) && contains(wB, b)) addCandidate(P[e1], S[e1]);
          continue;
        }
        if (Math.abs(d0 - d1) <= EPS) continue;
        var t = d0 / (d0 - d1);
        if (t < -EPS || t > 1 + EPS) continue;
        if (t < 0) t = 0;
        else if (t > 1) t = 1;
        var ep = [
              P[e0][0] + t * (P[e1][0] - P[e0][0]),
              P[e0][1] + t * (P[e1][1] - P[e0][1]),
              P[e0][2] + t * (P[e1][2] - P[e0][2])
            ]
          , ev = new Array(materialCount);
        for (var mm = 0; mm < materialCount; ++mm) {
          ev[mm] = S[e0][mm] + t * (S[e1][mm] - S[e0][mm]);
        }
        var w = winnerList(ev);
        if (contains(w, a) && contains(w, b)) addCandidate(ep, ev);
      }
    }

    // --- Points inside tetrahedron faces: triple material junctions ---
    for (var fi = 0; fi < tetra_faces.length; ++fi) {
      var f0 = tetra_faces[fi][0]
        , f1 = tetra_faces[fi][1]
        , f2 = tetra_faces[fi][2];
      for (var ta = 0; ta < materialCount; ++ta)
      for (var tb = ta + 1; tb < materialCount; ++tb)
      for (var tc = tb + 1; tc < materialCount; ++tc) {
        var dI0 = S[f0][ta] - S[f0][tb]
          , dJ0 = S[f1][ta] - S[f1][tb]
          , dK0 = S[f2][ta] - S[f2][tb]
          , eI0 = S[f0][ta] - S[f0][tc]
          , eJ0 = S[f1][ta] - S[f1][tc]
          , eK0 = S[f2][ta] - S[f2][tc]
          , sol2 = solve2([
              [dJ0 - dI0, dK0 - dI0],
              [eJ0 - eI0, eK0 - eI0]
            ], [-dI0, -eI0]);
        if (!sol2 || !isFinite(sol2[0]) || !isFinite(sol2[1])) continue;
        var u = sol2[0]
          , v = sol2[1]
          , wlam = 1 - u - v;
        if (u < -EPS || v < -EPS || wlam < -EPS) continue;
        if (u < 0) u = 0;
        if (v < 0) v = 0;
        if (wlam < 0) wlam = 0;
        var lam = [0, 0, 0, 0]
          , fp = [0, 0, 0];
        lam[f0] = wlam; lam[f1] = u; lam[f2] = v;
        for (var kk = 0; kk < 3; ++kk) {
          fp[kk] = lam[0] * P[0][kk] + lam[1] * P[1][kk]
                 + lam[2] * P[2][kk] + lam[3] * P[3][kk];
        }
        var fv = geo.scoreAt(lam)
          , fw = winnerList(fv);
        if (contains(fw, ta) && contains(fw, tb) && contains(fw, tc)) {
          addCandidate(fp, fv);
        }
      }
    }

    // --- Build one interface polygon per material pair ---
    for (var pa = 0; pa < materialCount; ++pa)
    for (var pb = pa + 1; pb < materialCount; ++pb) {
      var gradient = geo.pairGradient(pa, pb);
      if (!gradient || !gradient.every(isFinite)) continue;
      if (Math.hypot(gradient[0], gradient[1], gradient[2]) <= EPS) continue;

      var pts = [];
      candidates.forEach(function (entry) {
        if (contains(entry.w, pa) && contains(entry.w, pb)) {
          pts.push(entry.p);
        }
      });
      if (pts.length < 3) continue;

      // Project the coplanar points onto a 2D basis of the interface
      // plane and order them around their centroid (the polygon is the
      // convex intersection of the plane with the tetrahedron).
      var gl = Math.hypot(gradient[0], gradient[1], gradient[2])
        , gn = [gradient[0] / gl, gradient[1] / gl, gradient[2] / gl]
        , e1 = Math.abs(gn[0]) < 0.9 ? [1, 0, 0] : [0, 1, 0]
        , dot = e1[0] * gn[0] + e1[1] * gn[1] + e1[2] * gn[2];
      e1 = [
        e1[0] - dot * gn[0],
        e1[1] - dot * gn[1],
        e1[2] - dot * gn[2]
      ];
      var el = Math.hypot(e1[0], e1[1], e1[2]);
      e1 = [e1[0] / el, e1[1] / el, e1[2] / el];
      var e2 = [
        gn[1] * e1[2] - gn[2] * e1[1],
        gn[2] * e1[0] - gn[0] * e1[2],
        gn[0] * e1[1] - gn[1] * e1[0]
      ];

      var centroid = [0, 0, 0];
      pts.forEach(function (p) {
        centroid[0] += p[0]; centroid[1] += p[1]; centroid[2] += p[2];
      });
      centroid = centroid.map(function (c) { return c / pts.length; });

      var projected = pts.map(function (p) {
        var d = [p[0] - centroid[0], p[1] - centroid[1], p[2] - centroid[2]];
        return {
          p: p,
          u: d[0] * e1[0] + d[1] * e1[1] + d[2] * e1[2],
          v: d[0] * e2[0] + d[1] * e2[1] + d[2] * e2[2]
        };
      });
      projected.sort(function (r, s) {
        return Math.atan2(r.v, r.u) - Math.atan2(s.v, s.u);
      });

      var area2 = 0;
      for (var ai = 0; ai < projected.length; ++ai) {
        var q0 = projected[ai]
          , q1 = projected[(ai + 1) % projected.length];
        area2 += q0.u * q1.v - q1.u * q0.v;
      }
      if (Math.abs(area2) <= EPS) continue; // collinear: no area patch

      var ordered = projected.map(function (r) { return r.p; });

      // Verify that the two sides of the surface are genuinely dominated
      // by pa and pb. Probe in barycentric coordinates along the score
      // difference gradient, starting on the polygon centroid; a probe
      // leaving the tetrahedron walks into the adjacent one.
      var d = [
            S[0][pa] - S[0][pb], S[1][pa] - S[1][pb],
            S[2][pa] - S[2][pb], S[3][pa] - S[3][pb]
          ]
        , dMean = (d[0] + d[1] + d[2] + d[3]) / 4
        , g = [d[0] - dMean, d[1] - dMean, d[2] - dMean, d[3] - dMean]
        , gNorm = Math.hypot(g[0], g[1], g[2], g[3]);
      if (gNorm <= EPS) continue;
      var lamC = geo.barycentric(centroid);
      if (!lamC) continue;

      function sideOwner(sign) {
        var epsLam = 1e-3
          , lam = [
              lamC[0] + sign * epsLam * g[0] / gNorm,
              lamC[1] + sign * epsLam * g[1] / gNorm,
              lamC[2] + sign * epsLam * g[2] / gNorm,
              lamC[3] + sign * epsLam * g[3] / gNorm
            ]
          , world = [0, 0, 0];
        // A negative barycentric weight just places the point just outside
        // the tetrahedron; ownerAt walks it through the shared face.
        for (var ww = 0; ww < 3; ++ww) {
          world[ww] = lam[0] * P[0][ww] + lam[1] * P[1][ww]
                    + lam[2] * P[2][ww] + lam[3] * P[3][ww];
        }
        return ownerAt(tetI, world);
      }

      // +g grows s[pa]-s[pb]: the plus side belongs to pa, minus to pb.
      var plusOwner = sideOwner(+1)
        , minusOwner = sideOwner(-1);
      if (plusOwner !== pa || minusOwner !== pb) continue;

      emitFace(ordered, pa, pb, gradient);
    }
  }

  return { vertices: vertices, faces: faces };
};
