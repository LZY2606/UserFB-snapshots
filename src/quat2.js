import * as glMatrix from "./common.js";
import * as quat from "./quat.js";
import * as vec3 from "./vec3.js";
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
// Rigid-body Hermite sampling over SE(3), stored as normalized dual
// quaternions.
//
// A body twist V = (omega, v) is a column 6-vector expressed in the body
// frame: the rotation block of g^-1 dg/dt is the skew matrix [omega]_x and
// its translation column is v.  With u = t / duration the curve is fixed as
//   g(u) = g0 exp(X(u)),
// where X is the ordinary cubic Hermite polynomial on R^6 with
//   X(0) = 0, X(1) = L = log(g0^-1 g1) (principal log),
//   X'(0) = duration * V0,
//   J_r(X(1)) X'(1) = duration * V1  =>  X'(1) = J_r(L)^-1 (duration V1).
// The actual body twist is V(u) = (1/duration) J_r(X(u)) X'(u), never the
// raw polynomial derivative.
// ---------------------------------------------------------------------------

// Rotation angle within 1e-10 rad of pi has no unique principal logarithm.
const NEAR_PI_TOLERANCE = 1e-10;
// Below this angle the series forms of the SE(3) Jacobians are used.
const SMALL_ANGLE = 1e-4;

function isFiniteNumber(x) {
  return typeof x === "number" && Number.isFinite(x);
}

// [a]_x: the skew-symmetric cross-product matrix of column vector a.
function skew(out, a) {
  out[0] = 0;
  out[1] = a[2];
  out[2] = -a[1];
  out[3] = 0;
  out[4] = -a[2];
  out[5] = 0;
  out[6] = a[0];
  out[7] = 0;
  out[8] = a[1];
  out[9] = -a[0];
  out[10] = 0;
  out[11] = 0;
  out[12] = 0;
  out[13] = 0;
  out[14] = 0;
  out[15] = 1;
  return out;
}

// Column-major indices of the 3x3 block inside a 4x4 homogeneous matrix.
const MAT3_INDICES = [0, 1, 2, 4, 5, 6, 8, 9, 10];

// 3x3 (in a 4x4 homogeneous slot) matrix times a 3-vector.
function mat3Vec(out, m, v) {
  let x = v[0],
    y = v[1],
    z = v[2];
  out[0] = m[0] * x + m[4] * y + m[8] * z;
  out[1] = m[1] * x + m[5] * y + m[9] * z;
  out[2] = m[2] * x + m[6] * y + m[10] * z;
  return out;
}

// Right Jacobian of SO(3), J_r(theta) = I - (1-cos t)/t^2 [w]_x +
// (t - sin t)/t^3 [w]_x^2, evaluated for the rotation vector w (|w| = t).
// Used for the translation part of the SE(3) exponential, where only the
// rotation vector w enters.
function rightJacobianSO3(out, w) {
  let theta2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
  let theta = Math.sqrt(theta2);
  let s = skew([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], w);
  let s2 = mat4.multiply([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], s, s);
  let a, b;
  if (theta < SMALL_ANGLE) {
    // (1 - cos t)/t^2 = 1/2! - t^2/4! + t^4/6! - ...
    a = 0.5 - theta2 / 24 + (theta2 * theta2) / 720;
    // (t - sin t)/t^3 = 1/3! - t^2/5! + t^4/7! - ...
    b = 1 / 6 - theta2 / 120 + (theta2 * theta2) / 5040;
  } else {
    a = (1 - Math.cos(theta)) / theta2;
    b = (theta - Math.sin(theta)) / (theta2 * theta);
  }
  for (let k = 0; k < 9; k++) {
    let i = MAT3_INDICES[k];
    out[i] = (k === 0 || k === 4 || k === 8 ? 1 : 0) - a * s[i] + b * s2[i];
  }
  out[3] = out[7] = out[11] = 0;
  out[12] = out[13] = out[14] = 0;
  out[15] = 1;
  return out;
}

// The adjoint action ad_X(Y) for twists X = (xW, xV), Y = (yW, yV), using the
// column-vector body-frame convention [w]_x z = w x z:
//   ad_X Y = (xW x yW, xV x yW + xW x yV).
function adjointApply(xW, xV, yW, yV, outW, outV) {
  vec3.cross(outW, xW, yW);
  let c1 = vec3.cross([0, 0, 0], xV, yW);
  let c2 = vec3.cross([0, 0, 0], xW, yV);
  outV[0] = c1[0] + c2[0];
  outV[1] = c1[1] + c2[1];
  outV[2] = c1[2] + c2[2];
  return;
}

// SE(3) right Jacobian acting on a twist, evaluated from its defining series
//   J_r(X) V = sum_{n>=0} (-1)^n / (n+1)! * ad_X^n(V),
// which is exactly log(exp(-X) exp(X + hV)) / h as h -> 0. The factorial
// series converges for every finite X and needs no angle-dependent branches,
// so it stays accurate through zero rotation without dropping translation.
function applyRightJacobian(outW, outV, xW, xV, vW, vV) {
  let a0 = vW[0],
    a1 = vW[1],
    a2 = vW[2];
  let b0 = vV[0],
    b1 = vV[1],
    b2 = vV[2];
  let r0 = a0,
    r1 = a1,
    r2 = a2;
  let s0 = b0,
    s1 = b1,
    s2 = b2;
  let factorial = 1;
  let sign = -1;
  for (let n = 1; n <= 40; n++) {
    let pw = [0, 0, 0];
    let pv = [0, 0, 0];
    adjointApply(xW, xV, [a0, a1, a2], [b0, b1, b2], pw, pv);
    a0 = pw[0];
    a1 = pw[1];
    a2 = pw[2];
    b0 = pv[0];
    b1 = pv[1];
    b2 = pv[2];
    factorial *= n + 1;
    let k = sign / factorial;
    r0 += k * a0;
    r1 += k * a1;
    r2 += k * a2;
    s0 += k * b0;
    s1 += k * b1;
    s2 += k * b2;
    let scale = Math.max(1, Math.abs(r0), Math.abs(r1), Math.abs(r2),
      Math.abs(s0), Math.abs(s1), Math.abs(s2));
    if (
      Math.max(Math.abs(k * a0), Math.abs(k * a1), Math.abs(k * a2),
        Math.abs(k * b0), Math.abs(k * b1), Math.abs(k * b2)) < 1e-16 * scale
    ) {
      break;
    }
    sign = -sign;
  }
  outW[0] = r0;
  outW[1] = r1;
  outW[2] = r2;
  outV[0] = s0;
  outV[1] = s1;
  outV[2] = s2;
  return;
}

// Invert a 6x6 matrix (row-major flat array of 36) with Gauss-Jordan
// elimination and partial pivoting. Returns null if it is singular.
function invert6(a) {
  let n = 6;
  let m = new Array(36);
  for (let i = 0; i < 36; i++) m[i] = a[i];
  let inv = new Array(36).fill(0);
  for (let i = 0; i < n; i++) inv[i * n + i] = 1;
  for (let col = 0; col < n; col++) {
    let pivot = col;
    for (let r = col + 1; r < n; r++) {
      if (Math.abs(m[r * n + col]) > Math.abs(m[pivot * n + col])) pivot = r;
    }
    let d = m[pivot * n + col];
    if (!Number.isFinite(d) || Math.abs(d) < 1e-300) return null;
    if (pivot !== col) {
      for (let j = 0; j < n; j++) {
        let tmp = m[col * n + j];
        m[col * n + j] = m[pivot * n + j];
        m[pivot * n + j] = tmp;
        tmp = inv[col * n + j];
        inv[col * n + j] = inv[pivot * n + j];
        inv[pivot * n + j] = tmp;
      }
    }
    for (let j = 0; j < n; j++) {
      m[col * n + j] /= d;
      inv[col * n + j] /= d;
    }
    for (let r = 0; r < n; r++) {
      if (r === col) continue;
      let f = m[r * n + col];
      if (f === 0) continue;
      for (let j = 0; j < n; j++) {
        m[r * n + j] -= f * m[col * n + j];
        inv[r * n + j] -= f * inv[col * n + j];
      }
    }
  }
  for (let i = 0; i < 36; i++) {
    if (!Number.isFinite(inv[i])) return null;
  }
  return inv;
}

// Assemble the full 6x6 J_r(X) one basis twist at a time (row-major, flat).
function rightJacobianMatrix(xW, xV) {
  let m = new Array(36).fill(0);
  for (let col = 0; col < 6; col++) {
    let vW = [col === 0 ? 1 : 0, col === 1 ? 1 : 0, col === 2 ? 1 : 0];
    let vV = [col === 3 ? 1 : 0, col === 4 ? 1 : 0, col === 5 ? 1 : 0];
    let oW = [0, 0, 0];
    let oV = [0, 0, 0];
    applyRightJacobian(oW, oV, xW, xV, vW, vV);
    for (let row = 0; row < 3; row++) {
      m[row * 6 + col] = oW[row];
      m[(row + 3) * 6 + col] = oV[row];
    }
  }
  return m;
}

// J_r(X)^-1 applied to a twist, via inversion of the series-built matrix.
// Returns null when the Jacobian cannot be inverted.
function applyRightJacobianInverse(outW, outV, xW, xV, yW, yV) {
  let inv = invert6(rightJacobianMatrix(xW, xV));
  if (inv === null) return false;
  for (let row = 0; row < 3; row++) {
    let base = row * 6;
    outW[row] =
      inv[base] * yW[0] + inv[base + 1] * yW[1] + inv[base + 2] * yW[2] +
      inv[base + 3] * yV[0] + inv[base + 4] * yV[1] + inv[base + 5] * yV[2];
  }
  for (let row = 0; row < 3; row++) {
    let base = (row + 3) * 6;
    outV[row] =
      inv[base] * yW[0] + inv[base + 1] * yW[1] + inv[base + 2] * yW[2] +
      inv[base + 3] * yV[0] + inv[base + 4] * yV[1] + inv[base + 5] * yV[2];
  }
  return true;
}

// Build the normalized dual quaternion for exp(X) with X = (w, v):
// rotation quaternion from the rotation vector w, translation from the SO(3)
// left Jacobian applied to v (the translation part of the SE(3) exp).
function expDualQuat(out, w, v) {
  let theta2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
  let theta = Math.sqrt(theta2);
  let q = [0, 0, 0, 1];
  if (theta < SMALL_ANGLE) {
    let half = theta * 0.5;
    let s = Math.sin(half);
    let k = theta > 0 ? s / theta : 0.5;
    q[0] = w[0] * k;
    q[1] = w[1] * k;
    q[2] = w[2] * k;
    q[3] = Math.cos(half);
  } else {
    quat.setAxisAngle(q, [w[0] / theta, w[1] / theta, w[2] / theta], theta);
  }
  // Translation of exp(X) is J_l(w) v with J_l(w) = J_r(-w).
  let negW = [-w[0], -w[1], -w[2]];
  let jl = rightJacobianSO3([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], negW);
  let t = mat3Vec([0, 0, 0], jl, v);
  fromRotationTranslation(out, q, t);
  return normalize(out, out);
}

/**
 * Rigid-body Hermite interpolation between two normalized dual quaternions.
 *
 * The curve g(u) = g0 exp(X(u)) uses a cubic Hermite polynomial X on the
 * se(3) twist coordinates with endpoint values 0 and the principal logarithm
 * of g0^-1 g1. Endpoint derivatives match the supplied body twists through
 * the SE(3) right Jacobian, so the sampled pose reproduces the animator's
 * entry/exit velocities exactly while staying on a single fixed path.
 *
 * @param {quat2} outPose receiving dual quaternion for the sampled pose
 * @param {vec3} outTwistW receiving angular velocity (rad/s, body frame)
 * @param {vec3} outTwistV receiving linear velocity (units/s, body frame)
 * @param {ReadonlyQuat2} a start dual quaternion (normalized like quat2.normalize)
 * @param {ReadonlyQuat2} b end dual quaternion (normalized like quat2.normalize)
 * @param {ReadonlyVec3} twist0W start body angular velocity
 * @param {ReadonlyVec3} twist0V start body linear velocity
 * @param {ReadonlyVec3} twist1W end body angular velocity
 * @param {ReadonlyVec3} twist1V end body linear velocity
 * @param {Number} duration interval length in seconds (must be > 0, finite)
 * @param {Number} t sample time in seconds within [0, duration]
 * @returns {quat2|null} outPose, or null when the inputs cannot be sampled
 */
export function rigidHermite(
  outPose,
  outTwistW,
  outTwistV,
  a,
  b,
  twist0W,
  twist0V,
  twist1W,
  twist1V,
  duration,
  t
) {
  // Validate everything before touching any output array.
  if (
    !outPose ||
    !outTwistW ||
    !outTwistV ||
    !a ||
    !b ||
    !twist0W ||
    !twist0V ||
    !twist1W ||
    !twist1V
  ) {
    return null;
  }
  let allFinite = isFiniteNumber(duration) && isFiniteNumber(t);
  for (let i = 0; i < 8 && allFinite; i++) {
    allFinite = isFiniteNumber(a[i]) && isFiniteNumber(b[i]);
  }
  for (
    let i = 0;
    i < 3 && allFinite;
    i++
  ) {
    allFinite =
      isFiniteNumber(twist0W[i]) &&
      isFiniteNumber(twist0V[i]) &&
      isFiniteNumber(twist1W[i]) &&
      isFiniteNumber(twist1V[i]);
  }
  if (!allFinite) return null;
  if (!(duration > 0)) return null;
  if (t < 0 || t > duration) return null;

  // A zero real quaternion cannot encode any rotation, so quat2.normalize
  // would leave it untouched; reject it explicitly.
  let realLen0 =
    a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3];
  let realLen1 =
    b[0] * b[0] + b[1] * b[1] + b[2] * b[2] + b[3] * b[3];
  if (!(realLen0 > 0) || !(realLen1 > 0)) return null;

  // Normalize with the exact quat2.normalize rules so antipodal signs and
  // any finite nonzero scaling of the same rigid body collapse together.
  let g0 = normalize([0, 0, 0, 1, 0, 0, 0, 0], a);
  let g1 = normalize([0, 0, 0, 1, 0, 0, 0, 0], b);
  for (let i = 0; i < 8; i++) {
    if (!Number.isFinite(g0[i]) || !Number.isFinite(g1[i])) return null;
  }

  // Relative transform h = g0^-1 g1 via dual-quaternion multiplication.
  let g0Inv = conjugate([0, 0, 0, 1, 0, 0, 0, 0], g0);
  let h = multiply([0, 0, 0, 1, 0, 0, 0, 0], g0Inv, g1);
  normalize(h, h);

  // Principal logarithm L = (w, v) of h.
  let qRel = [h[0], h[1], h[2], h[3]];
  quat.normalize(qRel, qRel);
  // Prefer the shortest-arc representative of the relative rotation.
  if (qRel[3] < 0) {
    qRel[0] = -qRel[0];
    qRel[1] = -qRel[1];
    qRel[2] = -qRel[2];
    qRel[3] = -qRel[3];
  }
  let cosHalf = Math.min(Math.max(qRel[3], -1), 1);
  let angle = 2 * Math.acos(cosHalf); // principal angle in [0, pi]
  if (Math.PI - angle < NEAR_PI_TOLERANCE) {
    // No unique principal branch this close to pi: refuse rather than guess.
    return null;
  }

  let tRel = getTranslation([0, 0, 0], h);
  let logW = [0, 0, 0];
  let logV = [0, 0, 0];
  if (angle < SMALL_ANGLE) {
    // Rotation vector w = 2 acos(qw)/|qv| * qv with a stable small-angle
    // coefficient; the translation must survive even when rotation vanishes.
    let qv2 = qRel[0] * qRel[0] + qRel[1] * qRel[1] + qRel[2] * qRel[2];
    let k;
    if (qv2 < 1e-20) {
      k = 1; // qv ~ 0: w stays zero, only the translation matters
    } else {
      let halfAngle = Math.acos(cosHalf);
      k = (2 * halfAngle) / Math.sqrt(qv2);
    }
    logW[0] = qRel[0] * k;
    logW[1] = qRel[1] * k;
    logW[2] = qRel[2] * k;
    // v = J_l(w)^-1 t = J_r(-w)^-1 t
    let negW = [-logW[0], -logW[1], -logW[2]];
    let tmpW = [0, 0, 0];
    if (!applyRightJacobianInverse(tmpW, logV, negW, [0, 0, 0], [0, 0, 0], tRel)) {
      return null;
    }
  } else {
    let halfAngle = angle * 0.5;
    let s = Math.sin(halfAngle);
    let axis = [qRel[0] / s, qRel[1] / s, qRel[2] / s];
    logW[0] = axis[0] * angle;
    logW[1] = axis[1] * angle;
    logW[2] = axis[2] * angle;
    let negW = [-logW[0], -logW[1], -logW[2]];
    let tmpW = [0, 0, 0];
    if (!applyRightJacobianInverse(tmpW, logV, negW, [0, 0, 0], [0, 0, 0], tRel)) {
      return null;
    }
  }
  for (let i = 0; i < 3; i++) {
    if (
      !Number.isFinite(logW[i]) ||
      !Number.isFinite(logV[i]) ||
      !Number.isFinite(tRel[i])
    ) {
      return null;
    }
  }

  // Hermite endpoint derivatives in u.
  let d0W = [duration * twist0W[0], duration * twist0W[1], duration * twist0W[2]];
  let d0V = [duration * twist0V[0], duration * twist0V[1], duration * twist0V[2]];
  let d1W = [0, 0, 0];
  let d1V = [0, 0, 0];
  if (
    !applyRightJacobianInverse(
      d1W,
      d1V,
      logW,
      logV,
      [duration * twist1W[0], duration * twist1W[1], duration * twist1W[2]],
      [duration * twist1V[0], duration * twist1V[1], duration * twist1V[2]]
    )
  ) {
    return null;
  }

  let u = t / duration;
  let u2 = u * u;
  let u3 = u2 * u;
  let h00 = 2 * u3 - 3 * u2 + 1;
  let h10 = u3 - 2 * u2 + u;
  let h01 = -2 * u3 + 3 * u2;
  let h11 = u3 - u2;

  let xW = [
    h00 * 0 + h10 * d0W[0] + h01 * logW[0] + h11 * d1W[0],
    h00 * 0 + h10 * d0W[1] + h01 * logW[1] + h11 * d1W[1],
    h00 * 0 + h10 * d0W[2] + h01 * logW[2] + h11 * d1W[2],
  ];
  let xV = [
    h10 * d0V[0] + h01 * logV[0] + h11 * d1V[0],
    h10 * d0V[1] + h01 * logV[1] + h11 * d1V[1],
    h10 * d0V[2] + h01 * logV[2] + h11 * d1V[2],
  ];

  // Polynomial derivative dX/du (not the physical twist by itself).
  let h00d = 6 * u2 - 6 * u;
  let h10d = 3 * u2 - 4 * u + 1;
  let h01d = -6 * u2 + 6 * u;
  let h11d = 3 * u2 - 2 * u;
  let dxW = [
    h10d * d0W[0] + h01d * logW[0] + h11d * d1W[0],
    h10d * d0W[1] + h01d * logW[1] + h11d * d1W[1],
    h10d * d0W[2] + h01d * logW[2] + h11d * d1W[2],
  ];
  let dxV = [
    h10d * d0V[0] + h01d * logV[0] + h11d * d1V[0],
    h10d * d0V[1] + h01d * logV[1] + h11d * d1V[1],
    h10d * d0V[2] + h01d * logV[2] + h11d * d1V[2],
  ];

  // Actual body twist V(t) = (1/duration) J_r(X) dX/du.
  let bodyW = [0, 0, 0];
  let bodyV = [0, 0, 0];
  applyRightJacobian(bodyW, bodyV, xW, xV, dxW, dxV);
  let invDur = 1 / duration;
  bodyW[0] *= invDur;
  bodyW[1] *= invDur;
  bodyW[2] *= invDur;
  bodyV[0] *= invDur;
  bodyV[1] *= invDur;
  bodyV[2] *= invDur;

  // Pose g(u) = g0 exp(X(u)).
  let expDQ = expDualQuat([0, 0, 0, 1, 0, 0, 0, 0], xW, xV);
  let pose = multiply([0, 0, 0, 1, 0, 0, 0, 0], g0, expDQ);
  normalize(pose, pose);
  for (let i = 0; i < 8; i++) {
    if (!Number.isFinite(pose[i])) return null;
  }
  for (let i = 0; i < 3; i++) {
    if (!Number.isFinite(bodyW[i]) || !Number.isFinite(bodyV[i])) return null;
  }

  // Only commit results after every computation has succeeded, so failed
  // calls leave the caller's output arrays untouched.
  for (let i = 0; i < 8; i++) outPose[i] = pose[i];
  for (let i = 0; i < 3; i++) {
    outTwistW[i] = bodyW[i];
    outTwistV[i] = bodyV[i];
  }
  return outPose;
}

/**
 * World-frame velocity of a local point on the rigid body.
 *
 * For a body-frame point p and body twist (omega, v), the world velocity of
 * the point is R (omega x p + v), with R the rotation of the current pose.
 *
 * @param {vec3} out receiving world-space velocity
 * @param {ReadonlyQuat2} pose current normalized dual quaternion
 * @param {ReadonlyVec3} twistW body angular velocity
 * @param {ReadonlyVec3} twistV body linear velocity
 * @param {ReadonlyVec3} point body-frame point offset from the tool origin
 * @returns {vec3|null} out, or null on invalid/non-finite arguments
 */
export function rigidPointVelocity(out, pose, twistW, twistV, point) {
  if (!out || !pose || !twistW || !twistV || !point) return null;
  for (let i = 0; i < 8; i++) {
    if (!isFiniteNumber(pose[i])) return null;
  }
  for (let i = 0; i < 3; i++) {
    if (
      !isFiniteNumber(twistW[i]) ||
      !isFiniteNumber(twistV[i]) ||
      !isFiniteNumber(point[i])
    ) {
      return null;
    }
  }
  let q = [pose[0], pose[1], pose[2], pose[3]];
  let realLen2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
  if (!(realLen2 > 0)) return null;
  quat.normalize(q, q);
  let local = [0, 0, 0];
  vec3.cross(local, twistW, point);
  local[0] += twistV[0];
  local[1] += twistV[1];
  local[2] += twistV[2];
  vec3.transformQuat(out, local, q);
  if (!Number.isFinite(out[0]) || !Number.isFinite(out[1]) || !Number.isFinite(out[2])) {
    return null;
  }
  return out;
}
