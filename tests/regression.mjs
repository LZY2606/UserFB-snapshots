// Regression tests for the rigid-body Hermite sampler added to quat2.
//
// Registration follows task_support/README.md: export a `cases` object whose
// required groups are body_twist, rigid_transform and boundaries. Every group
// receives check(condition, failureMessage) and only asserts real production
// results. Numerical references below are built independently (plain matrix
// increments and central differences), never by reusing the Hermite internals.

import * as mat4 from "../src/mat4.js";
import * as quat from "../src/quat.js";
import * as quat2 from "../src/quat2.js";
import * as vec3 from "../src/vec3.js";

const ZERO_TWIST = [0, 0, 0, 0, 0, 0];
const POSE_SENTINEL = [9, 8, 7, 6, 5, 4, 3, 2];
const TWIST_SENTINEL = [9, 8, 7, 6, 5, 4];
const VELOCITY_SENTINEL = [9, 8, 7];

function near(check, actual, expected, tolerance, message) {
  let ok = actual.length === expected.length;
  if (ok) {
    for (let i = 0; i < actual.length; i++) {
      if (
        !Number.isFinite(actual[i]) ||
        Math.abs(actual[i] - expected[i]) > tolerance
      ) {
        ok = false;
        break;
      }
    }
  }
  check(ok, `${message}: got [${Array.from(actual)}], want [${expected}]`);
}

// Independent column-major 3x3 / 4x4 rigid-transform helpers.
function matMul(a, b) {
  const out = new Array(16).fill(0);
  for (let c = 0; c < 4; c++) {
    for (let r = 0; r < 4; r++) {
      let sum = 0;
      for (let k = 0; k < 4; k++) sum += a[k * 4 + r] * b[c * 4 + k];
      out[c * 4 + r] = sum;
    }
  }
  return out;
}

function rigidInverse(m) {
  const R = [m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]];
  const t = [m[12], m[13], m[14]];
  const out = new Array(16).fill(0);
  out[0] = R[0]; out[1] = R[3]; out[2] = R[6];
  out[4] = R[1]; out[5] = R[4]; out[6] = R[7];
  out[8] = R[2]; out[9] = R[5]; out[10] = R[8];
  out[12] = -(R[0] * t[0] + R[1] * t[1] + R[2] * t[2]);
  out[13] = -(R[3] * t[0] + R[4] * t[1] + R[5] * t[2]);
  out[14] = -(R[6] * t[0] + R[7] * t[1] + R[8] * t[2]);
  out[15] = 1;
  return out;
}

function cross(a, b) {
  return [
    a[1] * b[2] - a[2] * b[1],
    a[2] * b[0] - a[0] * b[2],
    a[0] * b[1] - a[1] * b[0],
  ];
}

// Independent principal SE(3) logarithm of a column-major rigid matrix.
function se3Log(m) {
  const R = [m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]];
  const t = [m[12], m[13], m[14]];
  const cosAngle = Math.min(1, Math.max(-1, (R[0] + R[4] + R[8] - 1) / 2));
  const angle = Math.acos(cosAngle);
  // R - R^T = 2 sin(theta) [n], column-major unpacking.
  const svec = [R[5] - R[7], R[6] - R[2], R[1] - R[3]];
  let w;
  if (angle < 1e-9) {
    w = svec.map((x) => x * 0.5);
  } else {
    const scale = angle / (2 * Math.sin(angle));
    w = svec.map((x) => x * scale);
  }
  const beta =
    angle < 1e-9
      ? 1 / 12
      : (1 - angle / 2 / Math.tan(angle / 2)) / (angle * angle);
  const wt = cross(w, t);
  const wwt = cross(w, wt);
  return [
    w[0], w[1], w[2],
    t[0] - 0.5 * wt[0] + beta * wwt[0],
    t[1] - 0.5 * wt[1] + beta * wwt[1],
    t[2] - 0.5 * wt[2] + beta * wwt[2],
  ];
}

function poseMatrix(dualQuat) {
  return mat4.fromQuat2(mat4.create(), dualQuat);
}

// Body twist of a pose sampler at time t, from independent matrix increments:
// log(g(t)^-1 g(t +/- h)) / (2h).
function finiteDifferenceTwist(sampler, t, duration, step) {
  const g = poseMatrix(sampler(t));
  const gPlus = poseMatrix(sampler(Math.min(duration, t + step)));
  const gMinus = poseMatrix(sampler(Math.max(0, t - step)));
  const logPlus = se3Log(matMul(rigidInverse(g), gPlus));
  const logMinus = se3Log(matMul(rigidInverse(g), gMinus));
  return logPlus.map((x, i) => (x - logMinus[i]) / (2 * step));
}

function rotationOf(m) {
  return [m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]];
}

function rotate3(R, v) {
  return [
    R[0] * v[0] + R[3] * v[1] + R[6] * v[2],
    R[1] * v[0] + R[4] * v[1] + R[7] * v[2],
    R[2] * v[0] + R[5] * v[1] + R[8] * v[2],
  ];
}

function makeGeneralMotion() {
  const T = 1.5;
  const axisA = vec3.normalize(vec3.create(), [0.3, -0.7, 0.4]);
  const axisB = vec3.normalize(vec3.create(), [-0.2, 0.8, 0.5]);
  const q0 = quat2.fromRotationTranslation(
    quat2.create(),
    quat.setAxisAngle(quat.create(), axisA, 0.4),
    [2, -1, 0.5]
  );
  const q1 = quat2.fromRotationTranslation(
    quat2.create(),
    quat.setAxisAngle(quat.create(), axisB, 1.7),
    [-3, 4, 2]
  );
  const twistA = [0.6, -0.2, 0.9, 1.1, -0.4, 0.7];
  const twistB = [-0.5, 0.8, 0.3, 0.2, 1.3, -0.9];
  return {T, q0, q1, twistA, twistB};
}

export const cases = {
  // Endpoint and interior body twists, including a hand-derived pure
  // translation cubic and finite-difference verification of a general motion.
  async body_twist(check) {
    // --- Pure translation: hand-computed cubic in each translation channel.
    {
      const T = 2;
      const q0 = quat2.fromRotationTranslation(
        quat2.create(), [0, 0, 0, 1], [1, 2, 3]
      );
      const q1 = quat2.fromRotationTranslation(
        quat2.create(), [0, 0, 0, 1], [5, -2, 3]
      );
      const twistA = [0, 0, 0, 1, 1, 0];
      const twistB = [0, 0, 0, 0, -2, 1];
      const out = quat2.create();
      const twist = new Array(6);
      for (const time of [0, 0.25, 0.5, 1, 1.37, T]) {
        const u = time / T;
        const u2 = u * u;
        const u3 = u2 * u;
        const h10 = u3 - 2 * u2 + u;
        const h01 = -2 * u3 + 3 * u2;
        const h11 = u3 - u2;
        const h10d = 3 * u2 - 4 * u + 1;
        const h01d = -6 * u2 + 6 * u;
        const h11d = 3 * u2 - 2 * u;
        const expectedTranslation = [
          1 + h10 * T * 1 + h01 * 4 + h11 * T * 0,
          2 + h10 * T * 1 + h01 * -4 + h11 * T * -2,
          3 + h10 * T * 0 + h01 * 0 + h11 * T * 1,
        ];
        const expectedVelocity = [
          (h10d * T * 1 + h01d * 4 + h11d * T * 0) / T,
          (h10d * T * 1 + h01d * -4 + h11d * T * -2) / T,
          (h10d * T * 0 + h01d * 0 + h11d * T * 1) / T,
        ];
        const result = quat2.hermite(
          out, twist, q0, q1, twistA, twistB, T, time
        );
        check(result === out, "pure translation hermite must return out");
        near(
          check,
          quat2.getTranslation(vec3.create(), out),
          expectedTranslation,
          2e-6,
          `hand cubic translation at t=${time}`
        );
        near(check, twist.slice(0, 3), [0, 0, 0], 1e-9, "zero angular velocity");
        near(
          check, twist.slice(3), expectedVelocity, 2e-6,
          `hand cubic linear velocity at t=${time}`
        );
      }
    }

    // --- General non-coaxial rotation + translation.
    const {T, q0, q1, twistA, twistB} = makeGeneralMotion();
    const out = quat2.create();
    const twist = new Array(6);
    const sampler = (time) => {
      const pose = quat2.create();
      const velocity = new Array(6);
      const result = quat2.hermite(
        pose, velocity, q0, q1, twistA, twistB, T, time
      );
      check(result !== null, `sampler failed at t=${time}`);
      return pose;
    };

    // Endpoint twists must be reproduced exactly.
    check(
      quat2.hermite(out, twist, q0, q1, twistA, twistB, T, 0) !== null,
      "sample at t=0"
    );
    near(check, twist, twistA, 1e-9, "start body twist");
    check(
      quat2.hermite(out, twist, q0, q1, twistA, twistB, T, T) !== null,
      "sample at t=T"
    );
    near(check, twist, twistB, 1e-9, "end body twist");

    // Interior twists against independent central-difference matrix logs.
    for (const time of [0.1, 0.5, 0.75, 1.2]) {
      check(
        quat2.hermite(out, twist, q0, q1, twistA, twistB, T, time) !== null,
        `interior sample at t=${time}`
      );
      const reference = finiteDifferenceTwist(sampler, time, T, 1e-3);
      near(
        check, twist, reference, 2e-4,
        `finite-difference body twist at t=${time}`
      );
    }

    // Identical endpoint poses still produce a finite curve and close the loop.
    {
      const pose = quat2.create();
      const velocity = new Array(6);
      check(
        quat2.hermite(pose, velocity, q0, q0, twistA, twistB, T, T / 2)
          !== null,
        "identical endpoint poses sample"
      );
      check(
        velocity.every(Number.isFinite),
        "finite twist between identical poses"
      );
      check(
        quat2.hermite(pose, velocity, q0, q0, twistA, twistB, T, T) !== null,
        "identical poses close at t=T"
      );
      near(
        check, poseMatrix(pose), poseMatrix(q0), 2e-6,
        "identical endpoint poses return to start"
      );
    }
  },

  // Produced poses, unit dual quaternions, eccentric point world velocities,
  // sign/scale invariance, in-place aliasing and adjacent-segment continuity.
  async rigid_transform(check) {
    const {T, q0, q1, twistA, twistB} = makeGeneralMotion();
    const out = quat2.create();
    const twist = new Array(6);

    // Endpoints reproduce the exact poses, convertible back through mat4.
    check(quat2.hermite(out, twist, q0, q1, twistA, twistB, T, 0) !== null, "t=0");
    near(
      check, poseMatrix(out), poseMatrix(q0), 2e-6,
      "start pose via mat4.fromQuat2"
    );
    check(quat2.hermite(out, twist, q0, q1, twistA, twistB, T, T) !== null, "t=T");
    near(
      check, poseMatrix(out), poseMatrix(q1), 2e-6,
      "end pose via mat4.fromQuat2"
    );

    // Every sampled dual quaternion is a unit rigid transform: real part is a
    // unit quaternion and the resulting matrix is a proper rotation plus t.
    for (const time of [0, 0.3, 0.8, 1.4, T]) {
      check(
        quat2.hermite(out, twist, q0, q1, twistA, twistB, T, time) !== null,
        `unit pose sample at t=${time}`
      );
      const realNorm = Math.hypot(out[0], out[1], out[2], out[3]);
      check(Math.abs(realNorm - 1) < 1e-6, `unit real quaternion at t=${time}`);
      const m = poseMatrix(out);
      const R = rotationOf(m);
      const det =
        R[0] * (R[4] * R[8] - R[5] * R[7]) -
        R[3] * (R[1] * R[8] - R[2] * R[7]) +
        R[6] * (R[1] * R[5] - R[2] * R[4]);
      check(Math.abs(det - 1) < 1e-5, `proper rotation determinant at t=${time}`);
      check(m[3] === 0 && m[7] === 0 && m[11] === 0 && m[15] === 1,
        `rigid matrix homogeneous row at t=${time}`);
    }

    // Eccentric body-local point: world velocity R (omega x p + v), checked
    // against both the direct formula and central differences through the
    // actual sampled matrices.
    const point = [0.7, -1.2, 0.9];
    const sampler = (time) => {
      const pose = quat2.create();
      const velocity = new Array(6);
      quat2.hermite(pose, velocity, q0, q1, twistA, twistB, T, time);
      return pose;
    };
    for (const time of [0.2, 0.9, 1.4]) {
      check(
        quat2.hermite(out, twist, q0, q1, twistA, twistB, T, time) !== null,
        `point velocity sample at t=${time}`
      );
      const worldVelocity = quat2.pointVelocity(
        vec3.create(), out, twist, point
      );
      check(worldVelocity !== null, `point velocity at t=${time}`);

      const m = poseMatrix(out);
      const R = rotationOf(m);
      const omega = twist.slice(0, 3);
      const v = twist.slice(3);
      const direct = rotate3(R, [
        cross(omega, point)[0] + v[0],
        cross(omega, point)[1] + v[1],
        cross(omega, point)[2] + v[2],
      ]);
      near(
        check, worldVelocity, direct, 2e-6,
        `direct R(omega x p + v) at t=${time}`
      );

      const step = 1e-3;
      const worldPoint = (sampleTime) => {
        const mm = poseMatrix(sampler(sampleTime));
        const rr = rotationOf(mm);
        const rotated = rotate3(rr, point);
        return [
          rotated[0] + mm[12],
          rotated[1] + mm[13],
          rotated[2] + mm[14],
        ];
      };
      const plus = worldPoint(Math.min(T, time + step));
      const minus = worldPoint(Math.max(0, time - step));
      const finiteDifference = plus.map((x, i) => (x - minus[i]) / (2 * step));
      near(
        check, worldVelocity, finiteDifference, 2e-4,
        `finite-difference point velocity at t=${time}`
      );
    }

    // Global sign flips and finite nonzero scales must give the same transform.
    {
      const reference = quat2.hermite(
        quat2.create(), new Array(6), q0, q1, twistA, twistB, T, 0.47
      );
      check(reference !== null, "reference sign/scale sample");
      const referenceMatrix = poseMatrix(reference);
      for (const scale of [-1, 3.5, -2.25]) {
        const scaledA = q0.map((x) => x * scale);
        const scaledB = q1.map((x) => x * Math.abs(scale));
        const pose = quat2.create();
        const velocity = new Array(6);
        check(
          quat2.hermite(
            pose, velocity, scaledA, scaledB, twistA, twistB, T, 0.47
          ) !== null,
          `scaled input sample scale=${scale}`
        );
        near(
          check, poseMatrix(pose), referenceMatrix, 2e-6,
          `sign/scale invariance scale=${scale}`
        );
      }
    }

    // Output array may alias either input pose array.
    {
      const reference = quat2.hermite(
        quat2.create(), new Array(6), q0, q1, twistA, twistB, T, 0.63
      );
      const aliasA = quat2.clone(q0);
      const velocity = new Array(6);
      check(
        quat2.hermite(aliasA, velocity, aliasA, q1, twistA, twistB, T, 0.63)
          === aliasA,
        "aliased first pose returns out"
      );
      near(
        check, poseMatrix(aliasA), poseMatrix(reference), 2e-6,
        "aliased first pose result"
      );
      const aliasB = quat2.clone(q1);
      check(
        quat2.hermite(aliasB, velocity, q0, aliasB, twistA, twistB, T, 0.63)
          === aliasB,
        "aliased second pose returns out"
      );
      near(
        check, poseMatrix(aliasB), poseMatrix(reference), 2e-6,
        "aliased second pose result"
      );
    }

    // Two adjacent segments sharing an endpoint pose and twist join smoothly.
    {
      const duration = 1;
      const qBefore = quat2.fromRotationTranslation(
        quat2.create(),
        quat.setAxisAngle(quat.create(), [1, 0, 0], 0.3),
        [0, 0, 0]
      );
      const qMiddle = quat2.fromRotationTranslation(
        quat2.create(),
        quat.setAxisAngle(quat.create(), [0.2, 0.9, 0.3], 1.0),
        [3, 0, -2]
      );
      const qAfter = quat2.fromRotationTranslation(
        quat2.create(),
        quat.setAxisAngle(quat.create(), [0, 1, 0], 1.6),
        [6, 4, 1]
      );
      const startTwist = [0.1, 0.2, 0.3, 0.4, 0.5, 0.6];
      const sharedTwist = [0.55, -0.35, 0.25, 0.9, -0.6, 1.2];
      const endTwist = [-0.2, 0.7, 0.1, 1.1, 0.2, -0.4];
      const poseA = quat2.create();
      const twistAOut = new Array(6);
      const poseB = quat2.create();
      const twistBOut = new Array(6);
      check(
        quat2.hermite(
          poseA, twistAOut, qBefore, qMiddle, startTwist, sharedTwist,
          duration, duration
        ) !== null,
        "first segment reaches junction"
      );
      check(
        quat2.hermite(
          poseB, twistBOut, qMiddle, qAfter, sharedTwist, endTwist,
          duration, 0
        ) !== null,
        "second segment leaves junction"
      );
      near(
        check, poseMatrix(poseA), poseMatrix(poseB), 2e-6,
        "junction pose continuity"
      );
      near(check, twistAOut, twistBOut, 1e-9, "junction twist continuity");
      near(
        check, twistAOut, sharedTwist, 1e-9,
        "junction reproduces shared twist"
      );
      const point = [1.5, -0.7, 2.1];
      const velocityA = quat2.pointVelocity(
        vec3.create(), poseA, twistAOut, point
      );
      const velocityB = quat2.pointVelocity(
        vec3.create(), poseB, twistBOut, point
      );
      check(velocityA !== null && velocityB !== null, "junction point velocities");
      near(
        check, velocityA, velocityB, 2e-6,
        "junction eccentric point velocity continuity"
      );
    }
  },

  // Branch selection, degenerate inputs and failure contracts: every rejected
  // call returns null and leaves its output arrays untouched.
  async boundaries(check) {
    const base = quat2.fromRotationTranslation(
      quat2.create(), [0, 0, 0, 1], [1, 1, 1]
    );
    const zRotation = (angle) =>
      quat2.fromRotationTranslation(
        quat2.create(),
        quat.setAxisAngle(quat.create(), [0, 0, 1], angle),
        [1, 1, 1]
      );
    const good = [0.1, 0.2, 0.3, 0.4, 0.5, 0.6];
    const pose = quat2.create();
    const twist = new Array(6);

    // Boundary times are accepted.
    check(
      quat2.hermite(pose, twist, base, zRotation(0.7), good, good, 1, 0)
        !== null,
      "t=0 accepted"
    );
    check(
      quat2.hermite(pose, twist, base, zRotation(0.7), good, good, 1, 1)
        !== null,
      "t=duration accepted"
    );

    // Relative rotation farther than 1e-10 from pi still computes.
    check(
      quat2.hermite(
        pose, twist, base, zRotation(Math.PI - 1e-7), good, good, 1, 0.5
      ) !== null,
      "rotation pi - 1e-7 is computable"
    );
    check(twist.every(Number.isFinite), "finite twist near pi");

    // Within 1e-10 of pi (and exactly pi) the principal branch is not unique.
    for (const angle of [Math.PI - 1e-12, Math.PI]) {
      pose.set(POSE_SENTINEL);
      for (let i = 0; i < 6; i++) twist[i] = TWIST_SENTINEL[i];
      check(
        quat2.hermite(
          pose, twist, base, zRotation(angle), ZERO_TWIST, ZERO_TWIST, 1, 0.5
        ) === null,
        `non-unique branch rejected at angle pi${angle === Math.PI ? "" : " - 1e-12"}`
      );
      near(
        check, Array.from(pose), POSE_SENTINEL, 0,
        "pose output preserved on near-pi rejection"
      );
      near(
        check, twist, TWIST_SENTINEL, 0,
        "twist output preserved on near-pi rejection"
      );
    }

    // Very small relative rotation must not lose the translation component.
    {
      const tiny = 1e-9;
      const tinyPose = quat2.fromRotationTranslation(
        quat2.create(),
        [tiny, 0, 0, Math.sqrt(1 - tiny * tiny)],
        [3, -2, 5]
      );
      check(
        quat2.hermite(
          pose, twist,
          quat2.fromTranslation(quat2.create(), [0, 0, 0]),
          tinyPose,
          [0, 0, 0, 1, 0, 0], [0, 0, 0, 0, 1, 0],
          1, 0.5
        ) !== null,
        "near-zero rotation samples"
      );
      // h10(0.5)=0.125, h01(0.5)=0.5, h11(0.5)=-0.125 with L=(3,-2,5).
      near(
        check,
        quat2.getTranslation(vec3.create(), pose),
        [0.125 + 1.5, -1 - 0.125, 2.5],
        1e-7,
        "translation retained for near-zero rotation"
      );
    }

    // Invalid arguments fail and preserve outputs.
    const q0 = quat2.fromTranslation(quat2.create(), [0, 0, 0]);
    const q1 = quat2.fromTranslation(quat2.create(), [1, 1, 1]);
    const expectFailure = (label, args) => {
      pose.set(POSE_SENTINEL);
      for (let i = 0; i < 6; i++) twist[i] = TWIST_SENTINEL[i];
      check(quat2.hermite(...args) === null, `failure expected: ${label}`);
      near(
        check, Array.from(pose), POSE_SENTINEL, 0,
        `pose preserved: ${label}`
      );
      near(
        check, twist, TWIST_SENTINEL, 0,
        `twist preserved: ${label}`
      );
    };
    expectFailure("NaN in pose", [
      pose, twist, q0.map((x, i) => (i === 3 ? NaN : x)), q1, good, good, 1, 0.5,
    ]);
    expectFailure("Infinity in pose", [
      pose, twist, q0.map((x) => Infinity), q1, good, good, 1, 0.5,
    ]);
    expectFailure("zero real part", [
      pose, twist, [0, 0, 0, 0, 1, 2, 3, 4], q1, good, good, 1, 0.5,
    ]);
    expectFailure("NaN in twist", [
      pose, twist, q0, q1, good.map((x) => NaN), good, 1, 0.5,
    ]);
    expectFailure("zero duration", [
      pose, twist, q0, q1, good, good, 0, 0.5,
    ]);
    expectFailure("negative duration", [
      pose, twist, q0, q1, good, good, -1, 0.5,
    ]);
    expectFailure("NaN duration", [
      pose, twist, q0, q1, good, good, NaN, 0.5,
    ]);
    expectFailure("time below zero", [
      pose, twist, q0, q1, good, good, 1, -1e-12,
    ]);
    expectFailure("time above duration", [
      pose, twist, q0, q1, good, good, 1, 1.0001,
    ]);
    expectFailure("NaN time", [
      pose, twist, q0, q1, good, good, 1, NaN,
    ]);

    // pointVelocity failure contract.
    const velocity = vec3.fromValues(
      VELOCITY_SENTINEL[0], VELOCITY_SENTINEL[1], VELOCITY_SENTINEL[2]
    );
    check(
      quat2.pointVelocity(
        velocity, [0, 0, 0, 0, 1, 2, 3, 4], good, [1, 2, 3]
      ) === null,
      "pointVelocity rejects zero real part"
    );
    near(
      check, Array.from(velocity), VELOCITY_SENTINEL, 0,
      "point velocity output preserved on bad pose"
    );
    check(
      quat2.pointVelocity(velocity, q0, good, [1, NaN, 3]) === null,
      "pointVelocity rejects non-finite point"
    );
    near(
      check, Array.from(velocity), VELOCITY_SENTINEL, 0,
      "point velocity output preserved on bad point"
    );
  },
};
