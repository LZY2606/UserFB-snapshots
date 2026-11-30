import { Object3D } from './Object3D.js';
import { Vector3 } from '../math/Vector3.js';
import { Box3 } from '../math/Box3.js';
import { Matrix4 } from '../math/Matrix4.js';

const _inverseMatrix = new Matrix4();
const _localPoint = new Vector3();
const _localDirection = new Vector3();
const _localExit = new Vector3();
const _worldExit = new Vector3();
const _worldCapture = new Vector3();
const _worldDirection = new Vector3();
const _localBox = new Box3();

function isFiniteNumber(value) {
	return typeof value === 'number' && Number.isFinite(value);
}

function checkAffineMatrix(matrix) {
	const e = matrix.elements;

	for (let i = 0; i < 16; i++) {
		if (!isFiniteNumber(e[i])) {
			throw new RangeError('ReflectionVolume: worldMatrix contains non-finite values.');
		}
	}

	const a = e[0], b = e[4], c = e[8];
	const d = e[1], f = e[5], g = e[9];
	const h = e[2], k = e[6], l = e[10];

	const determinant = a * (f * l - g * k) - b * (d * l - g * h) + c * (d * k - f * h);

	if (!isFiniteNumber(determinant) || determinant === 0) {
		throw new RangeError('ReflectionVolume: worldMatrix must be an invertible affine transform.');
	}
}

/**
 * A local reflection volume describing a box-shaped region of the world.
 *
 * The local box is defined by `[-halfSize, +halfSize]`. Its world box is
 * obtained by transforming that local box with the object's `worldMatrix`.
 * Callers are expected to call {@link Object3D#updateMatrix} before using it,
 * exactly like any other scene node.
 *
 * A volume borrows a {@link TextureCube}. It never disposes or otherwise owns
 * the texture.
 * @extends Object3D
 */
class ReflectionVolume extends Object3D {

	/**
	 * @param {TextureCube} texture - The borrowed cubemap.
	 * @param {Vector3} halfSize - Positive finite local half extents.
	 * @param {number} [blendStart=0.8] - Normalized distance in [0, 1) where blending starts.
	 */
	constructor(texture, halfSize, blendStart = 0.8) {
		super();

		if (!texture || texture.isTextureCube !== true) {
			throw new RangeError('ReflectionVolume: texture must be a TextureCube.');
		}

		if (!halfSize ||
			!isFiniteNumber(halfSize.x) || !isFiniteNumber(halfSize.y) || !isFiniteNumber(halfSize.z) ||
			halfSize.x <= 0 || halfSize.y <= 0 || halfSize.z <= 0) {
			throw new RangeError('ReflectionVolume: halfSize must be a positive finite Vector3.');
		}

		if (!isFiniteNumber(blendStart) || blendStart < 0 || blendStart >= 1) {
			throw new RangeError('ReflectionVolume: blendStart must be a finite number in [0, 1).');
		}

		/**
		 * The borrowed cubemap used by this volume.
		 * @type {TextureCube}
		 * @readonly
		 */
		this.texture = texture;

		/**
		 * Local half extents of the volume box.
		 * These values are copied from the constructor argument.
		 * @type {Vector3}
		 * @readonly
		 */
		this.halfSize = new Vector3(halfSize.x, halfSize.y, halfSize.z);

		/**
		 * Normalized distance where the blend-out starts.
		 * @type {number}
		 * @readonly
		 */
		this.blendStart = blendStart;

		/**
		 * Capture position in local space. It must be strictly inside the box.
		 * The vector may be mutated, so it is validated whenever it is used.
		 * @type {Vector3}
		 */
		this.capturePosition = new Vector3();
	}

	/**
	 * Get the world-space AABB of this volume.
	 * @param {Box3} [target] - The target box.
	 * @returns {Box3} The target box.
	 */
	getWorldBox(target = new Box3()) {
		if (!this.halfSize) {
			return target.makeEmpty();
		}

		_localBox.min.copy(this.halfSize).multiplyScalar(-1);
		_localBox.max.copy(this.halfSize);
		target.copy(_localBox).applyMatrix4(this.worldMatrix);

		return target;
	}

	/**
	 * Get the world-space capture position.
	 * @param {Vector3} [target] - The target vector.
	 * @returns {Vector3} The target vector.
	 */
	getWorldCapturePosition(target = new Vector3()) {
		return target.copy(this.capturePosition).applyMatrix4(this.worldMatrix);
	}

	/**
	 * Sample this volume for a world-space point and reflected world direction.
	 *
	 * The returned object and its direction array are owned by the caller.
	 * Neither input vector is written.
	 * @param {Vector3} worldPoint - The world-space fragment position.
	 * @param {Vector3} worldDirection - The world-space reflected direction.
	 * @returns {{weight: number, direction: number[]}} The volume weight and corrected cubemap direction.
	 */
	sample(worldPoint, worldDirection) {
		if (!worldPoint ||
			!isFiniteNumber(worldPoint.x) || !isFiniteNumber(worldPoint.y) || !isFiniteNumber(worldPoint.z)) {
			throw new RangeError('ReflectionVolume.sample: worldPoint must be finite.');
		}

		if (!worldDirection) {
			throw new RangeError('ReflectionVolume.sample: worldDirection must be a finite non-zero vector.');
		}

		const dx = worldDirection.x, dy = worldDirection.y, dz = worldDirection.z;
		if (!isFiniteNumber(dx) || !isFiniteNumber(dy) || !isFiniteNumber(dz)) {
			throw new RangeError('ReflectionVolume.sample: worldDirection must be a finite non-zero vector.');
		}

		const directionLengthSq = dx * dx + dy * dy + dz * dz;
		if (!(directionLengthSq > 0) || !Number.isFinite(directionLengthSq)) {
			throw new RangeError('ReflectionVolume.sample: worldDirection must be a finite non-zero vector.');
		}

		const capturePosition = this.capturePosition;
		if (!capturePosition ||
			!isFiniteNumber(capturePosition.x) || !isFiniteNumber(capturePosition.y) || !isFiniteNumber(capturePosition.z)) {
			throw new RangeError('ReflectionVolume.sample: capturePosition must be finite.');
		}

		const halfSize = this.halfSize;
		if (Math.abs(capturePosition.x) >= halfSize.x ||
			Math.abs(capturePosition.y) >= halfSize.y ||
			Math.abs(capturePosition.z) >= halfSize.z) {
			throw new RangeError('ReflectionVolume.sample: capturePosition must be strictly inside the volume box.');
		}

		const worldMatrix = this.worldMatrix;
		checkAffineMatrix(worldMatrix);

		_inverseMatrix.copy(worldMatrix).invert();

		_localPoint.set(worldPoint.x, worldPoint.y, worldPoint.z).applyMatrix4(_inverseMatrix);

		const r = Math.max(
			Math.abs(_localPoint.x) / halfSize.x,
			Math.abs(_localPoint.y) / halfSize.y,
			Math.abs(_localPoint.z) / halfSize.z
		);

		const weight = Math.min(1, Math.max(0, (1 - r) / (1 - this.blendStart)));

		if (weight === 0) {
			const invLength = 1 / Math.sqrt(directionLengthSq);
			return { weight: 0, direction: [dx * invLength, dy * invLength, dz * invLength] };
		}

		// Transform the direction with the inverse linear part only.
		// It must NOT be normalized: the ray parameter has to stay identical
		// to the corresponding world-space ray.
		const e = _inverseMatrix.elements;
		_localDirection.set(
			e[0] * dx + e[4] * dy + e[8] * dz,
			e[1] * dx + e[5] * dy + e[9] * dz,
			e[2] * dx + e[6] * dy + e[10] * dz
		);

		// First non-negative exit of the local box along the ray.
		let tExit = Infinity;

		if (_localDirection.x !== 0) {
			const t0 = (-halfSize.x - _localPoint.x) / _localDirection.x;
			const t1 = (halfSize.x - _localPoint.x) / _localDirection.x;
			tExit = Math.min(tExit, Math.max(t0, t1));
		}
		if (_localDirection.y !== 0) {
			const t0 = (-halfSize.y - _localPoint.y) / _localDirection.y;
			const t1 = (halfSize.y - _localPoint.y) / _localDirection.y;
			tExit = Math.min(tExit, Math.max(t0, t1));
		}
		if (_localDirection.z !== 0) {
			const t0 = (-halfSize.z - _localPoint.z) / _localDirection.z;
			const t1 = (halfSize.z - _localPoint.z) / _localDirection.z;
			tExit = Math.min(tExit, Math.max(t0, t1));
		}

		const fallbackLength = 1 / Math.sqrt(directionLengthSq);

		if (!Number.isFinite(tExit)) {
			return { weight, direction: [dx * fallbackLength, dy * fallbackLength, dz * fallbackLength] };
		}

		if (tExit < 0) tExit = 0;

		_localExit.set(
			_localPoint.x + tExit * _localDirection.x,
			_localPoint.y + tExit * _localDirection.y,
			_localPoint.z + tExit * _localDirection.z
		);

		_worldExit.copy(_localExit).applyMatrix4(worldMatrix);
		_worldCapture.copy(capturePosition).applyMatrix4(worldMatrix);

		let ex = _worldExit.x - _worldCapture.x;
		let ey = _worldExit.y - _worldCapture.y;
		let ez = _worldExit.z - _worldCapture.z;

		const length = Math.sqrt(ex * ex + ey * ey + ez * ez);
		if (!(length > 0) || !Number.isFinite(length)) {
			return { weight, direction: [dx * fallbackLength, dy * fallbackLength, dz * fallbackLength] };
		}

		ex /= length;
		ey /= length;
		ez /= length;

		return { weight, direction: [ex, ey, ez] };
	}

}

/**
 * This flag can be used for type testing.
 * @readonly
 * @type {boolean}
 * @default true
 */
ReflectionVolume.prototype.isReflectionVolume = true;

export { ReflectionVolume };
