/**
 * Material interface surfaces for multi-material score fields.
 *
 * The sampling grid is split into tetrahedra exactly like
 * marchingTetrahedra.js and the per-material score arrays are
 * interpolated linearly inside each tetrahedron.  The material with
 * the highest score owns a point (materials whose scores are
 * identical over a whole region are resolved in favour of the
 * smaller index) and an interface is emitted for a pair of materials
 * only on the part of their equal-score plane where both of them
 * reach the current maximum and both of them own a positive volume
 * on their side of the plane.  No outer shell is generated on the
 * boundary of the sampled region.
 */

var cube_vertices = [
        [0,0,0]
      , [1,0,0]
      , [1,1,0]
      , [0,1,0]
      , [0,0,1]
      , [1,0,1]
      , [1,1,1]
      , [0,1,1] ]
  , tetra_list = [
        [0,2,3,7]
      , [0,6,2,7]
      , [0,4,6,7]
      , [0,6,1,2]
      , [0,1,6,4]
      , [5,6,1,4] ]
  , tetra_edges = [
        [0,1]
      , [0,2]
      , [0,3]
      , [1,2]
      , [1,3]
      , [2,3] ];

function lerp3(a, b, t) {
  return [ a[0] + t * (b[0] - a[0])
         , a[1] + t * (b[1] - a[1])
         , a[2] + t * (b[2] - a[2]) ];
}

function lerpScores(a, b, t, m) {
  var r = new Array(m);
  for(var k=0; k<m; ++k) {
    r[k] = a[k] + t * (b[k] - a[k]);
  }
  return r;
}

//Gradient of the linear function taking values v at the four
//tetrahedron corners p.
function gradient(p, v) {
  var ax = p[1][0]-p[0][0], ay = p[1][1]-p[0][1], az = p[1][2]-p[0][2]
    , bx = p[2][0]-p[0][0], by = p[2][1]-p[0][1], bz = p[2][2]-p[0][2]
    , cx = p[3][0]-p[0][0], cy = p[3][1]-p[0][1], cz = p[3][2]-p[0][2]
    , r1 = v[1]-v[0], r2 = v[2]-v[0], r3 = v[3]-v[0]
    , bcx = by*cz-bz*cy, bcy = bz*cx-bx*cz, bcz = bx*cy-by*cx
    , cax = cy*az-cz*ay, cay = cz*ax-cx*az, caz = cx*ay-cy*ax
    , abx = ay*bz-az*by, aby = az*bx-ax*bz, abz = ax*by-ay*bx
    , det = ax*bcx + ay*bcy + az*bcz;
  return [ (r1*bcx + r2*cax + r3*abx) / det
         , (r1*bcy + r2*cay + r3*aby) / det
         , (r1*bcz + r2*caz + r3*abz) / det ];
}

//Solve a 4x4 linear system A x = b by Gaussian elimination with
//partial pivoting.  Returns null for (numerically) singular systems.
function solve4(A, b) {
  var M = [], scale = 0, i, j;
  for(i=0; i<4; ++i) {
    M.push([A[i][0], A[i][1], A[i][2], A[i][3], b[i]]);
    for(j=0; j<4; ++j) {
      scale = Math.max(scale, Math.abs(A[i][j]));
    }
  }
  if(scale === 0) {
    return null;
  }
  var eps = 1e-12 * scale;
  for(var col=0; col<4; ++col) {
    var piv = col;
    for(var r=col+1; r<4; ++r) {
      if(Math.abs(M[r][col]) > Math.abs(M[piv][col])) {
        piv = r;
      }
    }
    if(Math.abs(M[piv][col]) <= eps) {
      return null;
    }
    var tmp = M[col]; M[col] = M[piv]; M[piv] = tmp;
    for(var row=col+1; row<4; ++row) {
      var f = M[row][col] / M[col][col];
      for(var c=col; c<5; ++c) {
        M[row][c] -= f * M[col][c];
      }
    }
  }
  var x = [0,0,0,0];
  for(var r2=3; r2>=0; --r2) {
    var s = M[r2][4];
    for(var c2=r2+1; c2<4; ++c2) {
      s -= M[r2][c2] * x[c2];
    }
    x[r2] = s / M[r2][r2];
  }
  return x;
}

//Largest t for which some point q of the tetrahedron satisfies
//s_u(q) - s_c(q) >= t for every material c that is not identically
//equal to u on the tetrahedron.  q is parameterized as
//P0 + u(P1-P0) + v(P2-P0) + w(P3-P0), so the feasible set is a small
//polytope in (u,v,w,t) and the optimum is attained at a vertex.
function maxOwnershipMargin(s, u, skip, m) {
  var A = [[-1,0,0,0],[0,-1,0,0],[0,0,-1,0],[1,1,1,0]]
    , B = [0,0,0,1]
    , competitors = 0;
  for(var c=0; c<m; ++c) {
    if(c === u || skip[c]) {
      continue;
    }
    var h0 = s[0][u] - s[0][c];
    A.push([ -(s[1][u]-s[1][c]-h0)
           , -(s[2][u]-s[2][c]-h0)
           , -(s[3][u]-s[3][c]-h0)
           , 1 ]);
    B.push(h0);
    ++competitors;
  }
  if(competitors === 0) {
    return Infinity;
  }
  var n = B.length
    , bMax = 1;
  for(var k=0; k<n; ++k) {
    bMax = Math.max(bMax, Math.abs(B[k]));
  }
  var feasTol = 1e-9 * bMax
    , best = -Infinity;
  for(var i0=0; i0<n-3; ++i0)
  for(var i1=i0+1; i1<n-2; ++i1)
  for(var i2=i1+1; i2<n-1; ++i2)
  for(var i3=i2+1; i3<n; ++i3) {
    var x = solve4([A[i0],A[i1],A[i2],A[i3]], [B[i0],B[i1],B[i2],B[i3]]);
    if(!x) {
      continue;
    }
    var ok = true;
    for(var k2=0; k2<n; ++k2) {
      if(A[k2][0]*x[0] + A[k2][1]*x[1] + A[k2][2]*x[2] + A[k2][3]*x[3] > B[k2] + feasTol) {
        ok = false;
        break;
      }
    }
    if(ok && x[3] > best) {
      best = x[3];
    }
  }
  return best;
}

function pushPoint(pts, pos, s) {
  for(var k=0; k<pts.length; ++k) {
    var q = pts[k].p;
    if(q[0]===pos[0] && q[1]===pos[1] && q[2]===pos[2]) {
      return;
    }
  }
  pts.push({ p: pos, s: s });
}

//Order the (convex) polygon of plane intersection points around its
//centroid, using a frame orthogonal to the plane normal g.
function orderPolygon(pts, g) {
  var gl = Math.sqrt(g[0]*g[0] + g[1]*g[1] + g[2]*g[2])
    , ax = g[0]/gl, ay = g[1]/gl, az = g[2]/gl
    , cx = 0, cy = 0, cz = 0, k;
  for(k=0; k<pts.length; ++k) {
    cx += pts[k].p[0];
    cy += pts[k].p[1];
    cz += pts[k].p[2];
  }
  cx /= pts.length;
  cy /= pts.length;
  cz /= pts.length;
  var rx = 1, ry = 0, rz = 0;
  if(Math.abs(ax) > 0.9) {
    rx = 0;
    ry = 1;
  }
  var ux = ay*rz - az*ry
    , uy = az*rx - ax*rz
    , uz = ax*ry - ay*rx
    , ul = Math.sqrt(ux*ux + uy*uy + uz*uz);
  ux /= ul;
  uy /= ul;
  uz /= ul;
  var vx = ay*uz - az*uy
    , vy = az*ux - ax*uz
    , vz = ax*uy - ay*ux;
  return pts.slice().sort(function(pa, pb) {
    var dax = pa.p[0]-cx, day = pa.p[1]-cy, daz = pa.p[2]-cz
      , dbx = pb.p[0]-cx, dby = pb.p[1]-cy, dbz = pb.p[2]-cz;
    return Math.atan2(dax*vx + day*vy + daz*vz, dax*ux + day*uy + daz*uz)
         - Math.atan2(dbx*vx + dby*vy + dbz*vz, dbx*ux + dby*uy + dbz*uz);
  });
}

exports.materialInterfaces = function(dims, scores, bounds) {

  if(!bounds) {
    bounds = [[0,0,0], dims];
  }

  var scale  = [0,0,0]
    , shift  = [0,0,0]
    , extent = 1;
  for(var i=0; i<3; ++i) {
    scale[i] = (bounds[1][i] - bounds[0][i]) / dims[i];
    shift[i] = bounds[0][i];
    extent = Math.max(extent, Math.abs(bounds[1][i] - bounds[0][i]));
  }

  var vertices = []
    , faces = []
    , weldTol = 1e-9 * extent
    , areaTol = 1e-12 * extent * extent
    , buckets = new Map()
    , weldPos = []
    , weldOut = []
    , groups = new Map();

  //Weld coincident intersection points so that adjacent tetrahedra
  //and voxels reference the same vertex index.
  function weldId(pos) {
    var bx = Math.floor(pos[0] / weldTol)
      , by = Math.floor(pos[1] / weldTol)
      , bz = Math.floor(pos[2] / weldTol);
    for(var dx=-1; dx<=1; ++dx)
    for(var dy=-1; dy<=1; ++dy)
    for(var dz=-1; dz<=1; ++dz) {
      var bucket = buckets.get((bx+dx)+","+(by+dy)+","+(bz+dz));
      if(!bucket) {
        continue;
      }
      for(var k=0; k<bucket.length; ++k) {
        var q = weldPos[bucket[k]]
          , ddx = q[0]-pos[0]
          , ddy = q[1]-pos[1]
          , ddz = q[2]-pos[2];
        if(ddx*ddx + ddy*ddy + ddz*ddz <= weldTol*weldTol) {
          return bucket[k];
        }
      }
    }
    var id = weldPos.length;
    weldPos.push([pos[0], pos[1], pos[2]]);
    var key = bx+","+by+","+bz;
    if(!buckets.has(key)) {
      buckets.set(key, []);
    }
    buckets.get(key).push(id);
    return id;
  }

  function emitVertex(id) {
    if(weldOut[id] === undefined) {
      weldOut[id] = vertices.length;
      vertices.push(weldPos[id]);
    }
    return weldOut[id];
  }

  function processTet(cp, cs, T, m) {
    var p = [cp[T[0]], cp[T[1]], cp[T[2]], cp[T[3]]]
      , s = [cs[T[0]], cs[T[1]], cs[T[2]], cs[T[3]]]
      , scoreScale = 1
      , i, c;
    for(i=0; i<4; ++i)
    for(c=0; c<m; ++c) {
      scoreScale = Math.max(scoreScale, Math.abs(s[i][c]));
    }
    var ownTol = 1e-9 * scoreScale
      , clipTol = 1e-10 * scoreScale
      , ownCache = new Array(m);

    function identical(u, v) {
      for(var k=0; k<4; ++k) {
        if(s[k][u] !== s[k][v]) {
          return false;
        }
      }
      return true;
    }

    //Does material u own a positive volume of this tetrahedron?  A
    //material that only ties the maximum on a lower dimensional set
    //owns nothing; ties filling the whole tetrahedron go to the
    //smaller material index.
    function owns(u) {
      if(ownCache[u] !== undefined) {
        return ownCache[u];
      }
      var skip = new Array(m).fill(false)
        , result = true;
      for(var c=0; c<m; ++c) {
        if(c === u || !identical(c, u)) {
          continue;
        }
        if(c < u) {
          result = false;
          break;
        }
        skip[c] = true;
      }
      if(result) {
        var best = -Infinity;
        for(var k=0; k<4; ++k) {
          var worst = Infinity;
          for(var c2=0; c2<m; ++c2) {
            if(c2 === u || skip[c2]) {
              continue;
            }
            worst = Math.min(worst, s[k][u] - s[k][c2]);
          }
          best = Math.max(best, worst);
        }
        result = best > ownTol || maxOwnershipMargin(s, u, skip, m) > ownTol;
      }
      ownCache[u] = result;
      return result;
    }

    for(var a=0; a<m-1; ++a)
    for(var b=a+1; b<m; ++b) {
      var fv = [ s[0][a]-s[0][b], s[1][a]-s[1][b]
               , s[2][a]-s[2][b], s[3][a]-s[3][b] ];
      if(fv[0]===0 && fv[1]===0 && fv[2]===0 && fv[3]===0) {
        continue;
      }

      //Intersect the plane s_a == s_b with the tetrahedron.
      var pts = [];
      for(var e=0; e<6; ++e) {
        var i0 = tetra_edges[e][0]
          , i1 = tetra_edges[e][1]
          , f0 = fv[i0]
          , f1 = fv[i1];
        if(f0 === 0 && f1 === 0) {
          pushPoint(pts, p[i0], s[i0]);
          pushPoint(pts, p[i1], s[i1]);
        } else if(f0*f1 <= 0) {
          var t = f0 / (f0 - f1);
          pushPoint(pts, lerp3(p[i0], p[i1], t), lerpScores(s[i0], s[i1], t, m));
        }
      }
      if(pts.length < 3) {
        continue;
      }
      var g = gradient(p, fv);
      pts = orderPolygon(pts, g);

      //Keep only the part where both materials reach the current max.
      for(var c3=0; c3<m && pts.length >= 3; ++c3) {
        if(c3 === a || c3 === b) {
          continue;
        }
        var vals = new Array(pts.length)
          , clipped = false;
        for(var k=0; k<pts.length; ++k) {
          var v = 0.5*(pts[k].s[a] + pts[k].s[b]) - pts[k].s[c3];
          vals[k] = Math.abs(v) <= clipTol ? 0 : v;
          if(vals[k] < 0) {
            clipped = true;
          }
        }
        if(!clipped) {
          continue;
        }
        var out = [];
        for(var k2=0; k2<pts.length; ++k2) {
          var k3 = (k2+1) % pts.length;
          if(vals[k2] >= 0) {
            out.push(pts[k2]);
          }
          if((vals[k2] >= 0) !== (vals[k3] >= 0)) {
            var t2 = vals[k2] / (vals[k2] - vals[k3]);
            out.push({ p: lerp3(pts[k2].p, pts[k3].p, t2)
                     , s: lerpScores(pts[k2].s, pts[k3].s, t2, m) });
          }
        }
        pts = [];
        for(var k4=0; k4<out.length; ++k4) {
          pushPoint(pts, out[k4].p, out[k4].s);
        }
      }
      if(pts.length < 3) {
        continue;
      }

      //Measure the polygon; zero-area slivers are dropped.
      var maxTri = 0;
      for(var k5=1; k5+1<pts.length; ++k5) {
        var ux = pts[k5].p[0]-pts[0].p[0]
          , uy = pts[k5].p[1]-pts[0].p[1]
          , uz = pts[k5].p[2]-pts[0].p[2]
          , vx = pts[k5+1].p[0]-pts[0].p[0]
          , vy = pts[k5+1].p[1]-pts[0].p[1]
          , vz = pts[k5+1].p[2]-pts[0].p[2]
          , nx = uy*vz - uz*vy
          , ny = uz*vx - ux*vz
          , nz = ux*vy - uy*vx;
        maxTri = Math.max(maxTri, nx*nx + ny*ny + nz*nz);
      }
      if(!(maxTri > areaTol*areaTol)) {
        continue;
      }

      //Group coincident polygons (an interface piece lying on a
      //shared tetrahedron face is generated once per side).  The
      //piece is emitted iff each material owns volume on its side in
      //at least one of the contributing tetrahedra.
      var wids = new Array(pts.length);
      for(var k6=0; k6<pts.length; ++k6) {
        wids[k6] = weldId(pts[k6].p);
      }
      var key = a+","+b+"|"+wids.slice().sort(function(x,y){ return x-y; }).join(",");
      var grp = groups.get(key);
      if(!grp) {
        grp = { a: a, b: b, pts: pts, wids: wids, g: g, okA: false, okB: false };
        groups.set(key, grp);
      }
      if(owns(a)) {
        grp.okA = true;
      }
      if(owns(b)) {
        grp.okB = true;
      }
    }
  }

  var cornerPos = new Array(8)
    , cornerScore = new Array(8)
    , m = -1
    , x = [0,0,0];

  for(x[2]=0; x[2]<dims[2]-1; ++x[2])
  for(x[1]=0; x[1]<dims[1]-1; ++x[1])
  for(x[0]=0; x[0]<dims[0]-1; ++x[0]) {
    for(var i=0; i<8; ++i) {
      var cv = cube_vertices[i]
        , wx = scale[0]*(x[0]+cv[0]) + shift[0]
        , wy = scale[1]*(x[1]+cv[1]) + shift[1]
        , wz = scale[2]*(x[2]+cv[2]) + shift[2];
      cornerPos[i] = [wx, wy, wz];
      cornerScore[i] = scores(wx, wy, wz);
    }
    if(m < 0) {
      m = cornerScore[0].length;
      if(m < 2) {
        return { vertices: vertices, faces: faces };
      }
    }
    for(var t=0; t<tetra_list.length; ++t) {
      processTet(cornerPos, cornerScore, tetra_list[t], m);
    }
  }

  //Emit grouped interface pieces.  Triangles are oriented so that
  //their normal points from the lower-indexed material region into
  //the higher-indexed one.
  groups.forEach(function(grp) {
    if(!grp.okA || !grp.okB) {
      return;
    }
    var pts = grp.pts
      , wids = grp.wids
      , g = grp.g;
    for(var k=1; k+1<pts.length; ++k) {
      var ux = pts[k].p[0]-pts[0].p[0]
        , uy = pts[k].p[1]-pts[0].p[1]
        , uz = pts[k].p[2]-pts[0].p[2]
        , vx = pts[k+1].p[0]-pts[0].p[0]
        , vy = pts[k+1].p[1]-pts[0].p[1]
        , vz = pts[k+1].p[2]-pts[0].p[2]
        , nx = uy*vz - uz*vy
        , ny = uz*vx - ux*vz
        , nz = ux*vy - uy*vx
        , area2 = nx*nx + ny*ny + nz*nz;
      if(!(area2 > areaTol*areaTol)) {
        continue;
      }
      var i0, i1, i2;
      if(nx*g[0] + ny*g[1] + nz*g[2] < 0) {
        i0 = emitVertex(wids[0]);
        i1 = emitVertex(wids[k]);
        i2 = emitVertex(wids[k+1]);
      } else {
        i0 = emitVertex(wids[0]);
        i1 = emitVertex(wids[k+1]);
        i2 = emitVertex(wids[k]);
      }
      faces.push({ indices: [i0, i1, i2], materials: [grp.a, grp.b] });
    }
  });

  return { vertices: vertices, faces: faces };
};
