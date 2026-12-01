import { Object3D } from './Object3D.js';
import { Vector3 } from '../math/Vector3.js';
import { Matrix4 } from '../math/Matrix4.js';
import { Box3 } from '../math/Box3.js';

const _invMatrix = new Matrix4();
const _localPoint = new Vector3();
const _localExit = new Vector3();
const _worldExit = new Vector3();
const _worldCapture = new Vector3();
const _corner = new Vector3();

function isFinitePositiveVector3(v) {
	return v && v.isVector3 === true
		&& Number.isFinite(v.x) && v.x > 0
		&& Number.isFinite(v.y) && v.y > 0
		&& Number.isFinite(v.z) && v.z > 0;
}

function isFiniteVector3(v) {
	return v && v.isVector3 === true
		&& Number.isFinite(v.x)
		&& Number.isFinite(v.y)
		&& Number.isFinite(v.z);
}

/**
 * A local reflection volume.
 * It defines an oriented box in world space whose indirect specular radiance
 * is sampled from a borrowed {@link TextureCube} probe, instead of the
 * scene-wide environment cubemap.
 *
 * The cubemap texture is only borrowed: the volume never uploads, disposes or
 * otherwise owns it.
 * @extends Object3D
 */
class ReflectionVolume extends Object3D {

	/**
	 * Create a ReflectionVolume.
	 * Remember to call {@link Object3D#updateMatrix} before sampling, as with any other node.
	 * @param {TextureCube} texture - The borrowed linear-encoded cubemap used by this volume.
	 * @param {Vector3} halfSize - Positive finite half extents of the local box. Copied.
	 * @param {number} [blendStart=0.8] - Normalized radius where the blend starts, in [0, 1).
	 */
	constructor(texture, halfSize, blendStart = 0.8) {
		super();

		if (!texture || texture.isTextureCube !== true) {
			throw new RangeError('ReflectionVolume: texture must be a TextureCube.');
		}

		if (!isFinitePositiveVector3(halfSize)) {
			throw new RangeError('ReflectionVolume: halfSize must be a finite positive Vector3.');
		}

		if (!Number.isFinite(blendStart) || blendStart < 0 || blendStart >= 1) {
			throw new RangeError('ReflectionVolume: blendStart must be a finite number in [0, 1).');
		}

		/**
		 * The borrowed cubemap sampled inside this volume.
		 * @type {TextureCube}
		 */
		this.texture = texture;

		/**
		 * The copied half extents of the local box [-halfSize, +halfSize].
		 * @type {Vector3}
		 */
		this.halfSize = halfSize.clone();

		/**
		 * The normalized radius where the outer blend starts.
		 * @type {number}
		 */
		this.blendStart = blendStart;

		/**
		 * The probe capture position in local space.
		 * Modifiable, but it must stay strictly inside the local box.
		 * @type {Vector3}
		 */
		this.capturePosition = new Vector3(0, 0, 0);
	}

	/**
	 * Compute the world-space axis aligned box of this volume by transforming
	 * the eight local box corners with the world matrix.
	 * @param {Box3} [target] - The result box.
	 * @returns {Box3}
	 */
	getWorldBox(target = new Box3()) {
		const h = this.halfSize;
		const m = this.worldMatrix;

		target.makeEmpty();

		for (let ix = 0; ix < 2; ix++) {
			for (let iy = 0; iy < 2; iy++) {
				for (let iz = 0; iz < 2; iz++) {
					_corner.set(
						ix ? h.x : -h.x,
						iy ? h.y : -h.y,
						iz ? h.z : -h.z
					).applyMatrix4(m);
					target.expandByPoint(_corner);
				}
			}
		}

		return target;
	}

	/**
	 * Sample the volume for a world point and a world reflection direction.
	 * The input vectors are never modified.
	 * @param {Vector3} worldPoint - The fragment world position.
	 * @param {Vector3} worldDirection - A finite, non-zero world direction.
	 * @returns {{weight:number, direction:number[]}} An owned result, the direction is a unit array.
	 */
	sample(worldPoint, worldDirection) {
		if (!isFiniteVector3(worldPoint)) {
			throw new RangeError('ReflectionVolume.sample: worldPoint must be a finite Vector3.');
		}
		if (!isFiniteVector3(worldDirection) ||
			(worldDirection.x === 0 && worldDirection.y === 0 && worldDirection.z === 0)) {
			throw new RangeError('ReflectionVolume.sample: worldDirection must be a finite, non-zero Vector3.');
		}
		if (!isFiniteVector3(this.capturePosition)) {
			throw new RangeError('ReflectionVolume.sample: capturePosition must be a finite Vector3.');
		}

		const h = this.halfSize;

		// The capture position must stay strictly inside the local box.
		const cr = Math.max(
			Math.abs(this.capturePosition.x) / h.x,
			Math.abs(this.capturePosition.y) / h.y,
			Math.abs(this.capturePosition.z) / h.z
		);
		if (!(cr < 1)) {
			throw new RangeError('ReflectionVolume.sample: capturePosition must be strictly inside the box.');
		}

		const det = this.worldMatrix.determinant();
		if (!Number.isFinite(det) || det === 0) {
			throw new RangeError('ReflectionVolume.sample: worldMatrix is singular or invalid.');
		}

		_invMatrix.copy(this.worldMatrix).invert();

		// Transform the point into local space.
		_localPoint.copy(worldPoint).applyMatrix4(_invMatrix);

		const r = Math.max(
			Math.abs(_localPoint.x) / h.x,
			Math.abs(_localPoint.y) / h.y,
			Math.abs(_localPoint.z) / h.z
		);

		const weight = Math.min(1, Math.max(0, (1 - r) / (1 - this.blendStart)));

		if (weight === 0) {
			const len = worldDirection.getLength();
			return {
				weight: 0,
				direction: [
					worldDirection.x / len,
					worldDirection.y / len,
					worldDirection.z / len
				]
			};
		}

		// Transform the direction with the same inverse affine transform.
		// It must NOT be normalized here, otherwise the ray parameter breaks.
		const e = _invMatrix.elements;
		const dx = e[0] * worldDirection.x + e[4] * worldDirection.y + e[8] * worldDirection.z;
		const dy = e[1] * worldDirection.x + e[5] * worldDirection.y + e[9] * worldDirection.z;
		const dz = e[2] * worldDirection.x + e[6] * worldDirection.y + e[10] * worldDirection.z;

		// First non-negative exit parameter of the local ray against the local box.
		// With weight > 0 the local point is strictly inside the box, so slab tFar values
		// are the exit parameters and the smallest one is the first exit.
		let tExit = Infinity;
		const axes = [
			[_localPoint.x, dx, h.x],
			[_localPoint.y, dy, h.y],
			[_localPoint.z, dz, h.z]
		];
		for (let i = 0; i < 3; i++) {
			const p = axes[i][0], d = axes[i][1], bound = axes[i][2];
			if (d === 0) continue; // parallel component, no exit on this axis
			const t1 = (-bound - p) / d;
			const t2 = (bound - p) / d;
			const tFar = Math.max(t1, t2);
			if (tFar < tExit) tExit = tFar;
		}

		if (!(tExit >= 0) || !Number.isFinite(tExit)) {
			throw new RangeError('ReflectionVolume.sample: ray has no valid box exit.');
		}

		_localExit.set(
			_localPoint.x + tExit * dx,
			_localPoint.y + tExit * dy,
			_localPoint.z + tExit * dz
		);

		_worldExit.copy(_localExit).applyMatrix4(this.worldMatrix);
		_worldCapture.copy(this.capturePosition).applyMatrix4(this.worldMatrix);

		_worldExit.sub(_worldCapture);

		const outLen = _worldExit.getLength();
		if (!Number.isFinite(outLen) || outLen === 0) {
			throw new RangeError('ReflectionVolume.sample: corrected direction is invalid.');
		}

		return {
			weight: weight,
			direction: [
				_worldExit.x / outLen,
				_worldExit.y / outLen,
				_worldExit.z / outLen
			]
		};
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
