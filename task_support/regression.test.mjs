// Regression tests for CSG.prototype.createAreaProfile.
//
// Every assertion goes through taskcheck.mjs's check() so the runner records
// the number of verified assertions and requires the run to finish normally.
// Expected values come from independent geometric formulas, never from the
// implementation under test.

import test from 'node:test';
import {createRequire} from 'node:module';
import {check} from './taskcheck.mjs';

const require = createRequire(import.meta.url);
require('../csg.js');
const CSG = globalThis.CSG;

const EPS = 1e-6;

function close(actual, expected, tolerance = EPS) {
  return Math.abs(actual - expected) <= tolerance;
}

function vector(x, y, z) {
  return new CSG.Vector(x, y, z);
}

// Build a closed, outward-oriented box with side half-lengths `half` along
// three mutually perpendicular unit axes. `axes` are given as [direction,
// halfLength] pairs; together they form an oriented frame so the box can be
// tilted away from the world axes.
function orientedBox(axes, center = [0, 0, 0]) {
  const c = vector(center[0], center[1], center[2]);
  const points = [];
  const polygons = [];
  const signs = [
    [-1, -1, -1], [1, -1, -1], [1, 1, -1], [-1, 1, -1],
    [-1, -1, 1], [1, -1, 1], [1, 1, 1], [-1, 1, 1]
  ];
  for (const s of signs) {
    let p = c.clone();
    for (let a = 0; a < 3; a++) {
      p = p.plus(axes[a][0].times(s[a] * axes[a][1]));
    }
    points.push(p);
  }
  // Six faces, each named by the axis it faces and the sign of that face.
  const faces = [
    { axis: 0, sign: 1, loop: [1, 2, 6, 5] },
    { axis: 0, sign: -1, loop: [0, 4, 7, 3] },
    { axis: 1, sign: 1, loop: [2, 3, 7, 6] },
    { axis: 1, sign: -1, loop: [0, 1, 5, 4] },
    { axis: 2, sign: 1, loop: [4, 5, 6, 7] },
    { axis: 2, sign: -1, loop: [0, 3, 2, 1] }
  ];
  for (const face of faces) {
    const outward = axes[face.axis][0].times(face.sign);
    const loop = face.loop.map(index => points[index]);
    // Ensure counter-clockwise winding when viewed from outside.
    const first = loop[1].minus(loop[0]);
    const second = loop[2].minus(loop[0]);
    if (first.cross(second).dot(outward) < 0) loop.reverse();
    polygons.push(new CSG.Polygon(loop.map(
      p => new CSG.Vertex(p.clone(), outward.clone())
    )));
  }
  return CSG.fromPolygons(polygons);
}

// Split every polygon of `solid` into four quads by adding edge midpoints and
// a face centre. The result is the same solid with a different tessellation
// and input order, used to confirm the profile does not depend on either.
function subdivide(solid) {
  const output = [];
  for (const polygon of solid.toPolygons()) {
    const vertices = polygon.vertices;
    const n = vertices.length;
    const midpoints = vertices.map((v, i) => new CSG.Vertex(
      v.pos.lerp(vertices[(i + 1) % n].pos, 0.5),
      v.normal.clone()
    ));
    const centre = new CSG.Vertex(
      vertices.reduce(
        (sum, v) => sum.plus(v.pos), vector(0, 0, 0)
      ).dividedBy(n),
      vertices[0].normal.clone()
    );
    for (let i = 0; i < n; i++) {
      output.push(new CSG.Polygon([
        vertices[i].clone(),
        midpoints[i].clone(),
        centre.clone(),
        midpoints[(i + n - 1) % n].clone()
      ]));
    }
  }
  return CSG.fromPolygons(output);
}

// A cube of half-size 2 in x and y and half-size 3 in z (that is a
// 4 x 4 x 6 solid) rotated by `angle` around the y axis. Sliced along +z, an
// interior plane crosses the sloping side faces in a rectangle whose width in
// the projected horizontal direction shrinks linearly towards the top and
// bottom.
function tiltedBoxGeometry(angle, halfX, halfY, halfZ, center = [0, 0, 0]) {
  const u = vector(Math.cos(angle), 0, Math.sin(angle));
  const v = vector(0, 1, 0);
  const w = vector(-Math.sin(angle), 0, Math.cos(angle));
  return orientedBox([[u, halfX], [v, halfY], [w, halfZ]], center);
}

test('tilted box: slice area matches an independent formula', () => {
  const halfX = 2;
  const halfY = 0.5;
  const halfZ = 0.2;
  const angle = Math.PI / 6;
  const solid = tiltedBoxGeometry(angle, halfX, halfY, halfZ);
  const profile = solid.createAreaProfile([0, 0, 1]);

  check(Array.isArray(profile.segments) && profile.segments.length > 0,
    'profile exposes a non-empty segments array');
  for (let i = 1; i < profile.segments.length; i++) {
    check(profile.segments[i].from >= profile.segments[i - 1].to - EPS,
      'segments are sorted and do not overlap');
    check(profile.segments[i].coefficients.length === 3,
      'each segment carries three quadratic coefficients');
  }

  // A horizontal cut at height h intersects the sloped faces where
  // x*cos(angle) + z*sin(angle) = h, with z = +/- halfZ and |x| <= halfX.
  // The projected horizontal length is 2*halfY/cos(angle) and the in-plane
  // height interval is bounded by the two sloped faces.
  const sin = Math.sin(angle);
  const cos = Math.cos(angle);
  // In this coordinate frame the sloped (z-bounding) faces lie on
  // x*sin(angle) + z*cos(angle) = +/- halfZ.
  function expectedArea(h) {
    const low = Math.max(-halfX, (h - halfZ * cos) / sin);
    const high = Math.min(halfX, (h + halfZ * cos) / sin);
    if (high <= low) return 0;
    return (high - low) * (2 * halfY) / cos;
  }

  const hMin = Math.min(...solid.toPolygons().flatMap(
    p => p.vertices.map(v => v.pos.z)
  ));
  const hMax = Math.max(...solid.toPolygons().flatMap(
    p => p.vertices.map(v => v.pos.z)
  ));
  check(hMax > hMin, 'tilted box spans a positive height range');

  let worstArea = 0;
  for (let k = 0; k <= 40; k++) {
    const h = hMin + (hMax - hMin) * k / 40;
    // Compare strictly inside the extent, where both limits agree.
    if (k === 0 || k === 40) continue;
    worstArea = Math.max(worstArea, Math.abs(profile.area(h) - expectedArea(h)));
  }
  check(worstArea < 1e-5, 'tilted-box section area matches the formula');

  // The top and bottom faces are horizontal, so the one-sided limits differ:
  // the plane is tangent to the solid from outside at the very endpoints, and
  // the solid has positive area just inside.
  check(close(profile.area(hMin), 0, 1e-7),
    'above-limit area outside the bottom face is zero');
  check(close(profile.area(hMin, 'below'), 0, 1e-7),
    'below-limit area outside the bottom face is zero');
  check(profile.area(hMin + 1e-4) > 0,
    'area just above the lowest vertex is positive');
  check(close(profile.area(hMax), 0, 1e-7),
    'above-limit area at the top face is zero');
  check(close(profile.area(hMax, 'below'), 0, 1e-7),
    'below-limit area at the top face is zero');
});

test('tilted box: one-sided limits at a horizontal face', () => {
  // A cube's horizontal faces make the two limits differ at z = +/- halfSize.
  const solid = CSG.cube({ radius: [2, 2, 1] });
  const profile = solid.createAreaProfile([0, 0, 1]);

  check(close(profile.area(-1, 'below'), 0, 1e-9),
    'below-limit under the bottom face is empty');
  check(close(profile.area(-1, 'above'), 16, 1e-9),
    'above-limit at the bottom face is the full section');
  check(close(profile.area(-1), 16, 1e-9),
    'default side selects the above limit');
  check(close(profile.area(1, 'above'), 0, 1e-9),
    'above-limit over the top face is empty');
  check(close(profile.area(1, 'below'), 16, 1e-9),
    'below-limit at the top face is the full section');
  check(close(profile.area(-1.5), 0, 1e-9),
    'area below the solid is zero');
  check(close(profile.area(1.5), 0, 1e-9),
    'area above the solid is zero');
});

test('through hole: area subtracts the cavity', () => {
  const base = CSG.cube({ radius: [2, 2, 2] });
  const drill = CSG.cylinder({
    start: [0, 0, -3], end: [0, 0, 3], radius: 0.75, slices: 128
  });
  const holed = base.subtract(drill);
  const profile = holed.createAreaProfile([0, 0, 1]);

  const outerArea = 4 * 4;
  // The tessellated cylinder is an inscribed polygon with `slices` sides; its
  // area is (slices / 2) * r^2 * sin(2*pi/slices).
  const slices = 128;
  const holeArea = (slices / 2) * 0.75 * 0.75 * Math.sin(2 * Math.PI / slices);
  const expected = outerArea - holeArea;

  for (const h of [-1.5, -0.5, 0, 0.5, 1.5]) {
    check(close(profile.area(h), expected, 1e-5),
      `holed section at ${h} subtracts the drilled area`);
  }
  check(close(profile.volume(-1, 1), expected * 2, 1e-5),
    'hole volume over a centred span is section times height');
  check(close(profile.volume(-2, 2), expected * 4, 1e-5),
    'hole volume over the full height is section times height');
  check(close(profile.area(2, 'above'), 0, 1e-9),
    'no area above the holed solid');
});

test('disjoint bodies: areas and volumes add', () => {
  const left = CSG.cube({ center: [-4, 0, 0], radius: [1, 1, 1] });
  const right = CSG.cube({ center: [4, 0, 0], radius: [1.5, 1.5, 0.5] });
  const solid = left.union(right);
  const profile = solid.createAreaProfile([0, 0, 1]);

  check(close(profile.area(0), 4 + 9, 1e-7),
    'separated solids contribute their sections together');
  // The short body spans z in [-0.5, 0.5]; the tall one spans z in [-1, 1].
  check(close(profile.area(0.75), 4, 1e-7),
    'only the tall body contributes above the short one');
  check(close(profile.area(-0.75), 4, 1e-7),
    'only the tall body contributes below the short one');
  check(close(profile.volume(-1, 1), 8 + 9, 1e-6),
    'volumes add across disjoint solids');
  check(close(profile.volume(-0.5, 0.5), 4 * 1 + 9 * 1, 1e-6),
    'partial volume across both bodies is the sum');
  check(close(profile.area(2), 0, 1e-9),
    'no area above both bodies');
});

test('volume integrates across segment breaks and inside one segment', () => {
  const solid = tiltedBoxGeometry(Math.PI / 5, 1.5, 0.75, 0.4);
  const profile = solid.createAreaProfile([0, 0, 1]);

  let hMin = Infinity;
  let hMax = -Infinity;
  for (const polygon of solid.toPolygons()) {
    for (const vertex of polygon.vertices) {
      hMin = Math.min(hMin, vertex.pos.z);
      hMax = Math.max(hMax, vertex.pos.z);
    }
  }

  // Independent expected volume: six faces, but a tilted box's volume is just
  // (2*halfX)*(2*halfY)*(2*halfZ) regardless of the rotation.
  const fullVolume = (2 * 1.5) * (2 * 0.75) * (2 * 0.4);
  check(close(profile.volume(hMin, hMax), fullVolume, 1e-6),
    'volume over the full extent equals the box volume');
  check(close(profile.volume(hMin - 10, hMax + 10), fullVolume, 1e-6),
    'volume clamps outside the extent');
  check(close(profile.volume(hMax, hMin), fullVolume, 1e-6),
    'volume is independent of argument order');

  // Compare partial volumes against numerical integration of the profile's
  // own area function on fine steps; this checks the analytic integral
  // matches the area it is derived from, across breaks and inside segments.
  const segments = profile.segments;
  const cuts = [
    [hMin + 0.05, hMin + 0.13],
    [hMin + 0.01, (segments[0].to + segments[1].from) / 2],
    [hMin + 0.07, hMax - 0.03],
    [(segments[Math.floor(segments.length / 2)].from + hMax) / 2, hMax - 0.01]
  ];
  for (const [lo, hi] of cuts) {
    const steps = 8000;
    const dh = (hi - lo) / steps;
    let numeric = 0;
    for (let i = 0; i < steps; i++) {
      numeric += profile.area(lo + (i + 0.5) * dh) * dh;
    }
    check(close(profile.volume(lo, hi), numeric, 1e-5),
      `analytic volume matches numeric area integral on [${lo}, ${hi}]`);
  }
});

test('subdivided and reordered faces give the same profile', () => {
  const original = tiltedBoxGeometry(0.3, 2, 1, 0.6);
  const rebuilt = subdivide(original);
  // Reverse the input order as well; the library allows any face order.
  const reordered = CSG.fromPolygons(
    rebuilt.toPolygons().slice().reverse().map(p => p.clone())
  );

  const base = original.createAreaProfile([0, 0, 1]);
  const alternate = reordered.createAreaProfile([0, 0, 1]);

  let worstArea = 0;
  for (let k = 0; k <= 80; k++) {
    const h = -2 + 4 * k / 80;
    worstArea = Math.max(worstArea, Math.abs(base.area(h) - alternate.area(h)));
  }
  check(worstArea < 1e-6,
    'area is unchanged after subdividing and reordering faces');

  const span = [-0.25, 0.25];
  const baseVolume = base.volume(span[0], span[1]);
  const alternateVolume = alternate.volume(span[0], span[1]);
  check(close(baseVolume, alternateVolume, 1e-6),
    'volume is unchanged after subdividing and reordering faces');
  // Over the whole extent the independent box volume is the product of its
  // side lengths, independent of the slicing direction and tessellation.
  let hMin = Infinity;
  let hMax = -Infinity;
  for (const polygon of original.toPolygons()) {
    for (const vertex of polygon.vertices) {
      hMin = Math.min(hMin, vertex.pos.z);
      hMax = Math.max(hMax, vertex.pos.z);
    }
  }
  const sideVolume = (2 * 2) * (2 * 1) * (2 * 0.6);
  check(close(base.volume(hMin, hMax), sideVolume, 1e-6),
    'subdivided box volume matches its geometric volume');
  check(close(alternate.volume(hMin, hMax), sideVolume, 1e-6),
    'reordered subdivided box volume matches its geometric volume');

  // Repeated queries must not mutate the profile or the source solid.
  const before = original.toPolygons().length;
  const a1 = alternate.area(0.2);
  const v1 = alternate.volume(-0.5, 0.9);
  const a2 = alternate.area(0.2);
  const v2 = alternate.volume(-0.5, 0.9);
  check(a1 === a2 && v1 === v2,
    'repeated queries on a stored profile are stable');
  check(original.toPolygons().length === before,
    'queries leave the source polygons untouched');
});

test('slant normal and zero-normal rejection', () => {
  // Volume is invariant under the slicing direction: a 4 x 6 x 8 box has
  // volume 192 whichever axis-aligned diagonal is used as the normal.
  const solid = CSG.cube({ radius: [2, 3, 4] });
  const polygonCount = solid.toPolygons().length;
  const profile = solid.createAreaProfile([1, 1, 1]);
  check(close(profile.volume(-100, 100), 192, 1e-6),
    'volume is independent of the slicing normal');

  check((() => {
    try {
      solid.createAreaProfile([0, 0, 0]);
      return false;
    } catch (error) {
      return true;
    }
  })(), 'a zero normal throws');

  check(solid.toPolygons().length === polygonCount,
    'creating a profile does not modify the solid');
});
