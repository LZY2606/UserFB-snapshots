// Regression tests for CSG.prototype.createAreaProfile.
//
// Each geometric expectation is checked against an independent closed-form
// cross-section formula (never against the profile coefficients themselves),
// plus limit/refinement invariants required by task_support/api.md.
import {createRequire} from 'node:module';
import {test} from 'node:test';
import {check} from './taskcheck.mjs';

const require = createRequire(import.meta.url);
require('../csg.js');
const CSG = globalThis.CSG;
const V = CSG.Vector;

let total = 0;
let failures = 0;
function run(name, fn) {
  total++;
  test(name, () => {
    try {
      fn();
    } catch (error) {
      failures++;
      throw error;
    }
  });
}

const EPS = 1e-9;
function close(actual, expected, tol = EPS, label = '') {
  const error = Math.abs(actual - expected);
  check(error <= tol, `${label}: expected ${expected}, got ${actual} (error ${error})`);
}
function vert(x, y, z) {
  return new CSG.Vertex(new V(x, y, z), new V(0, 0, 1));
}
// Extruded prism from an x-z polygon, y in [yb, yt]; the polygon must be wound
// counter-clockwise in the x-z plane so the solid is consistently oriented.
function prism(points, yb, yt) {
  const n = points.length;
  const polygons = [];
  polygons.push(new CSG.Polygon(points.map(([x, z]) => vert(x, yb, z)).reverse()));
  polygons.push(new CSG.Polygon(points.map(([x, z]) => vert(x, yt, z))));
  for (let i = 0; i < n; i++) {
    const [x0, z0] = points[i];
    const [x1, z1] = points[(i + 1) % n];
    polygons.push(new CSG.Polygon([
      vert(x0, yb, z0), vert(x1, yb, z1), vert(x1, yt, z1), vert(x0, yt, z0)
    ]));
  }
  return CSG.fromPolygons(polygons);
}
function rotateX(csg, angle) {
  const c = Math.cos(angle);
  const s = Math.sin(angle);
  return CSG.fromPolygons(csg.toPolygons().map(polygon => new CSG.Polygon(
    polygon.vertices.map(v => new CSG.Vertex(
      new V(v.pos.x, v.pos.y * c - v.pos.z * s, v.pos.y * s + v.pos.z * c),
      v.normal)),
    polygon.shared)));
}
function assertSortedProfile(profile) {
  let previousTo = -Infinity;
  for (const segment of profile.segments) {
    check(Array.isArray(segment.coefficients) && segment.coefficients.length === 3,
      'segment coefficients must be [c0, c1, c2]');
    check(segment.from >= previousTo, 'segments must be sorted and non-overlapping');
    check(segment.to > segment.from, 'segment must have positive height extent');
    check(segment.coefficients.every(Number.isFinite), 'segment coefficients must be finite');
    previousTo = segment.to;
  }
}
// Independent volume of the oriented mesh via the divergence theorem: the sum
// of signed tetrahedra (origin, triangle) is the exact enclosed volume for any
// consistently oriented closed surface.
function meshVolume(csg) {
  let volume = 0;
  for (const polygon of csg.toPolygons()) {
    const vertices = polygon.vertices;
    for (let i = 1; i + 1 < vertices.length; i++) {
      const a = vertices[0].pos;
      const b = vertices[i].pos;
      const c = vertices[i + 1].pos;
      volume += a.dot(b.cross(c)) / 6;
    }
  }
  return Math.abs(volume);
}

// --------------------------------------------------------------------------
// Independent references
// --------------------------------------------------------------------------

// Tilted box: half extents (halfX, halfQ, halfR) rotated about x by angle, so
// its height along z is h = q * sin(angle) + r * cos(angle).  A slice is a
// rectangle whose chord length is found by clipping the line through (h*sin,
// h*cos) with direction (cos, -sin) against |q| <= halfQ, |r| <= halfR.
function tiltedHalfHeights(halfQ, halfR, angle) {
  const s = Math.sin(angle);
  const c = Math.cos(angle);
  const heights = [];
  for (const q of [-halfQ, halfQ]) {
    for (const r of [-halfR, halfR]) heights.push(q * s + r * c);
  }
  return heights.sort((a, b) => a - b).filter(
    (h, i, all) => i === 0 || Math.abs(h - all[i - 1]) > 1e-12);
}
function tiltedBoxArea(h, halfX, halfQ, halfR, angle) {
  const s = Math.sin(angle);
  const c = Math.cos(angle);
  const q0 = h * s;
  const r0 = h * c;
  let lo = -Infinity;
  let hi = Infinity;
  for (const [p, d, bound] of [[q0, c, halfQ], [r0, -s, halfR]]) {
    if (Math.abs(d) < 1e-15) {
      if (Math.abs(p) > bound + 1e-15) return 0;
      continue;
    }
    const t1 = (-bound - p) / d;
    const t2 = (bound - p) / d;
    lo = Math.max(lo, Math.min(t1, t2));
    hi = Math.min(hi, Math.max(t1, t2));
  }
  if (hi <= lo) return 0;
  return 2 * halfX * (hi - lo);
}
function simpson(f, a, b) {
  const m = (a + b) / 2;
  return (b - a) / 6 * (f(a) + 4 * f(m) + f(b));
}
// Integrate a reference area exactly across its kink heights (Simpson is exact
// for the piecewise quadratics this profile can produce).
function referenceVolume(areaFn, breakpoints, lo, hi) {
  const cuts = [lo, hi, ...breakpoints.filter(h => h > lo && h < hi)]
    .sort((a, b) => a - b);
  let volume = 0;
  for (let i = 0; i + 1 < cuts.length; i++) {
    volume += simpson(areaFn, cuts[i], cuts[i + 1]);
  }
  return volume;
}

// A profile's segment endpoints are the mesh's vertex heights, which can carry
// rounding noise (for example -2.999999999999999 for -3).  A sample that lands
// exactly on an endpoint therefore has to tolerate that tiny offset; an
// epsilon just below the endpoint height is always inside the intended interval.
const AT_LIMIT = 1e-9;

// --------------------------------------------------------------------------
// 1. API contract, purity, and error handling
// --------------------------------------------------------------------------
run('profile data is sorted, quadratic, and reusable without mutation', () => {
  const solid = CSG.cube({radius: [2, 3, 4]});
  const before = solid.toPolygons().length;
  const beforePositions = JSON.stringify(solid.toPolygons().map(p => p.vertices.map(v => v.pos)));
  const profile = solid.createAreaProfile([0, 0, 1]);

  assertSortedProfile(profile);
  check(typeof profile.area === 'function' && typeof profile.volume === 'function');

  // The original solid and its polygons are untouched.
  check(solid.toPolygons().length === before, 'polygon count must not change');
  check(JSON.stringify(solid.toPolygons().map(p => p.vertices.map(v => v.pos))) === beforePositions,
    'vertex data must not change');

  // Repeated queries reuse the same computed segments.
  const snapshot = JSON.stringify(profile.segments);
  for (let k = 0; k < 1000; k++) {
    const h = -3.99 + 7.98 * k / 999;
    close(profile.area(h), 24, EPS, `repeated area at ${h}`);
  }
  check(JSON.stringify(profile.segments) === snapshot, 'queries must not rebuild segments');
});

run('zero or missing normal throws, while a negative normal works', () => {
  const solid = CSG.cube({radius: [2, 3, 4]});
  check((() => { try { solid.createAreaProfile([0, 0, 0]); return false; } catch (e) { return true; } })(),
    'zero normal must throw');
  check((() => { try { solid.createAreaProfile(); return false; } catch (e) { return true; } })(),
    'missing normal must throw');
  check((() => { try { solid.createAreaProfile([0, 0, 1e-300]); return false; } catch (e) { return true; } })(),
    'degenerate normal must throw');

  const flipped = solid.createAreaProfile([0, 0, -1]);
  close(flipped.area(0), 24, EPS, 'negative normal area');
  close(flipped.volume(-2, 3), 120, EPS, 'negative normal volume');
});

// --------------------------------------------------------------------------
// 2. Tilted thin box
// --------------------------------------------------------------------------
run('tilted thin box: area matches the independent chord formula', () => {
  const [halfX, halfQ, halfR] = [3, 1, 2];
  const angle = Math.PI / 6;
  const box = rotateX(CSG.cube({radius: [halfX, halfQ, halfR]}), angle);
  const profile = box.createAreaProfile([0, 0, 1]);
  const areaRef = h => tiltedBoxArea(h, halfX, halfQ, halfR, angle);

  const heights = tiltedHalfHeights(halfQ, halfR, angle);
  check(heights.length === 4, 'tilted box should have four corner heights');

  let maxError = 0;
  for (let k = 0; k <= 400; k++) {
    const h = -2.6 + 5.2 * k / 400;
    maxError = Math.max(maxError, Math.abs(profile.area(h) - areaRef(h)));
  }
  close(maxError, 0, 1e-9, 'tilted box area sweep');
  // Explicit spot values, including inside each interval.
  for (const h of [-2.0, -1.5, -0.5, 0, 0.5, 1.5, 2.0]) {
    close(profile.area(h), areaRef(h), 1e-9, `tilted area at ${h}`);
  }
  // Outside the projected range the area is zero.
  close(profile.area(-5), 0, EPS, 'below range');
  close(profile.area(5), 0, EPS, 'above range');
  // Exactly at the projected extremes the default above limit resolves to the
  // limit from inside the solid.
  close(profile.area(heights[0]), areaRef(heights[0] + AT_LIMIT), 1e-6, 'bottom extreme');
  close(profile.area(heights[heights.length - 1]), 0, EPS, 'top extreme');
});

run('tilted thin box: vertex-height limits default above and honor below', () => {
  const [halfX, halfQ, halfR] = [3, 1, 2];
  const angle = Math.PI / 6;
  const box = rotateX(CSG.cube({radius: [halfX, halfQ, halfR]}), angle);
  const profile = box.createAreaProfile([0, 0, 1]);
  const areaRef = h => tiltedBoxArea(h, halfX, halfQ, halfR, angle);

  // The extreme heights of a tilted box are single corners, so the section
  // tapers to zero there: whatever side is chosen the limit is zero.  This is
  // still an independent check that the profile vanishes exactly at a vertex
  // height where the solid ends.
  const bottomAt = profile.segments[0].from;
  const topAt = profile.segments[profile.segments.length - 1].to;
  for (const side of ['above', 'below']) {
    close(profile.area(bottomAt, side), areaRef(bottomAt), 1e-9, `bottom ${side}`);
    close(profile.area(topAt, side), areaRef(topAt), 1e-9, `top ${side}`);
  }
  close(profile.area(bottomAt), areaRef(bottomAt), 1e-9, 'bottom default is above');
  close(profile.area(topAt), areaRef(topAt), 1e-9, 'top default is above');

  // Just inside each extreme the section is positive, and just outside it is
  // empty; the default picks the inside limit.
  close(profile.area(bottomAt + 1e-6), areaRef(bottomAt + 1e-6), 1e-9, 'just above bottom');
  close(profile.area(topAt - 1e-6), areaRef(topAt - 1e-6), 1e-9, 'just below top');

  // Interior vertex heights have equal limits for a convex box.
  for (const segment of profile.segments.slice(0, -1)) {
    const h = segment.to;
    close(profile.area(h, 'above'), areaRef(h), 1e-9, `interior above ${h}`);
    close(profile.area(h, 'below'), areaRef(h), 1e-9, `interior below ${h}`);
  }
});

run('tilted thin box: volume spans several intervals and cuts intervals inside', () => {
  const [halfX, halfQ, halfR] = [3, 1, 2];
  const angle = Math.PI / 6;
  const box = rotateX(CSG.cube({radius: [halfX, halfQ, halfR]}), angle);
  const profile = box.createAreaProfile([0, 0, 1]);
  const areaRef = h => tiltedBoxArea(h, halfX, halfQ, halfR, angle);
  const heights = tiltedHalfHeights(halfQ, halfR, angle);
  const refVol = (lo, hi) => referenceVolume(areaRef, heights, lo, hi);

  // Rotation preserves the exact solid volume 2^3 * halfX * halfQ * halfR... 8*a*b*c.
  close(profile.volume(-10, 10), 8 * halfX * halfQ * halfR, 1e-9, 'tilted full volume');
  // Crosses all three intervals.
  close(profile.volume(-2.2, 2.2), refVol(-2.2, 2.2), 1e-9, 'tilted full span');
  // Starts and ends inside intervals.
  close(profile.volume(-0.5, 1.7), refVol(-0.5, 1.7), 1e-9, 'tilted interior span');
  close(profile.volume(-0.5, 0), refVol(-0.5, 0), 1e-9, 'tilted interior partial');
  // Range wholly outside gives zero.
  close(profile.volume(5, 9), 0, EPS, 'tilted empty range');
});

// --------------------------------------------------------------------------
// 3. Through hole
// --------------------------------------------------------------------------
run('through hole: area deducts the void and volume spans its intervals', () => {
  const outer = [2, 2, 3];
  const hole = [3.5, 0.8, 0.8]; // passes fully through the x axis
  const solid = CSG.cube({radius: outer}).subtract(CSG.cube({radius: hole}));
  const profile = solid.createAreaProfile([0, 0, 1]);
  // The void is 1.6 wide in y and spans the box's full 4-unit x extent, so it
  // removes 1.6 * 4 = 6.4 from the 4 * 4 = 16 outer section.
  const VOID = 1.6 * 4;
  const OUTER = 16;
  const areaRef = h => (h >= -3 && h <= 3)
    ? OUTER - (h >= -0.8 && h <= 0.8 ? VOID : 0)
    : 0;

  let maxError = 0;
  for (let k = 1; k < 600; k++) {
    const h = -3.4 + 6.8 * k / 600;
    maxError = Math.max(maxError, Math.abs(profile.area(h) - areaRef(h)));
  }
  close(maxError, 0, 1e-9, 'hole area sweep');
  close(profile.area(0), OUTER - VOID, 1e-9, 'hole area at centre');
  close(profile.area(2), OUTER, 1e-9, 'hole area above slot');
  close(profile.area(-2), OUTER, 1e-9, 'hole area below slot');
  close(profile.area(3.5), 0, EPS, 'hole area outside');
  // Hole boundaries obey the same above/below convention; probe the profile's
  // own segment endpoints (exact step positions, subject only to float noise).
  const lowerBound = profile.segments[0].to;
  const upperBound = profile.segments[1].to;
  close(profile.area(lowerBound), areaRef(lowerBound + 1e-7), 1e-9, 'hole lower boundary above');
  close(profile.area(lowerBound, 'below'), OUTER, 1e-9, 'hole lower boundary below');
  close(profile.area(upperBound, 'above'), OUTER, 1e-9, 'hole upper boundary above');
  close(profile.area(upperBound, 'below'), OUTER - VOID, 1e-9, 'hole upper boundary below');

  close(profile.volume(-0.8, 0.8), (OUTER - VOID) * 1.6, 1e-9, 'hole inner slab volume');
  close(profile.volume(-2, 1), OUTER * 1.2 + (OUTER - VOID) * 1.6 + OUTER * 0.2, 1e-9,
    'hole cross-interval volume');
  close(profile.volume(-3, 3), OUTER * 6 - VOID * 1.6, 1e-9, 'hole full volume');
});

// --------------------------------------------------------------------------
// 4. Two separated solids
// --------------------------------------------------------------------------
run('two separated solids add their cross-sections and volumes', () => {
  const left = CSG.cube({center: [-3, 0, 0], radius: 1});
  const right = CSG.cube({center: [3, 0, 0], radius: 1});
  const union = left.union(right);
  const profile = union.createAreaProfile([0, 0, 1]);
  const oneArea = h => (h >= -1 && h <= 1 ? 4 : 0);
  const areaRef = h => oneArea(h) + oneArea(h);

  let maxError = 0;
  for (let k = 0; k <= 200; k++) {
    const h = -1.5 + 3 * k / 200;
    maxError = Math.max(maxError, Math.abs(profile.area(h) - areaRef(h)));
  }
  close(maxError, 0, 1e-9, 'separated area sweep');
  close(profile.area(0), 8, 1e-9, 'separated sum at centre');
  close(profile.area(1.5), 0, EPS, 'separated gap above');
  close(profile.area(-1.5), 0, EPS, 'separated gap below');

  close(profile.volume(-1, 1), 16, 1e-9, 'separated full volume');
  close(profile.volume(-0.5, 1.5), 8 * 1.5, 1e-9, 'separated partial volume');
  close(profile.volume(0, 2), 8, 1e-9, 'separated upper partial volume');
});

// --------------------------------------------------------------------------
// 5. Interior vertex height where the two limits genuinely differ
// --------------------------------------------------------------------------
run('notch: above and below limits differ inside the volume', () => {
  const solid = CSG.cube({radius: [2, 2, 3]})
    .subtract(CSG.cube({center: [1, 0, 1], radius: [1, 2, 1]}));
  const profile = solid.createAreaProfile([0, 0, 1]);

  // Lower slab z in [-3, 0] is full (area 16); the notched slab z in [0, 2]
  // loses an 1*2*2 block, leaving area 8; the thin upper cap z in [2, 3] is 16.
  const areaRef = h => (h >= -3 && h < 0 ? 16 : h >= 0 && h < 2 ? 8 : h >= 2 && h < 3 ? 16 : 0);
  for (const h of [-2.5, 0.5, 1.5, 2.5]) {
    close(profile.area(h), areaRef(h), 1e-9, `notch area at ${h}`);
  }
  // At the interior surface z = 0: below is 16, above is 8, default is above.
  close(profile.area(0, 'below'), 16, 1e-9, 'notch z=0 below limit');
  close(profile.area(0, 'above'), 8, 1e-9, 'notch z=0 above limit');
  close(profile.area(0), 8, 1e-9, 'notch z=0 default is above');
  // At z = 2 the limits swap.
  close(profile.area(2, 'below'), 8, 1e-9, 'notch z=2 below limit');
  close(profile.area(2, 'above'), 16, 1e-9, 'notch z=2 above limit');
  close(profile.area(2), 16, 1e-9, 'notch z=2 default is above');
  // Outer surfaces: above at bottom, below at top.
  close(profile.area(-3, 'above'), 16, 1e-9, 'notch bottom above');
  close(profile.area(-3, 'below'), 0, EPS, 'notch bottom below');
  close(profile.area(3, 'below'), 16, 1e-9, 'notch top below');
  close(profile.area(3, 'above'), 0, EPS, 'notch top above');

  close(profile.volume(-3, 3), 16 * 3 + 8 * 2 + 16 * 1, 1e-9, 'notch full volume');
  close(profile.volume(-1, 2.5), 16 * 1 + 8 * 2 + 16 * 0.5, 1e-9, 'notch mixed volume');
});

// --------------------------------------------------------------------------
// 6. Rotated profile normal
// --------------------------------------------------------------------------
run('rotated normal slices the same solid consistently', () => {
  // A cube rotated about x by 45 degrees, sliced along [0, 1, 1].  The height
  // equals the original y coordinate: each cut is a 4-wide, 8-long rectangle.
  const solid = rotateX(CSG.cube({radius: [2, 3, 4]}), Math.PI / 4);
  const profile = solid.createAreaProfile([0, 1, 1]);
  const areaRef = h => (h >= -3 && h <= 3 ? 4 * 8 : 0);

  for (const h of [-2.9, -2, -1, 0, 1, 2, 2.9]) {
    close(profile.area(h), areaRef(h), 1e-9, `rotated-normal area at ${h}`);
  }
  // The endpoint heights are vertex heights, so the above/below split applies.
  const bottomAt = profile.segments[0].from;
  const topAt = profile.segments[profile.segments.length - 1].to;
  close(profile.area(topAt, 'below'), 32, 1e-9, 'rotated normal top below');
  close(profile.area(topAt, 'above'), 0, EPS, 'rotated normal top above');
  close(profile.area(bottomAt, 'above'), 32, 1e-9, 'rotated normal bottom above');
  close(profile.area(bottomAt, 'below'), 0, EPS, 'rotated normal bottom below');
  close(profile.volume(-2, 2), 32 * 4, 1e-9, 'rotated-normal interior volume');
  close(profile.volume(-10, 10), 32 * 6, 1e-9, 'rotated-normal full volume');
});

// --------------------------------------------------------------------------
// 7. Subdivided faces, reordering, and repeated queries
// --------------------------------------------------------------------------
run('subdividing and reordering faces keeps area and volume within precision', () => {
  const angle = 0.3;
  const base = rotateX(prism([[-1, -1], [1, -1], [0.5, 1], [-0.5, 1]], -1, 1), angle);
  const original = base.createAreaProfile([0, 0, 1]);

  // Triangulate every face, insert collinear midpoint vertices, and reverse
  // the polygon order — a different but geometrically identical mesh.
  const refined = CSG.fromPolygons(base.toPolygons().slice().reverse().flatMap(polygon => {
    const vertices = polygon.vertices;
    const ring = [];
    for (let i = 0; i < vertices.length; i++) {
      ring.push(vertices[i].clone());
      ring.push(vertices[i].interpolate(vertices[(i + 1) % vertices.length], 0.5));
    }
    const triangles = [];
    for (let i = 1; i + 1 < ring.length; i++) {
      triangles.push(new CSG.Polygon([ring[0].clone(), ring[i].clone(), ring[i + 1].clone()], polygon.shared));
    }
    return triangles;
  }));
  const subdivided = refined.createAreaProfile([0, 0, 1]);
  check(refined.toPolygons().length > base.toPolygons().length, 'mesh must actually be subdivided');

  let maxArea = 0;
  for (let k = 1; k < 600; k++) {
    const h = -1.35 + 2.7 * k / 600;
    maxArea = Math.max(maxArea, Math.abs(original.area(h) - subdivided.area(h)));
  }
  close(maxArea, 0, 1e-9, 'refined area difference');

  for (const [lo, hi] of [[-10, 10], [-0.4, 0.9], [-0.3, 0.2], [-1.25, -0.66], [-1.1, 1.1]]) {
    close(subdivided.volume(lo, hi), original.volume(lo, hi), 1e-9,
      `refined volume difference ${lo}..${hi}`);
  }

  // Repeated queries on the subdivided profile stay stable and match the
  // analytic reference area of the tilted trapezoid prism.
  const s = Math.sin(angle);
  const c = Math.cos(angle);
  const areaRef = h => {
    let y1 = -1, y2 = 1;
    y1 = Math.max(y1, (h - c) / s);
    y2 = Math.min(y2, (h + c) / s);
    if (y2 <= y1) return 0;
    const L = y2 - y1;
    const A = 1.5 - 0.5 * h / c;
    const B = 0.5 * s / c;
    return (A * L + B * (y2 * y2 - y1 * y1) / 2) / c;
  };
  for (let k = 1; k < 2000; k++) {
    const h = -1.3 + 2.6 * k / 1999;
    close(subdivided.area(h), areaRef(h), 1e-9, `refined repeated area at ${h}`);
  }
  close(subdivided.volume(-10, 10), 6, 1e-9, 'refined full volume');
});

// --------------------------------------------------------------------------
// 8. Nearly parallel faces and small rotations
// --------------------------------------------------------------------------
run('near-parallel faces follow the library tolerance', () => {
  const halfX = 2, halfQ = 3, halfR = 4;
  for (const angle of [1e-7, 1e-6, 1e-5, 1e-4]) {
    const solid = rotateX(CSG.cube({radius: [halfX, halfQ, halfR]}), angle);
    const profile = solid.createAreaProfile([0, 0, 1]);
    const areaRef = h => tiltedBoxArea(h, halfX, halfQ, halfR, angle);
    let maxError = 0;
    for (let k = 1; k < 300; k++) {
      const h = -4 + 8 * k / 300;
      maxError = Math.max(maxError, Math.abs(profile.area(h) - areaRef(h)));
    }
    close(maxError, 0, 1e-9, `near-parallel area at angle ${angle}`);
    close(profile.volume(-10, 10), 8 * halfX * halfQ * halfR, 1e-9,
      `near-parallel volume at angle ${angle}`);
  }

  // A trapezoid whose side faces are nearly horizontal, sliced exactly along z.
  for (const topWidth of [1, 0.1, 1e-3, 1e-4]) {
    const profile = prism([[-1, -1], [1, -1], [topWidth / 2, 1], [-topWidth / 2, 1]], -1, 1)
      .createAreaProfile([0, 0, 1]);
    const widthRef = z => 2 + (topWidth - 2) * (z + 1) / 2;
    // Skip the exact vertex heights where the area has a kink.
    for (let k = 1; k < 100; k++) {
      const z = -1 + 2 * k / 100;
      close(profile.area(z), 2 * widthRef(z), 1e-9, `thin trapezoid area at ${z}`);
    }
    close(profile.volume(-1, 1), 2 * (2 + topWidth) / 2 * 2, 1e-9, `thin trapezoid volume ${topWidth}`);
  }
});

// --------------------------------------------------------------------------
// 9. Existing CSG data and operations are unchanged
// --------------------------------------------------------------------------
run('existing CSG operations and shared material data are preserved', () => {
  const a = CSG.cube({radius: 2});
  const b = CSG.cube({center: [2, 0, 0]});
  const sharedMaterial = {name: 'base'};
  for (const face of a.toPolygons()) face.shared = sharedMaterial;
  const faces = a.subtract(b).toPolygons();
  check(faces.length > 6, 'subtraction still splits polygons');
  check(faces.some(face => face.shared === sharedMaterial), 'shared material retained');
  check(faces.some(face => face.shared !== sharedMaterial), 'new faces keep undefined shared');
  check(a.toPolygons().length === 6, 'operands are not mutated by subtraction');

  // A profile can be built from a boolean result without affecting it.  The
  // [2,3,4] box minus the [1,1,5] column leaves 192 - 4 * 8 = 160: the column's
  // 1*2-by-1*2 cross-section is removed across the box's full 8-unit z extent
  // (the column is taller than the box).
  const subtracted = CSG.cube({radius: [2, 3, 4]}).subtract(CSG.cube({radius: [1, 1, 5]}));
  const count = subtracted.toPolygons().length;
  const profile = subtracted.createAreaProfile([0, 0, 1]);
  check(subtracted.toPolygons().length === count, 'boolean result unchanged by profiling');
  close(profile.area(0), 24 - 4, 1e-9, 'boolean result area');
  close(profile.volume(-4, 4), 192 - 4 * 8, 1e-9, 'boolean result volume');
});

// --------------------------------------------------------------------------
// 9. Enclosed internal cavity (inner shell fully inside the outer shell)
// --------------------------------------------------------------------------
run('enclosed cavity is subtracted even though its shell is disconnected', () => {
  // A fully enclosed void is a second, inward-oriented shell that never meets
  // the outer surface; the signed cross-section still cancels it.
  const solid = CSG.cube({radius: [2, 2, 2]}).subtract(CSG.cube({radius: [1, 1, 1]}));
  const profile = solid.createAreaProfile([0, 0, 1]);
  const areaRef = h => ((h >= -2 && h < 2) ? 16 : 0) - ((h >= -1 && h < 1) ? 4 : 0);

  let maxError = 0;
  for (let k = 1; k < 300; k++) {
    const h = -2.2 + 4.4 * k / 300;
    maxError = Math.max(maxError, Math.abs(profile.area(h) - areaRef(h)));
  }
  close(maxError, 0, 1e-9, 'cavity area sweep');
  close(profile.area(0), 12, 1e-9, 'cavity area at centre');
  close(profile.area(1.5), 16, 1e-9, 'cavity area in outer shell');
  close(profile.volume(-3, 3), 64 - 8, 1e-9, 'cavity volume');
});

// --------------------------------------------------------------------------
// 10. Coplanar pinch between two bodies sharing a face
// --------------------------------------------------------------------------
run('stacked bodies touching on a face stay additive through the pinch', () => {
  const lower = CSG.cube({radius: 1});              // z in [-1, 1]
  const upper = CSG.cube({center: [0, 0, 2], radius: 1}); // z in [1, 3]
  const profile = lower.union(upper).createAreaProfile([0, 0, 1]);

  // Both cubes are 2x2 in x-y; they share the plane z = 1, so the section is a
  // constant 4 over z in [-1, 3].
  const areaRef = h => (h >= -1 && h <= 3 ? 4 : 0);
  for (let k = 1; k < 300; k++) {
    const h = -1.2 + 4.4 * k / 300;
    close(profile.area(h), areaRef(h), 1e-9, `stacked area at ${h}`);
  }
  for (const h of [0, 0.5, 1, 1.5, 2]) {
    close(profile.area(h), 4, 1e-9, `stacked constant area at ${h}`);
  }
  // At the shared face both one-sided limits are the same (no open face).
  close(profile.area(1, 'above'), 4, 1e-9, 'stacked shared face above');
  close(profile.area(1, 'below'), 4, 1e-9, 'stacked shared face below');
  // Outer extremes.
  close(profile.area(-1, 'above'), 4, 1e-9, 'stacked bottom above');
  close(profile.area(-1, 'below'), 0, EPS, 'stacked bottom below');
  close(profile.area(3, 'above'), 0, EPS, 'stacked top above');
  close(profile.area(3, 'below'), 4, 1e-9, 'stacked top below');

  close(profile.volume(-1, 3), 16, 1e-9, 'stacked full volume');
  close(profile.volume(-0.5, 2.5), 12, 1e-9, 'stacked interior volume');
});

// --------------------------------------------------------------------------
// 10. Profile volume agrees with the exact mesh volume
// --------------------------------------------------------------------------
run('profile volume equals the divergence-theorem mesh volume', () => {
  const angle = 0.3;
  const cases = [
    rotateX(CSG.cube({radius: [3, 1, 2]}), Math.PI / 6),
    CSG.cube({radius: [2, 2, 3]}).subtract(CSG.cube({radius: [3.5, 0.8, 0.8]})),
    CSG.cube({radius: [2, 2, 3]}).subtract(CSG.cube({center: [1, 0, 1], radius: [1, 2, 1]})),
    rotateX(prism([[-1, -1], [1, -1], [0.5, 1], [-0.5, 1]], -1, 1), angle),
    CSG.cube({radius: 1}).union(CSG.cube({center: [0, 0, 2], radius: 1})),
    CSG.cube({center: [-3, 0, 0], radius: 1}).union(CSG.cube({center: [3, 0, 0], radius: 1})),
    CSG.sphere({radius: 2, slices: 24, stacks: 12})
  ];
  for (const solid of cases) {
    const expected = meshVolume(solid);
    const profile = solid.createAreaProfile([0, 0, 1]);
    close(profile.volume(-1e6, 1e6), expected, 1e-9, 'profile vs mesh volume');
  }
});

// --------------------------------------------------------------------------
// TAP summary for the fixed runner in task_support/check.sh, which runs this
// file with `node --test`.  node exits non-zero on any failing test, and this
// summary reports the real pass/fail counts of the cases above.
// --------------------------------------------------------------------------
test('summary', () => {
  console.log(`# tests ${total}`);
  console.log(`# pass ${total - failures}`);
  console.log(`# fail ${failures}`);
});
