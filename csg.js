// Constructive Solid Geometry (CSG) is a modeling technique that uses Boolean
// operations like union and intersection to combine 3D solids. This library
// implements CSG operations on meshes elegantly and concisely using BSP trees,
// and is meant to serve as an easily understandable implementation of the
// algorithm. All edge cases involving overlapping coplanar polygons in both
// solids are correctly handled.
// 
// Example usage:
// 
//     var cube = CSG.cube();
//     var sphere = CSG.sphere({ radius: 1.3 });
//     var polygons = cube.subtract(sphere).toPolygons();
// 
// ## Implementation Details
// 
// All CSG operations are implemented in terms of two functions, `clipTo()` and
// `invert()`, which remove parts of a BSP tree inside another BSP tree and swap
// solid and empty space, respectively. To find the union of `a` and `b`, we
// want to remove everything in `a` inside `b` and everything in `b` inside `a`,
// then combine polygons from `a` and `b` into one solid:
// 
//     a.clipTo(b);
//     b.clipTo(a);
//     a.build(b.allPolygons());
// 
// The only tricky part is handling overlapping coplanar polygons in both trees.
// The code above keeps both copies, but we need to keep them in one tree and
// remove them in the other tree. To remove them from `b` we can clip the
// inverse of `b` against `a`. The code for union now looks like this:
// 
//     a.clipTo(b);
//     b.clipTo(a);
//     b.invert();
//     b.clipTo(a);
//     b.invert();
//     a.build(b.allPolygons());
// 
// Subtraction and intersection naturally follow from set operations. If
// union is `A | B`, subtraction is `A - B = ~(~A | B)` and intersection is
// `A & B = ~(~A | ~B)` where `~` is the complement operator.
// 
// ## License
// 
// Copyright (c) 2011 Evan Wallace (http://madebyevan.com/), under the MIT license.

// # class CSG

// Holds a binary space partition tree representing a 3D solid. Two solids can
// be combined using the `union()`, `subtract()`, and `intersect()` methods.

CSG = function() {
  this.polygons = [];
};

// Construct a CSG solid from a list of `CSG.Polygon` instances.
CSG.fromPolygons = function(polygons) {
  var csg = new CSG();
  csg.polygons = polygons;
  return csg;
};

CSG.prototype = {
  clone: function() {
    var csg = new CSG();
    csg.polygons = this.polygons.map(function(p) { return p.clone(); });
    return csg;
  },

  toPolygons: function() {
    return this.polygons;
  },

  // Return a new CSG solid representing space in either this solid or in the
  // solid `csg`. Neither this solid nor the solid `csg` are modified.
  // 
  //     A.union(B)
  // 
  //     +-------+            +-------+
  //     |       |            |       |
  //     |   A   |            |       |
  //     |    +--+----+   =   |       +----+
  //     +----+--+    |       +----+       |
  //          |   B   |            |       |
  //          |       |            |       |
  //          +-------+            +-------+
  // 
  union: function(csg) {
    var a = new CSG.Node(this.clone().polygons);
    var b = new CSG.Node(csg.clone().polygons);
    a.clipTo(b);
    b.clipTo(a);
    b.invert();
    b.clipTo(a);
    b.invert();
    a.build(b.allPolygons());
    return CSG.fromPolygons(a.allPolygons());
  },

  // Return a new CSG solid representing space in this solid but not in the
  // solid `csg`. Neither this solid nor the solid `csg` are modified.
  // 
  //     A.subtract(B)
  // 
  //     +-------+            +-------+
  //     |       |            |       |
  //     |   A   |            |       |
  //     |    +--+----+   =   |    +--+
  //     +----+--+    |       +----+
  //          |   B   |
  //          |       |
  //          +-------+
  // 
  subtract: function(csg) {
    var a = new CSG.Node(this.clone().polygons);
    var b = new CSG.Node(csg.clone().polygons);
    a.invert();
    a.clipTo(b);
    b.clipTo(a);
    b.invert();
    b.clipTo(a);
    b.invert();
    a.build(b.allPolygons());
    a.invert();
    return CSG.fromPolygons(a.allPolygons());
  },

  // Return a new CSG solid representing space both this solid and in the
  // solid `csg`. Neither this solid nor the solid `csg` are modified.
  // 
  //     A.intersect(B)
  // 
  //     +-------+
  //     |       |
  //     |   A   |
  //     |    +--+----+   =   +--+
  //     +----+--+    |       +--+
  //          |   B   |
  //          |       |
  //          +-------+
  // 
  intersect: function(csg) {
    var a = new CSG.Node(this.clone().polygons);
    var b = new CSG.Node(csg.clone().polygons);
    a.invert();
    b.clipTo(a);
    b.invert();
    a.clipTo(b);
    b.clipTo(a);
    a.build(b.allPolygons());
    a.invert();
    return CSG.fromPolygons(a.allPolygons());
  },

  // Return a new CSG solid with solid and empty space switched. This solid is
  // not modified.
  inverse: function() {
    var csg = this.clone();
    csg.polygons.map(function(p) { p.flip(); });
    return csg;
  }
};

// Construct an axis-aligned solid cuboid. Optional parameters are `center` and
// `radius`, which default to `[0, 0, 0]` and `[1, 1, 1]`. The radius can be
// specified using a single number or a list of three numbers, one for each axis.
// 
// Example code:
// 
//     var cube = CSG.cube({
//       center: [0, 0, 0],
//       radius: 1
//     });
CSG.cube = function(options) {
  options = options || {};
  var c = new CSG.Vector(options.center || [0, 0, 0]);
  var r = !options.radius ? [1, 1, 1] : options.radius.length ?
           options.radius : [options.radius, options.radius, options.radius];
  return CSG.fromPolygons([
    [[0, 4, 6, 2], [-1, 0, 0]],
    [[1, 3, 7, 5], [+1, 0, 0]],
    [[0, 1, 5, 4], [0, -1, 0]],
    [[2, 6, 7, 3], [0, +1, 0]],
    [[0, 2, 3, 1], [0, 0, -1]],
    [[4, 5, 7, 6], [0, 0, +1]]
  ].map(function(info) {
    return new CSG.Polygon(info[0].map(function(i) {
      var pos = new CSG.Vector(
        c.x + r[0] * (2 * !!(i & 1) - 1),
        c.y + r[1] * (2 * !!(i & 2) - 1),
        c.z + r[2] * (2 * !!(i & 4) - 1)
      );
      return new CSG.Vertex(pos, new CSG.Vector(info[1]));
    }));
  }));
};

// Construct a solid sphere. Optional parameters are `center`, `radius`,
// `slices`, and `stacks`, which default to `[0, 0, 0]`, `1`, `16`, and `8`.
// The `slices` and `stacks` parameters control the tessellation along the
// longitude and latitude directions.
// 
// Example usage:
// 
//     var sphere = CSG.sphere({
//       center: [0, 0, 0],
//       radius: 1,
//       slices: 16,
//       stacks: 8
//     });
CSG.sphere = function(options) {
  options = options || {};
  var c = new CSG.Vector(options.center || [0, 0, 0]);
  var r = options.radius || 1;
  var slices = options.slices || 16;
  var stacks = options.stacks || 8;
  var polygons = [], vertices;
  function vertex(theta, phi) {
    theta *= Math.PI * 2;
    phi *= Math.PI;
    var dir = new CSG.Vector(
      Math.cos(theta) * Math.sin(phi),
      Math.cos(phi),
      Math.sin(theta) * Math.sin(phi)
    );
    vertices.push(new CSG.Vertex(c.plus(dir.times(r)), dir));
  }
  for (var i = 0; i < slices; i++) {
    for (var j = 0; j < stacks; j++) {
      vertices = [];
      vertex(i / slices, j / stacks);
      if (j > 0) vertex((i + 1) / slices, j / stacks);
      if (j < stacks - 1) vertex((i + 1) / slices, (j + 1) / stacks);
      vertex(i / slices, (j + 1) / stacks);
      polygons.push(new CSG.Polygon(vertices));
    }
  }
  return CSG.fromPolygons(polygons);
};

// Construct a solid cylinder. Optional parameters are `start`, `end`,
// `radius`, and `slices`, which default to `[0, -1, 0]`, `[0, 1, 0]`, `1`, and
// `16`. The `slices` parameter controls the tessellation.
// 
// Example usage:
// 
//     var cylinder = CSG.cylinder({
//       start: [0, -1, 0],
//       end: [0, 1, 0],
//       radius: 1,
//       slices: 16
//     });
CSG.cylinder = function(options) {
  options = options || {};
  var s = new CSG.Vector(options.start || [0, -1, 0]);
  var e = new CSG.Vector(options.end || [0, 1, 0]);
  var ray = e.minus(s);
  var r = options.radius || 1;
  var slices = options.slices || 16;
  var axisZ = ray.unit(), isY = (Math.abs(axisZ.y) > 0.5);
  var axisX = new CSG.Vector(isY, !isY, 0).cross(axisZ).unit();
  var axisY = axisX.cross(axisZ).unit();
  var start = new CSG.Vertex(s, axisZ.negated());
  var end = new CSG.Vertex(e, axisZ.unit());
  var polygons = [];
  function point(stack, slice, normalBlend) {
    var angle = slice * Math.PI * 2;
    var out = axisX.times(Math.cos(angle)).plus(axisY.times(Math.sin(angle)));
    var pos = s.plus(ray.times(stack)).plus(out.times(r));
    var normal = out.times(1 - Math.abs(normalBlend)).plus(axisZ.times(normalBlend));
    return new CSG.Vertex(pos, normal);
  }
  for (var i = 0; i < slices; i++) {
    var t0 = i / slices, t1 = (i + 1) / slices;
    polygons.push(new CSG.Polygon([start, point(0, t0, -1), point(0, t1, -1)]));
    polygons.push(new CSG.Polygon([point(0, t1, 0), point(0, t0, 0), point(1, t0, 0), point(1, t1, 0)]));
    polygons.push(new CSG.Polygon([end, point(1, t1, 1), point(1, t0, 1)]));
  }
  return CSG.fromPolygons(polygons);
};

// # class Vector

// Represents a 3D vector.
// 
// Example usage:
// 
//     new CSG.Vector(1, 2, 3);
//     new CSG.Vector([1, 2, 3]);
//     new CSG.Vector({ x: 1, y: 2, z: 3 });

CSG.Vector = function(x, y, z) {
  if (arguments.length == 3) {
    this.x = x;
    this.y = y;
    this.z = z;
  } else if ('x' in x) {
    this.x = x.x;
    this.y = x.y;
    this.z = x.z;
  } else {
    this.x = x[0];
    this.y = x[1];
    this.z = x[2];
  }
};

CSG.Vector.prototype = {
  clone: function() {
    return new CSG.Vector(this.x, this.y, this.z);
  },

  negated: function() {
    return new CSG.Vector(-this.x, -this.y, -this.z);
  },

  plus: function(a) {
    return new CSG.Vector(this.x + a.x, this.y + a.y, this.z + a.z);
  },

  minus: function(a) {
    return new CSG.Vector(this.x - a.x, this.y - a.y, this.z - a.z);
  },

  times: function(a) {
    return new CSG.Vector(this.x * a, this.y * a, this.z * a);
  },

  dividedBy: function(a) {
    return new CSG.Vector(this.x / a, this.y / a, this.z / a);
  },

  dot: function(a) {
    return this.x * a.x + this.y * a.y + this.z * a.z;
  },

  lerp: function(a, t) {
    return this.plus(a.minus(this).times(t));
  },

  length: function() {
    return Math.sqrt(this.dot(this));
  },

  unit: function() {
    return this.dividedBy(this.length());
  },

  cross: function(a) {
    return new CSG.Vector(
      this.y * a.z - this.z * a.y,
      this.z * a.x - this.x * a.z,
      this.x * a.y - this.y * a.x
    );
  }
};

// # class Vertex

// Represents a vertex of a polygon. Use your own vertex class instead of this
// one to provide additional features like texture coordinates and vertex
// colors. Custom vertex classes need to provide a `pos` property and `clone()`,
// `flip()`, and `interpolate()` methods that behave analogous to the ones
// defined by `CSG.Vertex`. This class provides `normal` so convenience
// functions like `CSG.sphere()` can return a smooth vertex normal, but `normal`
// is not used anywhere else.

CSG.Vertex = function(pos, normal) {
  this.pos = new CSG.Vector(pos);
  this.normal = new CSG.Vector(normal);
};

CSG.Vertex.prototype = {
  clone: function() {
    return new CSG.Vertex(this.pos.clone(), this.normal.clone());
  },

  // Invert all orientation-specific data (e.g. vertex normal). Called when the
  // orientation of a polygon is flipped.
  flip: function() {
    this.normal = this.normal.negated();
  },

  // Create a new vertex between this vertex and `other` by linearly
  // interpolating all properties using a parameter of `t`. Subclasses should
  // override this to interpolate additional properties.
  interpolate: function(other, t) {
    return new CSG.Vertex(
      this.pos.lerp(other.pos, t),
      this.normal.lerp(other.normal, t)
    );
  }
};

// # class Plane

// Represents a plane in 3D space.

CSG.Plane = function(normal, w) {
  this.normal = normal;
  this.w = w;
};

// `CSG.Plane.EPSILON` is the tolerance used by `splitPolygon()` to decide if a
// point is on the plane.
CSG.Plane.EPSILON = 1e-5;

CSG.Plane.fromPoints = function(a, b, c) {
  var n = b.minus(a).cross(c.minus(a)).unit();
  return new CSG.Plane(n, n.dot(a));
};

CSG.Plane.prototype = {
  clone: function() {
    return new CSG.Plane(this.normal.clone(), this.w);
  },

  flip: function() {
    this.normal = this.normal.negated();
    this.w = -this.w;
  },

  // Split `polygon` by this plane if needed, then put the polygon or polygon
  // fragments in the appropriate lists. Coplanar polygons go into either
  // `coplanarFront` or `coplanarBack` depending on their orientation with
  // respect to this plane. Polygons in front or in back of this plane go into
  // either `front` or `back`.
  splitPolygon: function(polygon, coplanarFront, coplanarBack, front, back) {
    var COPLANAR = 0;
    var FRONT = 1;
    var BACK = 2;
    var SPANNING = 3;

    // Classify each point as well as the entire polygon into one of the above
    // four classes.
    var polygonType = 0;
    var types = [];
    for (var i = 0; i < polygon.vertices.length; i++) {
      var t = this.normal.dot(polygon.vertices[i].pos) - this.w;
      var type = (t < -CSG.Plane.EPSILON) ? BACK : (t > CSG.Plane.EPSILON) ? FRONT : COPLANAR;
      polygonType |= type;
      types.push(type);
    }

    // Put the polygon in the correct list, splitting it when necessary.
    switch (polygonType) {
      case COPLANAR:
        (this.normal.dot(polygon.plane.normal) > 0 ? coplanarFront : coplanarBack).push(polygon);
        break;
      case FRONT:
        front.push(polygon);
        break;
      case BACK:
        back.push(polygon);
        break;
      case SPANNING:
        var f = [], b = [];
        for (var i = 0; i < polygon.vertices.length; i++) {
          var j = (i + 1) % polygon.vertices.length;
          var ti = types[i], tj = types[j];
          var vi = polygon.vertices[i], vj = polygon.vertices[j];
          if (ti != BACK) f.push(vi);
          if (ti != FRONT) b.push(ti != BACK ? vi.clone() : vi);
          if ((ti | tj) == SPANNING) {
            var t = (this.w - this.normal.dot(vi.pos)) / this.normal.dot(vj.pos.minus(vi.pos));
            var v = vi.interpolate(vj, t);
            f.push(v);
            b.push(v.clone());
          }
        }
        if (f.length >= 3) front.push(new CSG.Polygon(f, polygon.shared));
        if (b.length >= 3) back.push(new CSG.Polygon(b, polygon.shared));
        break;
    }
  }
};

// # class Polygon

// Represents a convex polygon. The vertices used to initialize a polygon must
// be coplanar and form a convex loop. They do not have to be `CSG.Vertex`
// instances but they must behave similarly (duck typing can be used for
// customization).
// 
// Each convex polygon has a `shared` property, which is shared between all
// polygons that are clones of each other or were split from the same polygon.
// This can be used to define per-polygon properties (such as surface color).

CSG.Polygon = function(vertices, shared) {
  this.vertices = vertices;
  this.shared = shared;
  this.plane = CSG.Plane.fromPoints(vertices[0].pos, vertices[1].pos, vertices[2].pos);
};

CSG.Polygon.prototype = {
  clone: function() {
    var vertices = this.vertices.map(function(v) { return v.clone(); });
    return new CSG.Polygon(vertices, this.shared);
  },

  flip: function() {
    this.vertices.reverse().map(function(v) { v.flip(); });
    this.plane.flip();
  }
};

// # class Node

// Holds a node in a BSP tree. A BSP tree is built from a collection of polygons
// by picking a polygon to split along. That polygon (and all other coplanar
// polygons) are added directly to that node and the other polygons are added to
// the front and/or back subtrees. This is not a leafy BSP tree since there is
// no distinction between internal and leaf nodes.

CSG.Node = function(polygons) {
  this.plane = null;
  this.front = null;
  this.back = null;
  this.polygons = [];
  if (polygons) this.build(polygons);
};

CSG.Node.prototype = {
  clone: function() {
    var node = new CSG.Node();
    node.plane = this.plane && this.plane.clone();
    node.front = this.front && this.front.clone();
    node.back = this.back && this.back.clone();
    node.polygons = this.polygons.map(function(p) { return p.clone(); });
    return node;
  },

  // Convert solid space to empty space and empty space to solid space.
  invert: function() {
    for (var i = 0; i < this.polygons.length; i++) {
      this.polygons[i].flip();
    }
    this.plane.flip();
    if (this.front) this.front.invert();
    if (this.back) this.back.invert();
    var temp = this.front;
    this.front = this.back;
    this.back = temp;
  },

  // Recursively remove all polygons in `polygons` that are inside this BSP
  // tree.
  clipPolygons: function(polygons) {
    if (!this.plane) return polygons.slice();
    var front = [], back = [];
    for (var i = 0; i < polygons.length; i++) {
      this.plane.splitPolygon(polygons[i], front, back, front, back);
    }
    if (this.front) front = this.front.clipPolygons(front);
    if (this.back) back = this.back.clipPolygons(back);
    else back = [];
    return front.concat(back);
  },

  // Remove all polygons in this BSP tree that are inside the other BSP tree
  // `bsp`.
  clipTo: function(bsp) {
    this.polygons = bsp.clipPolygons(this.polygons);
    if (this.front) this.front.clipTo(bsp);
    if (this.back) this.back.clipTo(bsp);
  },

  // Return a list of all polygons in this BSP tree.
  allPolygons: function() {
    var polygons = this.polygons.slice();
    if (this.front) polygons = polygons.concat(this.front.allPolygons());
    if (this.back) polygons = polygons.concat(this.back.allPolygons());
    return polygons;
  },

  // Build a BSP tree out of `polygons`. When called on an existing tree, the
  // new polygons are filtered down to the bottom of the tree and become new
  // nodes there. Each set of polygons is partitioned using the first polygon
  // (no heuristic is used to pick a good split).
  build: function(polygons) {
    if (!polygons.length) return;
    if (!this.plane) this.plane = polygons[0].plane.clone();
    var front = [], back = [];
    for (var i = 0; i < polygons.length; i++) {
      this.plane.splitPolygon(polygons[i], this.polygons, this.polygons, front, back);
    }
    if (front.length) {
      if (!this.front) this.front = new CSG.Node();
      this.front.build(front);
    }
    if (back.length) {
      if (!this.back) this.back = new CSG.Node();
      this.back.build(back);
    }
  }
};

// # class AreaProfile

// A reusable cross-section profile of a closed, oriented polygon mesh.
// `segments` is a sorted list of `{from, to, coefficients: [c0, c1, c2]}` where
// the cross-section area for `from <= h <= to` is
// `c0 + c1 * (h - from) + c2 * (h - from)^2`.  The coefficients are built once
// from the existing polygons, so repeated `area()` / `volume()` queries never
// touch the mesh or run a boolean operation again.
//
// Heights are the projection of a point onto the (unit) profile normal.
// `area(height, side)` picks the polynomial on the requested side of a vertex
// height: `"above"` (the default) chooses the segment starting at that height,
// `"below"` the one ending there.  Outside the mesh's projected range the area
// is zero.  `volume(lo, hi)` integrates the same coefficients.

CSG.AreaProfile = function(normal, segments) {
  this.normal = normal;
  this.segments = segments;
};

// Tolerance, relative to coordinate scale, used to treat an edge as parallel
// to the slicing planes.
CSG.AreaProfile.EPSILON = 1e-9;

CSG.AreaProfile.prototype.area = function(height, side) {
  side = side === undefined ? 'above' : side;
  if (side !== 'above' && side !== 'below') {
    throw new Error('CSG.AreaProfile.area: side must be "above" or "below"');
  }
  if (typeof height !== 'number' || !isFinite(height)) return 0;
  for (var i = 0; i < this.segments.length; i++) {
    var s = this.segments[i];
    // "above" includes its start height and excludes its end height so that a
    // vertex height resolves to the limit from the chosen side.
    var hit = side === 'above' ?
      (s.from <= height && height < s.to) :
      (s.from < height && height <= s.to);
    if (hit) {
      var t = height - s.from;
      var c = s.coefficients;
      return c[0] + c[1] * t + c[2] * t * t;
    }
  }
  return 0;
};

CSG.AreaProfile.prototype.volume = function(lo, hi) {
  if (typeof lo !== 'number' || typeof hi !== 'number' ||
      !isFinite(lo) || !isFinite(hi)) {
    return 0;
  }
  var sign = 1;
  if (lo > hi) {
    var swap = lo;
    lo = hi;
    hi = swap;
    sign = -1;
  }
  var total = 0;
  for (var i = 0; i < this.segments.length; i++) {
    var s = this.segments[i];
    var a = s.from > lo ? s.from : lo;
    var b = s.to < hi ? s.to : hi;
    if (b <= a) continue;
    var t0 = a - s.from;
    var t1 = b - s.from;
    var c = s.coefficients;
    total += c[0] * (t1 - t0) +
             c[1] * (t1 * t1 - t0 * t0) / 2 +
             c[2] * (t1 * t1 * t1 - t0 * t0 * t0) / 3;
  }
  return sign * total;
};

// Build the area profile data from the closed oriented polygons. For every
// slice height the cross-section is the (signed) boundary obtained by cutting
// each face with the horizontal plane; its area is the shoelace sum of those
// oriented cut segments. Within a range between two consecutive vertex heights
// the cut segments move linearly with the height, so the area is a quadratic
// in that height. Holes contribute negatively and disjoint solids add up
// because the shoelace sum is signed and additive.
CSG.buildAreaProfile = function(polygons, normal) {
  var nx = normal.x, ny = normal.y, nz = normal.z;

  // Coordinate scale and the geometric tolerance used by the library to treat
  // points as coincident / a face as parallel to the slicing planes.
  var scale = 1;
  var i, j, k, v, poly, verts, pos;
  for (i = 0; i < polygons.length; i++) {
    verts = polygons[i].vertices;
    for (j = 0; j < verts.length; j++) {
      pos = verts[j].pos;
      scale = Math.max(scale,
        Math.abs(pos.x), Math.abs(pos.y), Math.abs(pos.z));
    }
  }
  var geomTol = Math.max(CSG.Plane.EPSILON * scale, 1e-12);

  // Orthonormal basis (u, v) of the slicing plane, right-handed with the unit
  // normal: u x v = normal.
  var ref;
  if (Math.abs(nx) <= Math.abs(ny) && Math.abs(nx) <= Math.abs(nz)) {
    ref = new CSG.Vector(1, 0, 0);
  } else if (Math.abs(ny) <= Math.abs(nz)) {
    ref = new CSG.Vector(0, 1, 0);
  } else {
    ref = new CSG.Vector(0, 0, 1);
  }
  var u = ref.cross(normal).unit();
  var v = normal.cross(u);

  // Collect and cluster all vertex heights (their projection onto the normal).
  var rawHeights = [];
  for (i = 0; i < polygons.length; i++) {
    verts = polygons[i].vertices;
    for (j = 0; j < verts.length; j++) {
      pos = verts[j].pos;
      rawHeights.push(pos.x * nx + pos.y * ny + pos.z * nz);
    }
  }
  rawHeights.sort(function(a, b) { return a - b; });
  var heights = [];
  var clusterStart = 0;
  for (i = 0; i < rawHeights.length; i++) {
    var hv = rawHeights[i];
    if (heights.length && hv - clusterStart <= geomTol) {
      heights[heights.length - 1] = hv;
    } else {
      heights.push(hv);
      clusterStart = hv;
    }
  }

  var heightIndex = function(h) {
    var lo = 0, hi = heights.length - 1;
    if (lo === hi) return 0;
    if (h <= heights[0]) return 0;
    if (h >= heights[hi]) return hi;
    while (lo <= hi) {
      var mid = (lo + hi) >> 1;
      if (heights[mid] < h) lo = mid + 1;
      else hi = mid - 1;
    }
    if (lo > 0 && Math.abs(heights[lo - 1] - h) < Math.abs(heights[lo] - h)) {
      return lo - 1;
    }
    return lo;
  };

  var intervalCount = heights.length > 1 ? heights.length - 1 : 0;
  var coefficients = [];   // [d0, d1, d2] in the absolute height variable
  var covered = [];
  for (k = 0; k < intervalCount; k++) {
    coefficients.push([0, 0, 0]);
    covered.push(false);
  }

  for (i = 0; i < polygons.length; i++) {
    poly = polygons[i];
    verts = poly.vertices;
    var count = verts.length;
    if (count < 3) continue;

    var hs = [], ids = [], minIdx = Infinity, maxIdx = -Infinity;
    for (j = 0; j < count; j++) {
      pos = verts[j].pos;
      var h = pos.x * nx + pos.y * ny + pos.z * nz;
      var idx = heightIndex(h);
      hs.push(h);
      ids.push(idx);
      if (idx < minIdx) minIdx = idx;
      if (idx > maxIdx) maxIdx = idx;
    }
    if (maxIdx - minIdx < 1) continue; // face parallel to the slices

    // Precompute, for each edge that changes height, the linear intersection
    // point as a function of the height: P(h) = A + B*h.
    var edges = [];
    for (j = 0; j < count; j++) {
      var jn = (j + 1) % count;
      if (ids[j] === ids[jn]) continue;
      var dz = hs[jn] - hs[j];
      var d = verts[jn].pos.minus(verts[j].pos);
      var A = verts[j].pos.minus(d.times(hs[j] / dz));
      var B = d.dividedBy(dz);
      edges.push({
        lo: Math.min(ids[j], ids[jn]),
        hi: Math.max(ids[j], ids[jn]),
        rising: ids[jn] > ids[j],
        ax: A.dot(u), ay: A.dot(v),
        bx: B.dot(u), by: B.dot(v)
      });
    }

    for (k = minIdx; k < maxIdx; k++) {
      var width = heights[k + 1] - heights[k];
      if (width <= 0) continue;
      var rise = null, fall = null;
      for (j = 0; j < edges.length; j++) {
        var e = edges[j];
        if (e.lo <= k && e.hi >= k + 1) {
          if (e.rising) rise = e; else fall = e;
        }
      }
      if (!rise || !fall) continue;

      // The face is oriented so that the cut segment runs from the crossing on
      // the falling edge to the crossing on the rising edge.
      var ax0 = fall.ax, ax1 = fall.bx, ay0 = fall.ay, ay1 = fall.by;
      var bx0 = rise.ax, bx1 = rise.bx, by0 = rise.ay, by1 = rise.by;
      var d0 = ax0 * by0 - ay0 * bx0;
      var d1 = ax0 * by1 + ax1 * by0 - ay0 * bx1 - ay1 * bx0;
      var d2 = ax1 * by1 - ay1 * bx1;
      var c = coefficients[k];
      c[0] += 0.5 * d0;
      c[1] += 0.5 * d1;
      c[2] += 0.5 * d2;
      covered[k] = true;
    }
  }

  // Convert each interval's quadratic from the absolute height variable to
  // the local variable t = height - from.
  var segments = [];
  var signedVolume = 0;
  for (k = 0; k < intervalCount; k++) {
    if (!covered[k]) continue;
    var from = heights[k];
    var to = heights[k + 1];
    var dd = coefficients[k];
    var w = to - from;
    var cc0 = dd[0] + dd[1] * from + dd[2] * from * from;
    var cc1 = dd[1] + 2 * dd[2] * from;
    var cc2 = dd[2];
    segments.push({ from: from, to: to, coefficients: [cc0, cc1, cc2] });
    signedVolume += cc0 * w + cc1 * w * w / 2 + cc2 * w * w * w / 3;
  }

  // Make the profile report positive areas regardless of the normal's sign.
  if (signedVolume < 0) {
    for (k = 0; k < segments.length; k++) {
      var sc = segments[k].coefficients;
      sc[0] = -sc[0];
      sc[1] = -sc[1];
      sc[2] = -sc[2];
    }
  }

  return new CSG.AreaProfile(normal, segments);
};

CSG.prototype.createAreaProfile = function(normal) {
  if (normal === undefined || normal === null ||
      typeof normal === 'boolean' || typeof normal === 'number' ||
      typeof normal === 'string') {
    throw new Error('CSG.createAreaProfile: a normal vector is required');
  }
  var n = new CSG.Vector(normal);
  var length = n.length();
  if (!isFinite(length) || length === 0) {
    throw new Error('CSG.createAreaProfile: normal must be non-zero');
  }
  return CSG.buildAreaProfile(this.polygons, n.dividedBy(length));
};

