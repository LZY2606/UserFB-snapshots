// Regression tests for the rigid-body Hermite sampler added to quat2.
//
// Registration follows task_support/README.md: export `cases` with the three
// required groups. Every group receives a `check(condition, message)` assert
// and runs in its own Node process. Numerical cross-checks use an independent
// double-precision SE(3) matrix reference (Rodrigues + matrix log) rather than
// the production code path, plus central differences through real matrices.
import * as quat2 from "../src/quat2.js";
import * as mat4 from "../src/mat4.js";
import * as vec3 from "../src/vec3.js";
import * as quat from "../src/quat.js";

const {
  rigidHermite,
  rigidPointVelocity,
  fromRotationTranslation,
  normalize,
  multiply,
  conjugate,
  getTranslation,
  lerp,
  create,
} = quat2;

const v3 = (x = 0, y = 0, z = 0) => [x, y, z];
const dq = (q, t) =>
  fromRotationTranslation([0, 0, 0, 1, 0, 0, 0, 0], q, t);

// --------------------------------------------------------------------------
// Independent double-precision SE(3) reference (plain row-major 3x3 arrays).
// --------------------------------------------------------------------------
function qToR(q) {
  const [x, y, z, w] = q;
  const x2 = x + x, y2 = y + y, z2 = z + z;
  const xx = x * x2, xy = x * y2, xz = x * z2;
  const yy = y * y2, yz = y * z2, zz = z * z2;
  const wx = w * x2, wy = w * y2, wz = w * z2;
  return [
    [1 - (yy + zz), xy - wz, xz + wy],
    [xy + wz, 1 - (xx + zz), yz - wx],
    [xz - wy, yz + wx, 1 - (xx + yy)],
  ];
}
function qMul(a, b) {
  return [
    a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
    a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
    a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
    a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
  ];
}
// Rigid transform (R, t) represented by a normalized dual quaternion.
function dqToRT(g) {
  const r = [g[0], g[1], g[2], g[3]];
  const rn = Math.hypot(r[0], r[1], r[2], r[3]);
  for (let i = 0; i < 4; i++) r[i] /= rn;
  const d = [g[4], g[5], g[6], g[7]];
  const conj = [-r[0], -r[1], -r[2], r[3]];
  const qt = qMul(d, conj); // translation = 2 * vector part of d * r*
  return { R: qToR(r), t: [2 * qt[0], 2 * qt[1], 2 * qt[2]] };
}
function mm(A, B) {
  const R = [[0, 0, 0], [0, 0, 0], [0, 0, 0]];
  for (let i = 0; i < 3; i++)
    for (let j = 0; j < 3; j++)
      for (let k = 0; k < 3; k++) R[i][j] += A[i][k] * B[k][j];
  return R;
}
function mT(A) {
  return [[A[0][0], A[1][0], A[2][0]], [A[0][1], A[1][1], A[2][1]], [A[0][2], A[1][2], A[2][2]]];
}
function mv(A, x) {
  return [
    A[0][0] * x[0] + A[0][1] * x[1] + A[0][2] * x[2],
    A[1][0] * x[0] + A[1][1] * x[1] + A[1][2] * x[2],
    A[2][0] * x[0] + A[2][1] * x[1] + A[2][2] * x[2],
  ];
}
function vadd(a, b) { return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]; }
function vsub(a, b) { return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]; }
function skew(a) {
  return [[0, -a[2], a[1]], [a[2], 0, -a[0]], [-a[1], a[0], 0]];
}
function inv3(A) {
  const [a, b, c] = A[0], [d, e, f] = A[1], [g, h, i] = A[2];
  const det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  return [
    [e * i - f * h, c * h - b * i, b * f - c * e],
    [f * g - d * i, a * i - c * g, c * d - a * f],
    [d * h - e * g, b * g - a * h, a * e - b * d],
  ].map((row) => row.map((x) => x / det));
}
// SO(3) left Jacobian J_l(w), with a Taylor branch at zero rotation.
function jlSO3(w) {
  const theta = Math.hypot(w[0], w[1], w[2]);
  const S = skew(w), S2 = mm(S, S);
  const I = [[1, 0, 0], [0, 1, 0], [0, 0, 1]];
  let a, b;
  if (theta < 1e-8) {
    a = 0.5 - (theta * theta) / 24;
    b = 1 / 6 - (theta * theta) / 120;
  } else {
    a = (1 - Math.cos(theta)) / (theta * theta);
    b = (theta - Math.sin(theta)) / theta ** 3;
  }
  return [
    [
      I[0][0] + a * S[0][0] + b * S2[0][0],
      I[0][1] + a * S[0][1] + b * S2[0][1],
      I[0][2] + a * S[0][2] + b * S2[0][2],
    ],
    [
      I[1][0] + a * S[1][0] + b * S2[1][0],
      I[1][1] + a * S[1][1] + b * S2[1][1],
      I[1][2] + a * S[1][2] + b * S2[1][2],
    ],
    [
      I[2][0] + a * S[2][0] + b * S2[2][0],
      I[2][1] + a * S[2][1] + b * S2[2][1],
      I[2][2] + a * S[2][2] + b * S2[2][2],
    ],
  ];
}
// Principal SE(3) logarithm of a transform (R, t): returns twist (w, v).
function logSE3(R, t) {
  const cosA = Math.min(1, Math.max(-1, (R[0][0] + R[1][1] + R[2][2] - 1) / 2));
  const angle = Math.acos(cosA);
  let w = [0, 0, 0];
  if (angle > 1e-9) {
    const s = 2 * Math.sin(angle);
    w = [
      ((R[2][1] - R[1][2]) / s) * angle,
      ((R[0][2] - R[2][0]) / s) * angle,
      ((R[1][0] - R[0][1]) / s) * angle,
    ];
  }
  const v = mv(inv3(jlSO3(w)), t);
  return { w, v };
}
// Body twist of the motion g0 -> g1 over dt seconds, via g0^-1 g1 and log.
function relativeBodyTwist(rt0, rt1, dt) {
  const Rrel = mm(mT(rt0.R), rt1.R);
  const trel = mv(mT(rt0.R), vsub(rt1.t, rt0.t));
  const L = logSE3(Rrel, trel);
  return { w: L.w.map((x) => x / dt), v: L.v.map((x) => x / dt) };
}
function approx(a, b, tol = 1e-8) {
  return Math.abs(a - b) <= tol * Math.max(1, Math.abs(a), Math.abs(b));
}
function checkVec(check, actual, expected, tol, label) {
  for (let i = 0; i < expected.length; i++) {
    check(approx(actual[i], expected[i], tol), `${label}[${i}] got ${actual[i]} want ${expected[i]}`);
  }
}

// Shared non-coaxial rigid-body scenario: rotations about different axes plus
// translation, with distinct entry/exit body twists.
function scenario() {
  const qA = quat.fromEuler([0, 0, 0, 1], 0.35, -0.6, 0.8);
  const qB = quat.fromEuler([0, 0, 0, 1], 1.1, 0.4, -0.9);
  return {
    A: dq(qA, [0.7, -1.2, 0.4]),
    B: dq(qB, [2.3, 0.9, -1.7]),
    W0: [0.4, -0.9, 0.55], V0: [1.1, 0.2, -0.7],
    W1: [-0.3, 0.8, 0.6], V1: [0.5, -1.3, 0.9],
    T: 1.6,
  };
}
function sample(A, B, W0, V0, W1, V1, T, t) {
  const pose = [0, 0, 0, 1, 0, 0, 0, 0];
  const ow = v3(), ov = v3();
  const r = rigidHermite(pose, ow, ov, A, B, W0, V0, W1, V1, T, t);
  return { pose, ow, ov, r };
}

// --------------------------------------------------------------------------
// Group 1: body twist correctness.
// --------------------------------------------------------------------------
async function body_twist(check) {
  // Pure translation: the six-dimensional curve reduces to a hand-computed
  // cubic Hermite in the translation column, twist is its plain derivative.
  const g0 = dq([0, 0, 0, 1], v3());
  const g1 = dq([0, 0, 0, 1], [4, 0, 0]);
  const t0W = v3(), t0V = [1, 0.5, 0], t1W = v3(), t1V = [0, -1, 0];
  const dur = 2;
  const hRef = (u, p0, p1, m0, m1) => {
    const u2 = u * u, u3 = u2 * u;
    return (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 +
      (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
  };
  const dhRef = (u, p0, p1, m0, m1) => {
    const u2 = u * u;
    return (6 * u2 - 6 * u) * p0 + (3 * u2 - 4 * u + 1) * m0 +
      (-6 * u2 + 6 * u) * p1 + (3 * u2 - 2 * u) * m1;
  };
  for (const u of [0, 0.27, 0.5, 0.733, 1]) {
    const s = sample(g0, g1, t0W, t0V, t1W, t1V, dur, u * dur);
    check(s.r === s.pose, "pure translation returns out pose");
    const tr = getTranslation(v3(), s.pose);
    checkVec(check, tr, [
      hRef(u, 0, 4, dur * t0V[0], dur * t1V[0]),
      hRef(u, 0, 0, dur * t0V[1], dur * t1V[1]),
      0,
    ], 1e-9, `hand-cubic translation u=${u}`);
    checkVec(check, s.ow, v3(), 1e-10, `pure translation omega stays zero u=${u}`);
    checkVec(check, s.ov, [
      dhRef(u, 0, 4, dur * t0V[0], dur * t1V[0]) / dur,
      dhRef(u, 0, 0, dur * t0V[1], dur * t1V[1]) / dur,
      0,
    ], 1e-9, `hand-cubic linear velocity u=${u}`);
  }

  // Non-coaxial rotation + translation: exact endpoint twists and central
  // differences through independent matrix increments in the interior.
  const { A, B, W0, V0, W1, V1, T } = scenario();
  const s0 = sample(A, B, W0, V0, W1, V1, T, 0);
  const s1 = sample(A, B, W0, V0, W1, V1, T, T);
  checkVec(check, s0.ow, W0, 1e-10, "endpoint angular velocity 0");
  checkVec(check, s0.ov, V0, 1e-10, "endpoint linear velocity 0");
  checkVec(check, s1.ow, W1, 1e-10, "endpoint angular velocity 1");
  checkVec(check, s1.ov, V1, 1e-10, "endpoint linear velocity 1");

  const h = 1e-6;
  for (const t of [0.2, 0.8, 1.2]) {
    const lo = sample(A, B, W0, V0, W1, V1, T, t - h);
    const mid = sample(A, B, W0, V0, W1, V1, T, t);
    const hi = sample(A, B, W0, V0, W1, V1, T, t + h);
    const rtLo = dqToRT(lo.pose), rtMid = dqToRT(mid.pose), rtHi = dqToRT(hi.pose);
    const stepA = relativeBodyTwist(rtLo, rtMid, h);
    const stepB = relativeBodyTwist(rtMid, rtHi, h);
    const fdW = stepA.w.map((x, i) => (x + stepB.w[i]) / 2);
    const fdV = stepA.v.map((x, i) => (x + stepB.v[i]) / 2);
    checkVec(check, mid.ow, fdW, 1e-5, `central-difference omega t=${t}`);
    checkVec(check, mid.ov, fdV, 1e-5, `central-difference v t=${t}`);
  }

  // Two adjacent segments sharing the junction pose B and twist (W1, V1):
  // sampled velocities and poses must meet smoothly across the boundary.
  const qC = quat.fromEuler([0, 0, 0, 1], -0.5, 1.3, 0.2);
  const C = dq(qC, [-1.4, 2.1, 0.6]);
  const W2 = [0.2, 0.1, -0.4], V2 = [-0.8, 0.6, 1.2];
  const eps = 1e-5;
  const left = sample(A, B, W0, V0, W1, V1, T, T - eps);
  const right = sample(B, C, W1, V1, W2, V2, T, eps);
  checkVec(check, left.ow, right.ow, 1e-4, "junction angular velocity continuity");
  checkVec(check, left.ov, right.ov, 1e-4, "junction linear velocity continuity");
  const atJunctionLeft = sample(A, B, W0, V0, W1, V1, T, T);
  const atJunctionRight = sample(B, C, W1, V1, W2, V2, T, 0);
  checkVec(check, atJunctionLeft.ow, W1, 1e-10, "junction W1 from left");
  checkVec(check, atJunctionRight.ow, W1, 1e-10, "junction W1 from right");
  checkVec(check, atJunctionLeft.ov, V1, 1e-10, "junction V1 from left");
  checkVec(check, atJunctionRight.ov, V1, 1e-10, "junction V1 from right");
}

// --------------------------------------------------------------------------
// Group 2: rigid transforms, eccentric points and representation invariance.
// --------------------------------------------------------------------------
async function rigid_transform(check) {
  const { A, B, W0, V0, W1, V1, T } = scenario();

  // Endpoint poses come back as the original rigid transforms and are directly
  // consumable by the existing mat4.fromQuat2 API.
  const s0 = sample(A, B, W0, V0, W1, V1, T, 0);
  const s1 = sample(A, B, W0, V0, W1, V1, T, T);
  for (const [got, src, label] of [[s0.pose, A, "g0"], [s1.pose, B, "g1"]]) {
    const mGot = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], got);
    const mSrc = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], src);
    for (let i = 0; i < 16; i++) {
      check(approx(mGot[i], mSrc[i], 1e-6), `${label} matrix element ${i}`);
    }
  }

  // Every sampled result is a unit dual quaternion (real unit norm, real/dual
  // orthogonal) and round-trips through mat4.fromQuat2.
  for (const t of [0.1, 0.55, 1.0, 1.45]) {
    const s = sample(A, B, W0, V0, W1, V1, T, t);
    const realNorm = Math.hypot(s.pose[0], s.pose[1], s.pose[2], s.pose[3]);
    check(approx(realNorm, 1, 1e-12), `unit real quaternion t=${t}`);
    const orth = s.pose[0] * s.pose[4] + s.pose[1] * s.pose[5] +
      s.pose[2] * s.pose[6] + s.pose[3] * s.pose[7];
    check(Math.abs(orth) < 1e-11, `dual/real orthogonality t=${t}`);
    const m = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], s.pose);
    check(m.every((x) => Number.isFinite(x)) && m[15] === 1, `fromQuat2 consumes pose t=${t}`);
  }

  // Eccentric local point: world velocity R(omega x p + v) must equal the
  // central difference of the point's world position through actual matrices.
  const t = 0.7, p = [0.3, -0.5, 0.8], h = 1e-6;
  const mid = sample(A, B, W0, V0, W1, V1, T, t);
  const worldV = rigidPointVelocity(v3(), mid.pose, mid.ow, mid.ov, p);
  check(worldV !== null, "point velocity returns a result");
  const worldPoint = (tt) => {
    const s = sample(A, B, W0, V0, W1, V1, T, tt);
    const rt = dqToRT(s.pose);
    return vadd(mv(rt.R, p), rt.t);
  };
  const wpLo = worldPoint(t - h), wpHi = worldPoint(t + h);
  const fd = wpLo.map((x, i) => (wpHi[i] - x) / (2 * h));
  checkVec(check, worldV, fd, 1e-5, "eccentric point world velocity vs central difference");
  // And against the explicit formula independently evaluated.
  const local = vadd(vec3.cross(v3(), mid.ow, p), mid.ov);
  const formula = vec3.transformQuat(
    v3(), local, [mid.pose[0], mid.pose[1], mid.pose[2], mid.pose[3]]
  );
  checkVec(check, worldV, formula, 1e-11, "point velocity equals R(omega x p + v)");

  // Antipodal sign flip and finite nonzero scaling encode the same rigid body
  // and must produce identical poses and twists.
  const ref = sample(A, B, W0, V0, W1, V1, T, 0.63);
  const equiv = sample(
    A.map((x) => -x), B.map((x) => 3.7 * x), W0, V0, W1, V1, T, 0.63
  );
  const mRef = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], ref.pose);
  const mEquiv = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], equiv.pose);
  for (let i = 0; i < 16; i++) {
    check(approx(mRef[i], mEquiv[i], 1e-9), `sign/scale invariance matrix element ${i}`);
  }
  checkVec(check, equiv.ow, ref.ow, 1e-10, "sign/scale invariance omega");
  checkVec(check, equiv.ov, ref.ov, 1e-10, "sign/scale invariance v");

  // Zero / near-zero relative rotation must not lose the translation.
  const C = dq([0, 0, 0, 1], v3());
  const D0 = dq([0, 0, 0, 1], [1, 2, 3]);
  const half = sample(C, D0, v3(), v3(), v3(), v3(), 1, 0.5);
  check(half.r !== null, "zero-rotation segment samples");
  checkVec(check, getTranslation(v3(), half.pose), [0.5, 1, 1.5], 1e-9,
    "zero rotation preserves translation at midpoint");
  const tiny = 1e-9;
  const D1 = dq(quat.setAxisAngle([0, 0, 0, 1], [0, 0, 1], tiny), [1, 2, 3]);
  const end = sample(C, D1, v3(), v3(), v3(), v3(), 1, 1);
  check(end.r !== null, "near-zero rotation segment samples");
  checkVec(check, getTranslation(v3(), end.pose), [1, 2, 3], 1e-9,
    "near-zero rotation preserves endpoint translation");
}

// --------------------------------------------------------------------------
// Group 3: boundaries, failures, output preservation and old API.
// --------------------------------------------------------------------------
async function boundaries(check) {
  const { A, B, W0, V0, W1, V1, T } = scenario();

  // Near pi: within 1e-10 rad there is no unique principal branch; farther
  // away it still computes.
  const E = dq([0, 0, 0, 1], v3());
  const nearWork = dq(
    quat.setAxisAngle([0, 0, 0, 1], [0, 1, 0], Math.PI - 1e-8), [1, 0, 0]
  );
  check(
    rigidHermite([0, 0, 0, 1, 0, 0, 0, 0], v3(), v3(), E, nearWork,
      v3(), v3(), v3(), v3(), 1, 0.5) !== null,
    "rotation 1e-8 rad from pi still samples"
  );
  for (const delta of [5e-11, 9.999e-11]) {
    const G = dq(
      quat.setAxisAngle([0, 0, 0, 1], [0, 1, 0], Math.PI - delta), [1, 0, 0]
    );
    check(
      rigidHermite([0, 0, 0, 1, 0, 0, 0, 0], v3(), v3(), E, G,
        v3(), v3(), v3(), v3(), 1, 0.5) === null,
      `rotation ${delta} rad inside pi tolerance is rejected`
    );
  }

  // Failed calls return null and leave every output array exactly untouched.
  const sentinelPose = [1, 2, 3, 4, 5, 6, 7, 8];
  const sentinelW = [9, 9, 9], sentinelV = [8, 8, 8];
  const untouched = (label) => {
    check(sentinelPose.join() === "1,2,3,4,5,6,7,8", `${label} preserves pose output`);
    check(sentinelW.join() === "9,9,9" && sentinelV.join() === "8,8,8",
      `${label} preserves twist outputs`);
  };
  const failCases = [
    ["non-finite time", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, NaN]],
    ["infinite duration", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, Infinity, 0.5]],
    ["zero duration", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, 0, 0.5]],
    ["negative duration", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, -2, 0.5]],
    ["time above interval", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, T + 1e-9]],
    ["time below zero", [sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, -1e-9]],
    ["zero real quaternion", [sentinelPose, sentinelW, sentinelV, [0, 0, 0, 0, 0.1, 0.2, 0.3, 0], B, W0, V0, W1, V1, T, 0.5]],
    ["non-finite twist", [sentinelPose, sentinelW, sentinelV, A, B, [NaN, 0, 0], V0, W1, V1, T, 0.5]],
    ["non-finite pose component", [sentinelPose, sentinelW, sentinelV, A, [0, 0, 0, 1, NaN, 0, 0, 0], W0, V0, W1, V1, T, 0.5]],
    ["null output", [null, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, 0.5]],
  ];
  for (const [label, args] of failCases) {
    check(rigidHermite(...args) === null, `${label} fails`);
    if (label !== "null output") untouched(label);
  }
  // Boundary times themselves are accepted.
  check(rigidHermite(sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, 0) !== null,
    "t = 0 accepted");
  check(rigidHermite(sentinelPose, sentinelW, sentinelV, A, B, W0, V0, W1, V1, T, T) !== null,
    "t = duration accepted");

  // Output pose aliasing an input pose must still give the correct transform.
  const aliased = [...A];
  const r = rigidHermite(aliased, v3(), v3(), aliased, B, W0, V0, W1, V1, T, 0.41);
  check(r === aliased, "aliased pose output is returned");
  const ref = sample(A, B, W0, V0, W1, V1, T, 0.41);
  const mAlias = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], aliased);
  const mRef = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], ref.pose);
  for (let i = 0; i < 16; i++) {
    check(approx(mAlias[i], mRef[i], 1e-9), `aliased output matrix element ${i}`);
  }

  // rigidPointVelocity rejects bad input and preserves its output array.
  const good = sample(A, B, W0, V0, W1, V1, T, 0.5);
  const pvOut = [7, 7, 7];
  check(rigidPointVelocity(pvOut, good.pose, good.ow, good.ov, [NaN, 0, 0]) === null,
    "point velocity rejects NaN point");
  check(pvOut.join() === "7,7,7", "point velocity failure preserves output");
  check(rigidPointVelocity(pvOut, [0, 0, 0, 0, 0, 0, 0, NaN], good.ow, good.ov, [1, 2, 3]) === null,
    "point velocity rejects NaN pose");
  check(rigidPointVelocity(pvOut, good.pose, [Infinity, 0, 0], good.ov, [1, 2, 3]) === null,
    "point velocity rejects infinite twist");
  check(rigidPointVelocity(null, good.pose, good.ow, good.ov, [1, 2, 3]) === null,
    "point velocity rejects null output");

  // The pre-existing quat2 API keeps working unchanged.
  const legacy = normalize(create(), multiply(create(), A, B));
  check(legacy.length === 8 && legacy.every((x) => Number.isFinite(x)),
    "legacy normalize/multiply still work");
  const legacyMat = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], legacy);
  const lerped = lerp(create(), A, B, 0.5);
  normalize(lerped, lerped);
  const lerpedMat = mat4.fromQuat2([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], lerped);
  check(lerpedMat.every((x) => Number.isFinite(x)), "legacy lerp+normalize still works");
  // A whole dual quaternion sign flip leaves the encoded transform unchanged.
  const flipped = mat4.fromQuat2(
    [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    legacy.map((x) => -x)
  );
  for (let i = 0; i < 16; i++) {
    check(approx(flipped[i], legacyMat[i], 1e-9), `antipodal legacy transform element ${i}`);
  }
}

export const cases = { body_twist, rigid_transform, boundaries };
