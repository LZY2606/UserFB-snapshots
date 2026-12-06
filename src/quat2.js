import * as glMatrix from "./common.js";
import * as quat from "./quat.js";
import * as mat4 from "./mat4.js";

/**
 * Dual Quaternion<br>
 * Format: [real, dual]<br>
 * Quaternion format: XYZW<br>
 * Make sure to have normalized dual quaternions, otherwise the functions may not work as intended.<br>
 * @module quat2
 */

/**
 * Creates a new identity dual quat
 *
 * @returns {quat2} a new dual quaternion [real -> rotation, dual -> translation]
 */
export function create() {
  let dq = new glMatrix.ARRAY_TYPE(8);
  if (glMatrix.ARRAY_TYPE != Float32Array) {
    dq[0] = 0;
    dq[1] = 0;
    dq[2] = 0;
    dq[4] = 0;
    dq[5] = 0;
    dq[6] = 0;
    dq[7] = 0;
  }
  dq[3] = 1;
  return dq;
}

/**
 * Creates a new quat initialized with values from an existing quaternion
 *
 * @param {ReadonlyQuat2} a dual quaternion to clone
 * @returns {quat2} new dual quaternion
 * @function
 */
export function clone(a) {
  let dq = new glMatrix.ARRAY_TYPE(8);
  dq[0] = a[0];
  dq[1] = a[1];
  dq[2] = a[2];
  dq[3] = a[3];
  dq[4] = a[4];
  dq[5] = a[5];
  dq[6] = a[6];
  dq[7] = a[7];
  return dq;
}

/**
 * Creates a new dual quat initialized with the given values
 *
 * @param {Number} x1 X component
 * @param {Number} y1 Y component
 * @param {Number} z1 Z component
 * @param {Number} w1 W component
 * @param {Number} x2 X component
 * @param {Number} y2 Y component
 * @param {Number} z2 Z component
 * @param {Number} w2 W component
 * @returns {quat2} new dual quaternion
 * @function
 */
export function fromValues(x1, y1, z1, w1, x2, y2, z2, w2) {
  let dq = new glMatrix.ARRAY_TYPE(8);
  dq[0] = x1;
  dq[1] = y1;
  dq[2] = z1;
  dq[3] = w1;
  dq[4] = x2;
  dq[5] = y2;
  dq[6] = z2;
  dq[7] = w2;
  return dq;
}

/**
 * Creates a new dual quat from the given values (quat and translation)
 *
 * @param {Number} x1 X component
 * @param {Number} y1 Y component
 * @param {Number} z1 Z component
 * @param {Number} w1 W component
 * @param {Number} x2 X component (translation)
 * @param {Number} y2 Y component (translation)
 * @param {Number} z2 Z component (translation)
 * @returns {quat2} new dual quaternion
 * @function
 */
export function fromRotationTranslationValues(x1, y1, z1, w1, x2, y2, z2) {
  let dq = new glMatrix.ARRAY_TYPE(8);
  dq[0] = x1;
  dq[1] = y1;
  dq[2] = z1;
  dq[3] = w1;
  let ax = x2 * 0.5,
    ay = y2 * 0.5,
    az = z2 * 0.5;
  dq[4] = ax * w1 + ay * z1 - az * y1;
  dq[5] = ay * w1 + az * x1 - ax * z1;
  dq[6] = az * w1 + ax * y1 - ay * x1;
  dq[7] = -ax * x1 - ay * y1 - az * z1;
  return dq;
}

/**
 * Creates a dual quat from a quaternion and a translation
 *
 * @param {ReadonlyQuat2} dual quaternion receiving operation result
 * @param {ReadonlyQuat} q a normalized quaternion
 * @param {ReadonlyVec3} t translation vector
 * @returns {quat2} dual quaternion receiving operation result
 * @function
 */
export function fromRotationTranslation(out, q, t) {
  let ax = t[0] * 0.5,
    ay = t[1] * 0.5,
    az = t[2] * 0.5,
    bx = q[0],
    by = q[1],
    bz = q[2],
    bw = q[3];
  out[0] = bx;
  out[1] = by;
  out[2] = bz;
  out[3] = bw;
  out[4] = ax * bw + ay * bz - az * by;
  out[5] = ay * bw + az * bx - ax * bz;
  out[6] = az * bw + ax * by - ay * bx;
  out[7] = -ax * bx - ay * by - az * bz;
  return out;
}

/**
 * Creates a dual quat from a translation
 *
 * @param {ReadonlyQuat2} dual quaternion receiving operation result
 * @param {ReadonlyVec3} t translation vector
 * @returns {quat2} dual quaternion receiving operation result
 * @function
 */
export function fromTranslation(out, t) {
  out[0] = 0;
  out[1] = 0;
  out[2] = 0;
  out[3] = 1;
  out[4] = t[0] * 0.5;
  out[5] = t[1] * 0.5;
  out[6] = t[2] * 0.5;
  out[7] = 0;
  return out;
}

/**
 * Creates a dual quat from a quaternion
 *
 * @param {ReadonlyQuat2} dual quaternion receiving operation result
 * @param {ReadonlyQuat} q the quaternion
 * @returns {quat2} dual quaternion receiving operation result
 * @function
 */
export function fromRotation(out, q) {
  out[0] = q[0];
  out[1] = q[1];
  out[2] = q[2];
  out[3] = q[3];
  out[4] = 0;
  out[5] = 0;
  out[6] = 0;
  out[7] = 0;
  return out;
}

/**
 * Creates a new dual quat from a matrix (4x4)
 *
 * @param {quat2} out the dual quaternion
 * @param {ReadonlyMat4} a the matrix
 * @returns {quat2} dual quat receiving operation result
 * @function
 */
export function fromMat4(out, a) {
  //TODO Optimize this
  let outer = quat.create();
  mat4.getRotation(outer, a);
  let t = new glMatrix.ARRAY_TYPE(3);
  mat4.getTranslation(t, a);
  fromRotationTranslation(out, outer, t);
  return out;
}

/**
 * Copy the values from one dual quat to another
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the source dual quaternion
 * @returns {quat2} out
 * @function
 */
export function copy(out, a) {
  out[0] = a[0];
  out[1] = a[1];
  out[2] = a[2];
  out[3] = a[3];
  out[4] = a[4];
  out[5] = a[5];
  out[6] = a[6];
  out[7] = a[7];
  return out;
}

/**
 * Set a dual quat to the identity dual quaternion
 *
 * @param {quat2} out the receiving quaternion
 * @returns {quat2} out
 */
export function identity(out) {
  out[0] = 0;
  out[1] = 0;
  out[2] = 0;
  out[3] = 1;
  out[4] = 0;
  out[5] = 0;
  out[6] = 0;
  out[7] = 0;
  return out;
}

/**
 * Set the components of a dual quat to the given values
 *
 * @param {quat2} out the receiving quaternion
 * @param {Number} x1 X component
 * @param {Number} y1 Y component
 * @param {Number} z1 Z component
 * @param {Number} w1 W component
 * @param {Number} x2 X component
 * @param {Number} y2 Y component
 * @param {Number} z2 Z component
 * @param {Number} w2 W component
 * @returns {quat2} out
 * @function
 */
export function set(out, x1, y1, z1, w1, x2, y2, z2, w2) {
  out[0] = x1;
  out[1] = y1;
  out[2] = z1;
  out[3] = w1;

  out[4] = x2;
  out[5] = y2;
  out[6] = z2;
  out[7] = w2;
  return out;
}

/**
 * Gets the real part of a dual quat
 * @param  {quat} out real part
 * @param  {ReadonlyQuat2} a Dual Quaternion
 * @return {quat} real part
 */
export const getReal = quat.copy;

/**
 * Gets the dual part of a dual quat
 * @param  {quat} out dual part
 * @param  {ReadonlyQuat2} a Dual Quaternion
 * @return {quat} dual part
 */
export function getDual(out, a) {
  out[0] = a[4];
  out[1] = a[5];
  out[2] = a[6];
  out[3] = a[7];
  return out;
}

/**
 * Set the real component of a dual quat to the given quaternion
 *
 * @param {quat2} out the receiving quaternion
 * @param {ReadonlyQuat} q a quaternion representing the real part
 * @returns {quat2} out
 * @function
 */
export const setReal = quat.copy;

/**
 * Set the dual component of a dual quat to the given quaternion
 *
 * @param {quat2} out the receiving quaternion
 * @param {ReadonlyQuat} q a quaternion representing the dual part
 * @returns {quat2} out
 * @function
 */
export function setDual(out, q) {
  out[4] = q[0];
  out[5] = q[1];
  out[6] = q[2];
  out[7] = q[3];
  return out;
}

/**
 * Gets the translation of a normalized dual quat
 * @param  {vec3} out translation
 * @param  {ReadonlyQuat2} a Dual Quaternion to be decomposed
 * @return {vec3} translation
 */
export function getTranslation(out, a) {
  let ax = a[4],
    ay = a[5],
    az = a[6],
    aw = a[7],
    bx = -a[0],
    by = -a[1],
    bz = -a[2],
    bw = a[3];
  out[0] = (ax * bw + aw * bx + ay * bz - az * by) * 2;
  out[1] = (ay * bw + aw * by + az * bx - ax * bz) * 2;
  out[2] = (az * bw + aw * bz + ax * by - ay * bx) * 2;
  return out;
}

/**
 * Translates a dual quat by the given vector
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to translate
 * @param {ReadonlyVec3} v vector to translate by
 * @returns {quat2} out
 */
export function translate(out, a, v) {
  let ax1 = a[0],
    ay1 = a[1],
    az1 = a[2],
    aw1 = a[3],
    bx1 = v[0] * 0.5,
    by1 = v[1] * 0.5,
    bz1 = v[2] * 0.5,
    ax2 = a[4],
    ay2 = a[5],
    az2 = a[6],
    aw2 = a[7];
  out[0] = ax1;
  out[1] = ay1;
  out[2] = az1;
  out[3] = aw1;
  out[4] = aw1 * bx1 + ay1 * bz1 - az1 * by1 + ax2;
  out[5] = aw1 * by1 + az1 * bx1 - ax1 * bz1 + ay2;
  out[6] = aw1 * bz1 + ax1 * by1 - ay1 * bx1 + az2;
  out[7] = -ax1 * bx1 - ay1 * by1 - az1 * bz1 + aw2;
  return out;
}

/**
 * Rotates a dual quat around the X axis
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @param {number} rad how far should the rotation be
 * @returns {quat2} out
 */
export function rotateX(out, a, rad) {
  let bx = -a[0],
    by = -a[1],
    bz = -a[2],
    bw = a[3],
    ax = a[4],
    ay = a[5],
    az = a[6],
    aw = a[7],
    ax1 = ax * bw + aw * bx + ay * bz - az * by,
    ay1 = ay * bw + aw * by + az * bx - ax * bz,
    az1 = az * bw + aw * bz + ax * by - ay * bx,
    aw1 = aw * bw - ax * bx - ay * by - az * bz;
  quat.rotateX(out, a, rad);
  bx = out[0];
  by = out[1];
  bz = out[2];
  bw = out[3];
  out[4] = ax1 * bw + aw1 * bx + ay1 * bz - az1 * by;
  out[5] = ay1 * bw + aw1 * by + az1 * bx - ax1 * bz;
  out[6] = az1 * bw + aw1 * bz + ax1 * by - ay1 * bx;
  out[7] = aw1 * bw - ax1 * bx - ay1 * by - az1 * bz;
  return out;
}

/**
 * Rotates a dual quat around the Y axis
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @param {number} rad how far should the rotation be
 * @returns {quat2} out
 */
export function rotateY(out, a, rad) {
  let bx = -a[0],
    by = -a[1],
    bz = -a[2],
    bw = a[3],
    ax = a[4],
    ay = a[5],
    az = a[6],
    aw = a[7],
    ax1 = ax * bw + aw * bx + ay * bz - az * by,
    ay1 = ay * bw + aw * by + az * bx - ax * bz,
    az1 = az * bw + aw * bz + ax * by - ay * bx,
    aw1 = aw * bw - ax * bx - ay * by - az * bz;
  quat.rotateY(out, a, rad);
  bx = out[0];
  by = out[1];
  bz = out[2];
  bw = out[3];
  out[4] = ax1 * bw + aw1 * bx + ay1 * bz - az1 * by;
  out[5] = ay1 * bw + aw1 * by + az1 * bx - ax1 * bz;
  out[6] = az1 * bw + aw1 * bz + ax1 * by - ay1 * bx;
  out[7] = aw1 * bw - ax1 * bx - ay1 * by - az1 * bz;
  return out;
}

/**
 * Rotates a dual quat around the Z axis
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @param {number} rad how far should the rotation be
 * @returns {quat2} out
 */
export function rotateZ(out, a, rad) {
  let bx = -a[0],
    by = -a[1],
    bz = -a[2],
    bw = a[3],
    ax = a[4],
    ay = a[5],
    az = a[6],
    aw = a[7],
    ax1 = ax * bw + aw * bx + ay * bz - az * by,
    ay1 = ay * bw + aw * by + az * bx - ax * bz,
    az1 = az * bw + aw * bz + ax * by - ay * bx,
    aw1 = aw * bw - ax * bx - ay * by - az * bz;
  quat.rotateZ(out, a, rad);
  bx = out[0];
  by = out[1];
  bz = out[2];
  bw = out[3];
  out[4] = ax1 * bw + aw1 * bx + ay1 * bz - az1 * by;
  out[5] = ay1 * bw + aw1 * by + az1 * bx - ax1 * bz;
  out[6] = az1 * bw + aw1 * bz + ax1 * by - ay1 * bx;
  out[7] = aw1 * bw - ax1 * bx - ay1 * by - az1 * bz;
  return out;
}

/**
 * Rotates a dual quat by a given quaternion (a * q)
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @param {ReadonlyQuat} q quaternion to rotate by
 * @returns {quat2} out
 */
export function rotateByQuatAppend(out, a, q) {
  let qx = q[0],
    qy = q[1],
    qz = q[2],
    qw = q[3],
    ax = a[0],
    ay = a[1],
    az = a[2],
    aw = a[3];

  out[0] = ax * qw + aw * qx + ay * qz - az * qy;
  out[1] = ay * qw + aw * qy + az * qx - ax * qz;
  out[2] = az * qw + aw * qz + ax * qy - ay * qx;
  out[3] = aw * qw - ax * qx - ay * qy - az * qz;
  ax = a[4];
  ay = a[5];
  az = a[6];
  aw = a[7];
  out[4] = ax * qw + aw * qx + ay * qz - az * qy;
  out[5] = ay * qw + aw * qy + az * qx - ax * qz;
  out[6] = az * qw + aw * qz + ax * qy - ay * qx;
  out[7] = aw * qw - ax * qx - ay * qy - az * qz;
  return out;
}

/**
 * Rotates a dual quat by a given quaternion (q * a)
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat} q quaternion to rotate by
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @returns {quat2} out
 */
export function rotateByQuatPrepend(out, q, a) {
  let qx = q[0],
    qy = q[1],
    qz = q[2],
    qw = q[3],
    bx = a[0],
    by = a[1],
    bz = a[2],
    bw = a[3];

  out[0] = qx * bw + qw * bx + qy * bz - qz * by;
  out[1] = qy * bw + qw * by + qz * bx - qx * bz;
  out[2] = qz * bw + qw * bz + qx * by - qy * bx;
  out[3] = qw * bw - qx * bx - qy * by - qz * bz;
  bx = a[4];
  by = a[5];
  bz = a[6];
  bw = a[7];
  out[4] = qx * bw + qw * bx + qy * bz - qz * by;
  out[5] = qy * bw + qw * by + qz * bx - qx * bz;
  out[6] = qz * bw + qw * bz + qx * by - qy * bx;
  out[7] = qw * bw - qx * bx - qy * by - qz * bz;
  return out;
}

/**
 * Rotates a dual quat around a given axis. Does the normalisation automatically
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the dual quaternion to rotate
 * @param {ReadonlyVec3} axis the axis to rotate around
 * @param {Number} rad how far the rotation should be
 * @returns {quat2} out
 */
export function rotateAroundAxis(out, a, axis, rad) {
  //Special case for rad = 0
  if (Math.abs(rad) < glMatrix.EPSILON) {
    return copy(out, a);
  }
  let axisLength = Math.sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);

  rad = rad * 0.5;
  let s = Math.sin(rad);
  let bx = (s * axis[0]) / axisLength;
  let by = (s * axis[1]) / axisLength;
  let bz = (s * axis[2]) / axisLength;
  let bw = Math.cos(rad);

  let ax1 = a[0],
    ay1 = a[1],
    az1 = a[2],
    aw1 = a[3];
  out[0] = ax1 * bw + aw1 * bx + ay1 * bz - az1 * by;
  out[1] = ay1 * bw + aw1 * by + az1 * bx - ax1 * bz;
  out[2] = az1 * bw + aw1 * bz + ax1 * by - ay1 * bx;
  out[3] = aw1 * bw - ax1 * bx - ay1 * by - az1 * bz;

  let ax = a[4],
    ay = a[5],
    az = a[6],
    aw = a[7];
  out[4] = ax * bw + aw * bx + ay * bz - az * by;
  out[5] = ay * bw + aw * by + az * bx - ax * bz;
  out[6] = az * bw + aw * bz + ax * by - ay * bx;
  out[7] = aw * bw - ax * bx - ay * by - az * bz;

  return out;
}

/**
 * Adds two dual quat's
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the first operand
 * @param {ReadonlyQuat2} b the second operand
 * @returns {quat2} out
 * @function
 */
export function add(out, a, b) {
  out[0] = a[0] + b[0];
  out[1] = a[1] + b[1];
  out[2] = a[2] + b[2];
  out[3] = a[3] + b[3];
  out[4] = a[4] + b[4];
  out[5] = a[5] + b[5];
  out[6] = a[6] + b[6];
  out[7] = a[7] + b[7];
  return out;
}

/**
 * Multiplies two dual quat's
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a the first operand
 * @param {ReadonlyQuat2} b the second operand
 * @returns {quat2} out
 */
export function multiply(out, a, b) {
  let ax0 = a[0],
    ay0 = a[1],
    az0 = a[2],
    aw0 = a[3],
    bx1 = b[4],
    by1 = b[5],
    bz1 = b[6],
    bw1 = b[7],
    ax1 = a[4],
    ay1 = a[5],
    az1 = a[6],
    aw1 = a[7],
    bx0 = b[0],
    by0 = b[1],
    bz0 = b[2],
    bw0 = b[3];
  out[0] = ax0 * bw0 + aw0 * bx0 + ay0 * bz0 - az0 * by0;
  out[1] = ay0 * bw0 + aw0 * by0 + az0 * bx0 - ax0 * bz0;
  out[2] = az0 * bw0 + aw0 * bz0 + ax0 * by0 - ay0 * bx0;
  out[3] = aw0 * bw0 - ax0 * bx0 - ay0 * by0 - az0 * bz0;
  out[4] =
    ax0 * bw1 +
    aw0 * bx1 +
    ay0 * bz1 -
    az0 * by1 +
    ax1 * bw0 +
    aw1 * bx0 +
    ay1 * bz0 -
    az1 * by0;
  out[5] =
    ay0 * bw1 +
    aw0 * by1 +
    az0 * bx1 -
    ax0 * bz1 +
    ay1 * bw0 +
    aw1 * by0 +
    az1 * bx0 -
    ax1 * bz0;
  out[6] =
    az0 * bw1 +
    aw0 * bz1 +
    ax0 * by1 -
    ay0 * bx1 +
    az1 * bw0 +
    aw1 * bz0 +
    ax1 * by0 -
    ay1 * bx0;
  out[7] =
    aw0 * bw1 -
    ax0 * bx1 -
    ay0 * by1 -
    az0 * bz1 +
    aw1 * bw0 -
    ax1 * bx0 -
    ay1 * by0 -
    az1 * bz0;
  return out;
}

/**
 * Alias for {@link quat2.multiply}
 * @function
 */
export const mul = multiply;

/**
 * Scales a dual quat by a scalar number
 *
 * @param {quat2} out the receiving dual quat
 * @param {ReadonlyQuat2} a the dual quat to scale
 * @param {Number} b amount to scale the dual quat by
 * @returns {quat2} out
 * @function
 */
export function scale(out, a, b) {
  out[0] = a[0] * b;
  out[1] = a[1] * b;
  out[2] = a[2] * b;
  out[3] = a[3] * b;
  out[4] = a[4] * b;
  out[5] = a[5] * b;
  out[6] = a[6] * b;
  out[7] = a[7] * b;
  return out;
}

/**
 * Calculates the dot product of two dual quat's (The dot product of the real parts)
 *
 * @param {ReadonlyQuat2} a the first operand
 * @param {ReadonlyQuat2} b the second operand
 * @returns {Number} dot product of a and b
 * @function
 */
export const dot = quat.dot;

/**
 * Performs a linear interpolation between two dual quats's
 * NOTE: The resulting dual quaternions won't always be normalized (The error is most noticeable when t = 0.5)
 *
 * @param {quat2} out the receiving dual quat
 * @param {ReadonlyQuat2} a the first operand
 * @param {ReadonlyQuat2} b the second operand
 * @param {Number} t interpolation amount, in the range [0-1], between the two inputs
 * @returns {quat2} out
 */
export function lerp(out, a, b, t) {
  let mt = 1 - t;
  if (dot(a, b) < 0) t = -t;

  out[0] = a[0] * mt + b[0] * t;
  out[1] = a[1] * mt + b[1] * t;
  out[2] = a[2] * mt + b[2] * t;
  out[3] = a[3] * mt + b[3] * t;
  out[4] = a[4] * mt + b[4] * t;
  out[5] = a[5] * mt + b[5] * t;
  out[6] = a[6] * mt + b[6] * t;
  out[7] = a[7] * mt + b[7] * t;

  return out;
}

/**
 * Calculates the inverse of a dual quat. If they are normalized, conjugate is cheaper
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a dual quat to calculate inverse of
 * @returns {quat2} out
 */
export function invert(out, a) {
  let sqlen = squaredLength(a);
  out[0] = -a[0] / sqlen;
  out[1] = -a[1] / sqlen;
  out[2] = -a[2] / sqlen;
  out[3] = a[3] / sqlen;
  out[4] = -a[4] / sqlen;
  out[5] = -a[5] / sqlen;
  out[6] = -a[6] / sqlen;
  out[7] = a[7] / sqlen;
  return out;
}

/**
 * Calculates the conjugate of a dual quat
 * If the dual quaternion is normalized, this function is faster than quat2.inverse and produces the same result.
 *
 * @param {quat2} out the receiving quaternion
 * @param {ReadonlyQuat2} a quat to calculate conjugate of
 * @returns {quat2} out
 */
export function conjugate(out, a) {
  out[0] = -a[0];
  out[1] = -a[1];
  out[2] = -a[2];
  out[3] = a[3];
  out[4] = -a[4];
  out[5] = -a[5];
  out[6] = -a[6];
  out[7] = a[7];
  return out;
}

/**
 * Calculates the length of a dual quat
 *
 * @param {ReadonlyQuat2} a dual quat to calculate length of
 * @returns {Number} length of a
 * @function
 */
export const length = quat.length;

/**
 * Alias for {@link quat2.length}
 * @function
 */
export const len = length;

/**
 * Calculates the squared length of a dual quat
 *
 * @param {ReadonlyQuat2} a dual quat to calculate squared length of
 * @returns {Number} squared length of a
 * @function
 */
export const squaredLength = quat.squaredLength;

/**
 * Alias for {@link quat2.squaredLength}
 * @function
 */
export const sqrLen = squaredLength;

/**
 * Normalize a dual quat
 *
 * @param {quat2} out the receiving dual quaternion
 * @param {ReadonlyQuat2} a dual quaternion to normalize
 * @returns {quat2} out
 * @function
 */
export function normalize(out, a) {
  let magnitude = squaredLength(a);
  if (magnitude > 0) {
    magnitude = Math.sqrt(magnitude);

    let a0 = a[0] / magnitude;
    let a1 = a[1] / magnitude;
    let a2 = a[2] / magnitude;
    let a3 = a[3] / magnitude;

    let b0 = a[4];
    let b1 = a[5];
    let b2 = a[6];
    let b3 = a[7];

    let a_dot_b = a0 * b0 + a1 * b1 + a2 * b2 + a3 * b3;

    out[0] = a0;
    out[1] = a1;
    out[2] = a2;
    out[3] = a3;

    out[4] = (b0 - a0 * a_dot_b) / magnitude;
    out[5] = (b1 - a1 * a_dot_b) / magnitude;
    out[6] = (b2 - a2 * a_dot_b) / magnitude;
    out[7] = (b3 - a3 * a_dot_b) / magnitude;
  }
  return out;
}

/**
 * Returns a string representation of a dual quaternion
 *
 * @param {ReadonlyQuat2} a dual quaternion to represent as a string
 * @returns {String} string representation of the dual quat
 */
export function str(a) {
  return (
    "quat2(" +
    a[0] +
    ", " +
    a[1] +
    ", " +
    a[2] +
    ", " +
    a[3] +
    ", " +
    a[4] +
    ", " +
    a[5] +
    ", " +
    a[6] +
    ", " +
    a[7] +
    ")"
  );
}

/**
 * Returns whether or not the dual quaternions have exactly the same elements in the same position (when compared with ===)
 *
 * @param {ReadonlyQuat2} a the first dual quaternion.
 * @param {ReadonlyQuat2} b the second dual quaternion.
 * @returns {Boolean} true if the dual quaternions are equal, false otherwise.
 */
export function exactEquals(a, b) {
  return (
    a[0] === b[0] &&
    a[1] === b[1] &&
    a[2] === b[2] &&
    a[3] === b[3] &&
    a[4] === b[4] &&
    a[5] === b[5] &&
    a[6] === b[6] &&
    a[7] === b[7]
  );
}

/**
 * Returns whether or not the dual quaternions have approximately the same elements in the same position.
 *
 * @param {ReadonlyQuat2} a the first dual quat.
 * @param {ReadonlyQuat2} b the second dual quat.
 * @returns {Boolean} true if the dual quats are equal, false otherwise.
 */
export function equals(a, b) {
  let a0 = a[0],
    a1 = a[1],
    a2 = a[2],
    a3 = a[3],
    a4 = a[4],
    a5 = a[5],
    a6 = a[6],
    a7 = a[7];
  let b0 = b[0],
    b1 = b[1],
    b2 = b[2],
    b3 = b[3],
    b4 = b[4],
    b5 = b[5],
    b6 = b[6],
    b7 = b[7];
  return (
    Math.abs(a0 - b0) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a0), Math.abs(b0)) &&
    Math.abs(a1 - b1) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a1), Math.abs(b1)) &&
    Math.abs(a2 - b2) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a2), Math.abs(b2)) &&
    Math.abs(a3 - b3) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a3), Math.abs(b3)) &&
    Math.abs(a4 - b4) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a4), Math.abs(b4)) &&
    Math.abs(a5 - b5) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a5), Math.abs(b5)) &&
    Math.abs(a6 - b6) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a6), Math.abs(b6)) &&
    Math.abs(a7 - b7) <=
      glMatrix.EPSILON * Math.max(1.0, Math.abs(a7), Math.abs(b7))
  );
}

// ---------------------------------------------------------------------------
// Rigid-body Hermite sampling on SE(3)
//
// A body pose g is stored as a normalized dual quaternion. With u = t / T and
// L = log(g0^-1 g1) the principal logarithm of the relative motion, a cubic
// Hermite curve X(u) in the six-dimensional Lie algebra se(3) is fixed by
//   X(0) = 0,              X(1) = L,
//   X'(0) = T V0,          Jr(L) X'(1) = T V1,
// where V0 and V1 are body twists (angular velocity omega, linear velocity v,
// both expressed in the body frame) and Jr is the right Jacobian, i.e.
//   Jr(X) V = lim h->0 log(exp(-X) exp(X + h V)) / h.
// The pose is recovered as g(u) = g0 exp(X(u)), and the actual body twist is
//   (1 / T) Jr(X(u)) X'(u),
// since the Ad_{exp(-X)} factor of the right-composed product cancels with the
// right Jacobian definition. The plain six-vector derivative X'(u) is never
// mistaken for a velocity.
// All functions fail (return null and leave every output array untouched) on
// non-finite input, a zero real part, a non-positive duration, a time outside
// [0, duration], or a relative rotation whose principal branch is not unique.
// ---------------------------------------------------------------------------

/**
 * Relative rotations closer to pi than this do not have a unique principal
 * logarithm and are rejected.
 *
 * @type {Number}
 */
const HERMITE_BRANCH_EPSILON = 1e-10;

function isFiniteNumber(x) {
  return typeof x === "number" && Number.isFinite(x);
}

function finiteRange(a, n) {
  for (let i = 0; i < n; i++) {
    if (!isFiniteNumber(a[i])) return false;
  }
  return true;
}

// [w] as a column-major 3x3 skew-symmetric matrix
function skew3(out, w) {
  out[0] = 0;
  out[1] = w[2];
  out[2] = -w[1];
  out[3] = -w[2];
  out[4] = 0;
  out[5] = w[0];
  out[6] = w[1];
  out[7] = -w[0];
  out[8] = 0;
  return out;
}

function cross3(out, a, b) {
  out[0] = a[1] * b[2] - a[2] * b[1];
  out[1] = a[2] * b[0] - a[0] * b[2];
  out[2] = a[0] * b[1] - a[1] * b[0];
  return out;
}

function multiply3(out, a, b) {
  for (let c = 0; c < 3; c++) {
    for (let r = 0; r < 3; r++) {
      out[c * 3 + r] =
        a[r] * b[c * 3] +
        a[3 + r] * b[c * 3 + 1] +
        a[6 + r] * b[c * 3 + 2];
    }
  }
  return out;
}

function apply3(out, m, v) {
  for (let r = 0; r < 3; r++) {
    out[r] = m[r] * v[0] + m[3 + r] * v[1] + m[6 + r] * v[2];
  }
  return out;
}

// Rotation exponential and the translation block V of the SE(3) exponential.
// R = I + (sin t / t) [w] + ((1 - cos t) / t^2) [w]^2
// V = I + ((1 - cos t) / t^2) [w] + ((t - sin t) / t^3) [w]^2
function rotationExpAndV(R, V, w) {
  const k = skew3([0, 0, 0, 0, 0, 0, 0, 0, 0], w);
  const k2 = multiply3([0, 0, 0, 0, 0, 0, 0, 0, 0], k, k);
  const theta2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
  const theta = Math.sqrt(theta2);
  let r1, r2, v1, v2;
  if (theta < 1e-6) {
    // Series limits, which keep the translation term intact at w = 0.
    r1 = 1;
    r2 = 0.5;
    v1 = 0.5;
    v2 = 1 / 6;
  } else {
    const sinTheta = Math.sin(theta);
    const cosTheta = Math.cos(theta);
    r1 = sinTheta / theta;
    r2 = (1 - cosTheta) / theta2;
    v1 = r2;
    v2 = (theta - sinTheta) / (theta2 * theta);
  }
  for (let i = 0; i < 9; i++) {
    const id = i === 0 || i === 4 || i === 8 ? 1 : 0;
    R[i] = id + r1 * k[i] + r2 * k2[i];
    V[i] = id + v1 * k[i] + v2 * k2[i];
  }
  return {R, V};
}

// Builds a column-major 4x4 rigid transform from an se(3) coordinate X = (w, p)
function se3Exp(out, X) {
  const w = [X[0], X[1], X[2]];
  const p = [X[3], X[4], X[5]];
  const R = [0, 0, 0, 0, 0, 0, 0, 0, 0];
  const V = [0, 0, 0, 0, 0, 0, 0, 0, 0];
  rotationExpAndV(R, V, w);
  const t = apply3([0, 0, 0], V, p);
  out[0] = R[0];
  out[1] = R[1];
  out[2] = R[2];
  out[3] = 0;
  out[4] = R[3];
  out[5] = R[4];
  out[6] = R[5];
  out[7] = 0;
  out[8] = R[6];
  out[9] = R[7];
  out[10] = R[8];
  out[11] = 0;
  out[12] = t[0];
  out[13] = t[1];
  out[14] = t[2];
  out[15] = 1;
  return out;
}

// Principal logarithm of a column-major 4x4 rigid transform.
// Returns {angle, X} with the relative rotation angle in [0, pi].
function se3Log(m) {
  const R = [
    m[0], m[1], m[2],
    m[4], m[5], m[6],
    m[8], m[9], m[10],
  ];
  const t = [m[12], m[13], m[14]];
  const cosAngle = Math.min(
    1,
    Math.max(-1, (R[0] + R[4] + R[8] - 1) * 0.5)
  );
  const angle = Math.acos(cosAngle);
  // R - R^T = 2 sin(theta) [n]. With column-major storage:
  // (R-R^T)_21 = R[5]-R[7] =  2 sin(theta) n0
  // (R-R^T)_20 = R[2]-R[6] = -2 sin(theta) n1
  // (R-R^T)_10 = R[1]-R[3] =  2 sin(theta) n2
  const svec = [R[5] - R[7], R[6] - R[2], R[1] - R[3]];
  let w;
  if (angle < 1e-7) {
    // theta / (2 sin theta) = 1/2 + theta^2/12 + ...
    const scale = 0.5 + (angle * angle) / 12;
    w = [svec[0] * scale, svec[1] * scale, svec[2] * scale];
    // V^-1 = I - 1/2 [w] + 1/12 [w]^2 + O(theta^4)
    const wt = cross3([0, 0, 0], w, t);
    const wwt = cross3([0, 0, 0], w, wt);
    return {
      angle,
      X: [
        w[0], w[1], w[2],
        t[0] - 0.5 * wt[0] + wwt[0] / 12,
        t[1] - 0.5 * wt[1] + wwt[1] / 12,
        t[2] - 0.5 * wt[2] + wwt[2] / 12,
      ],
    };
  }
  const sinAngle = Math.sin(angle);
  const n = [
    svec[0] / (2 * sinAngle),
    svec[1] / (2 * sinAngle),
    svec[2] / (2 * sinAngle),
  ];
  w = [angle * n[0], angle * n[1], angle * n[2]];
  // V^-1 = I - 1/2 [w] + beta [w]^2,
  // beta = (1 - (theta/2) cot(theta/2)) / theta^2
  const half = angle * 0.5;
  const beta = (1 - half / Math.tan(half)) / (angle * angle);
  const wt = cross3([0, 0, 0], w, t);
  const wwt = cross3([0, 0, 0], w, wt);
  return {
    angle,
    X: [
      w[0], w[1], w[2],
      t[0] - 0.5 * wt[0] + beta * wwt[0],
      t[1] - 0.5 * wt[1] + beta * wwt[1],
      t[2] - 0.5 * wt[2] + beta * wwt[2],
    ],
  };
}

function identity6(out) {
  for (let i = 0; i < 36; i++) out[i] = 0;
  out[0] = 1;
  out[7] = 1;
  out[14] = 1;
  out[21] = 1;
  out[28] = 1;
  out[35] = 1;
  return out;
}

function multiply6(out, a, b) {
  for (let c = 0; c < 6; c++) {
    for (let r = 0; r < 6; r++) {
      let sum = 0;
      for (let k = 0; k < 6; k++) {
        sum += a[k * 6 + r] * b[c * 6 + k];
      }
      out[c * 6 + r] = sum;
    }
  }
  return out;
}

function apply6(out, m, v) {
  for (let r = 0; r < 6; r++) {
    let sum = 0;
    for (let c = 0; c < 6; c++) sum += m[c * 6 + r] * v[c];
    out[r] = sum;
  }
  return out;
}

// ad_X for X = (w, p): [[ [w],  0  ], [ [p], [w] ]] as a column-major 6x6
// matrix, i.e. ad_X (w', v') = (w x w', p x w' + w x v').
function adjoint6(out, X) {
  for (let i = 0; i < 36; i++) out[i] = 0;
  const w = [X[0], X[1], X[2]];
  const p = [X[3], X[4], X[5]];
  const kw = skew3([0, 0, 0, 0, 0, 0, 0, 0, 0], w);
  const kp = skew3([0, 0, 0, 0, 0, 0, 0, 0, 0], p);
  for (let c = 0; c < 3; c++) {
    for (let r = 0; r < 3; r++) {
      out[c * 6 + r] = kw[c * 3 + r];
      out[(c + 3) * 6 + (r + 3)] = kw[c * 3 + r];
      out[c * 6 + (r + 3)] = kp[c * 3 + r];
    }
  }
  return out;
}

// Right Jacobian Jr(X) = sum_{k >= 0} (-1)^k ad_X^k / (k + 1)!, i.e. the
// left Jacobian evaluated at -X. Its alternating signs distinguish it from
// the all-plus left Jacobian; it matches the definition
// Jr(X) V = lim h->0 log(exp(-X) exp(X + h V)) / h.
function rightJacobian6(X) {
  const ad = adjoint6(new Array(36).fill(0), X);
  const jacobian = identity6(new Array(36).fill(0));
  let term = identity6(new Array(36).fill(0));
  const scratch = new Array(36).fill(0);
  for (let k = 1; k <= 24; k++) {
    multiply6(scratch, term, ad);
    let largest = 0;
    for (let i = 0; i < 36; i++) {
      scratch[i] = -scratch[i] / (k + 1);
      const magnitude = Math.abs(scratch[i]);
      if (magnitude > largest) largest = magnitude;
    }
    term = scratch.slice();
    for (let i = 0; i < 36; i++) jacobian[i] += term[i];
    if (largest < 1e-16) break;
  }
  return jacobian;
}

// Inverse of a 6x6 matrix via Gauss-Jordan elimination with partial pivoting.
// Returns null when the matrix is singular.
function invert6(out, a) {
  const work = new Array(36).fill(0);
  for (let i = 0; i < 36; i++) work[i] = a[i];
  const inverse = identity6(new Array(36).fill(0));
  const row = [0, 0, 0, 0, 0, 0];
  for (let col = 0; col < 6; col++) {
    let pivot = col;
    for (let r = col + 1; r < 6; r++) {
      if (Math.abs(work[col * 6 + r]) > Math.abs(work[col * 6 + pivot])) {
        pivot = r;
      }
    }
    const pivotValue = work[col * 6 + pivot];
    if (!Number.isFinite(pivotValue) || Math.abs(pivotValue) < 1e-300) {
      return null;
    }
    if (pivot !== col) {
      for (let c = 0; c < 6; c++) {
        let swap = work[c * 6 + col];
        work[c * 6 + col] = work[c * 6 + pivot];
        work[c * 6 + pivot] = swap;
        swap = inverse[c * 6 + col];
        inverse[c * 6 + col] = inverse[c * 6 + pivot];
        inverse[c * 6 + pivot] = swap;
      }
    }
    for (let c = 0; c < 6; c++) {
      work[c * 6 + col] /= pivotValue;
      inverse[c * 6 + col] /= pivotValue;
    }
    for (let r = 0; r < 6; r++) {
      if (r === col) continue;
      row[r] = work[col * 6 + r];
    }
    for (let r = 0; r < 6; r++) {
      if (r === col || row[r] === 0) continue;
      for (let c = 0; c < 6; c++) {
        work[c * 6 + r] -= row[r] * work[c * 6 + col];
        inverse[c * 6 + r] -= row[r] * inverse[c * 6 + col];
      }
    }
  }
  for (let i = 0; i < 36; i++) out[i] = inverse[i];
  return out;
}

// Normalizes a dual quaternion into a fresh 8-element array using the exact
// quat2.normalize rule. Returns null when the real part is zero or invalid.
function normalizedQuat2(a) {
  if (!finiteRange(a, 8)) return null;
  const realLengthSquared =
    a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3];
  if (!(realLengthSquared > 0)) return null;
  const result = new Array(8);
  normalize(result, a);
  if (
    !finiteRange(result, 8) ||
    Math.abs(
      result[0] * result[0] +
        result[1] * result[1] +
        result[2] * result[2] +
        result[3] * result[3] -
        1
    ) > 1e-9
  ) {
    return null;
  }
  return result;
}

/**
 * Samples a rigid-body Hermite curve between two dual quaternion poses.
 *
 * The curve is fixed as g(u) = g0 exp(X(u)) where X(u) is a cubic Hermite
 * spline through X(0) = 0 and X(1) = log(g0^-1 g1), with X'(0) = duration *
 * twistA and Jr(X(1)) X'(1) = duration * twistB. The returned twist is the
 * actual body twist (1 / duration) Jr(X) X'(u), never the raw derivative of X.
 *
 * @param {quat2} outPose receiving dual quaternion for the sampled unit pose
 * @param {IndexedCollection} outTwist receiving 6-element body twist
 *   [omegaX, omegaY, omegaZ, vX, vY, vZ] at the sampled time
 * @param {ReadonlyQuat2} a pose at time 0
 * @param {ReadonlyQuat2} b pose at time `duration`
 * @param {IndexedCollection} twistA body twist at time 0,
 *   angular velocity followed by linear velocity
 * @param {IndexedCollection} twistB body twist at time `duration`
 * @param {Number} duration interval length in seconds, must be positive
 * @param {Number} time sample time in seconds, must be within [0, duration]
 * @returns {quat2|null} outPose, or null when the inputs cannot define a
 *   unique curve; output arrays are left unchanged on failure
 */
export function hermite(
  outPose,
  outTwist,
  a,
  b,
  twistA,
  twistB,
  duration,
  time
) {
  if (
    !a ||
    !b ||
    !twistA ||
    !twistB ||
    !outPose ||
    !outTwist ||
    !finiteRange(twistA, 6) ||
    !finiteRange(twistB, 6) ||
    !isFiniteNumber(duration) ||
    !isFiniteNumber(time) ||
    !(duration > 0) ||
    time < 0 ||
    time > duration
  ) {
    return null;
  }
  const qa = normalizedQuat2(a);
  const qb = normalizedQuat2(b);
  if (!qa || !qb) return null;

  const g0 = mat4.fromQuat2(new Array(16), qa);
  const g1 = mat4.fromQuat2(new Array(16), qb);
  if (!finiteRange(g0, 16) || !finiteRange(g1, 16)) return null;

  const g0Inverse = mat4.invert(new Array(16), g0);
  if (!g0Inverse || !finiteRange(g0Inverse, 16)) return null;
  const relative = mat4.multiply(new Array(16), g0Inverse, g1);
  const log = se3Log(relative);
  if (
    !finiteRange(log.X, 6) ||
    Math.PI - log.angle < HERMITE_BRANCH_EPSILON
  ) {
    return null;
  }
  const L = log.X;

  // Endpoint derivatives of X with respect to u.
  const d0 = [
    duration * twistA[0],
    duration * twistA[1],
    duration * twistA[2],
    duration * twistA[3],
    duration * twistA[4],
    duration * twistA[5],
  ];
  const target1 = [
    duration * twistB[0],
    duration * twistB[1],
    duration * twistB[2],
    duration * twistB[3],
    duration * twistB[4],
    duration * twistB[5],
  ];
  const jrLInverse = invert6(new Array(36).fill(0), rightJacobian6(L));
  if (!jrLInverse) return null;
  const d1 = apply6([0, 0, 0, 0, 0, 0], jrLInverse, target1);
  if (!finiteRange(d1, 6)) return null;

  const u = time / duration;
  const u2 = u * u;
  const u3 = u2 * u;
  const h10 = u3 - 2 * u2 + u;
  const h01 = -2 * u3 + 3 * u2;
  const h11 = u3 - u2;
  const h10d = 3 * u2 - 4 * u + 1;
  const h01d = -6 * u2 + 6 * u;
  const h11d = 3 * u2 - 2 * u;

  const X = new Array(6);
  const Xd = new Array(6);
  for (let i = 0; i < 6; i++) {
    X[i] = h10 * d0[i] + h01 * L[i] + h11 * d1[i];
    Xd[i] = h10d * d0[i] + h01d * L[i] + h11d * d1[i];
  }
  if (!finiteRange(X, 6) || !finiteRange(Xd, 6)) return null;

  const localMotion = se3Exp(new Array(16), X);
  const pose = mat4.multiply(new Array(16), g0, localMotion);
  if (!finiteRange(pose, 16)) return null;

  // Actual body twist. Since g(u) = g0 exp(X(u)) is built by right composition,
  // g^-1 dg/dt = Ad_{exp(-X)} Jr(X) dX/du * du/dt = Jr(X) X'(u) / T:
  // the adjoint factor cancels against the definition of the right Jacobian.
  const jrX = rightJacobian6(X);
  const localTwist = apply6([0, 0, 0, 0, 0, 0], jrX, Xd);
  const bodyTwist = new Array(6);
  for (let i = 0; i < 6; i++) bodyTwist[i] = localTwist[i] / duration;
  if (!finiteRange(bodyTwist, 6)) return null;

  const poseQuat2 = new Array(8);
  fromMat4(poseQuat2, pose);
  if (!finiteRange(poseQuat2, 8)) return null;

  for (let i = 0; i < 8; i++) outPose[i] = poseQuat2[i];
  for (let i = 0; i < 6; i++) outTwist[i] = bodyTwist[i];
  return outPose;
}

/**
 * World-space velocity of a body-local point under a body twist.
 *
 * The point p is expressed in the body frame of `pose`; the returned world
 * velocity is R (omega x p + v), where R is the rotation of the pose and
 * (omega, v) the body twist.
 *
 * @param {vec3} out receiving world-space velocity
 * @param {ReadonlyQuat2} pose current unit dual quaternion pose
 * @param {IndexedCollection} twist 6-element body twist at the pose
 * @param {ReadonlyVec3} point body-local point to evaluate
 * @returns {vec3|null} out, or null on invalid input; out is left unchanged
 *   on failure
 */
export function pointVelocity(out, pose, twist, point) {
  if (!out || !pose || !twist || !point) return null;
  if (!finiteRange(twist, 6) || !finiteRange(point, 3)) return null;
  const normalized = normalizedQuat2(pose);
  if (!normalized) return null;

  // Body-frame velocity of the point: omega x p + v, then rotated into the
  // world frame by the pose's real quaternion, exactly R (omega x p + v).
  const omega = [twist[0], twist[1], twist[2]];
  const body = cross3(
    [0, 0, 0],
    omega,
    [point[0], point[1], point[2]]
  );
  body[0] += twist[3];
  body[1] += twist[4];
  body[2] += twist[5];

  const qx = normalized[0];
  const qy = normalized[1];
  const qz = normalized[2];
  const qw = normalized[3];
  const uv = cross3([0, 0, 0], [qx, qy, qz], body);
  const uuv = cross3([0, 0, 0], [qx, qy, qz], uv);
  const result = [
    body[0] + 2 * (qw * uv[0] + uuv[0]),
    body[1] + 2 * (qw * uv[1] + uuv[1]),
    body[2] + 2 * (qw * uv[2] + uuv[2]),
  ];
  if (!finiteRange(result, 3)) return null;
  out[0] = result[0];
  out[1] = result[1];
  out[2] = result[2];
  return out;
}
