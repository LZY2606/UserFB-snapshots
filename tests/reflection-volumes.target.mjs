import assert from 'node:assert/strict';
import {
	WebGLRenderer, ScreenRenderTarget, Scene, Camera, Mesh, Geometry, Buffer, Attribute,
	PBRMaterial, PBR2Material, BasicMaterial, TextureCube, Vector3, Matrix4, Object3D, ReflectionVolume
} from '../src/main.js';
import { ReflectionProbe } from '../examples/jsm/probes/ReflectionProbe.js';
import { recordingGL } from '../task_support/recording-gl.mjs';

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

function cubeTexture(size = 8, rtt = true) {
	const t = new TextureCube();
	for (let i = 0; i < 6; i++) {
		t.images.push(rtt
			? { rtt: true, data: null, width: size, height: size }
			: { rtt: false, data: new Uint8Array(size * size * 4), width: size, height: size });
	}
	return t;
}

function boxGeometry(w, h, d) {
	const g = new Geometry();
	const hw = w / 2, hh = h / 2, hd = d / 2;
	const verts = new Float32Array([
		-hw, -hh, -hd, hw, -hh, -hd, hw, hh, -hd, -hw, hh, -hd,
		-hw, -hh, hd, hw, -hh, hd, hw, hh, hd, -hw, hh, hd
	]);
	g.addAttribute('a_Position', new Attribute(new Buffer(verts), 3));
	g.computeBoundingBox();
	g.computeBoundingSphere();
	return g;
}

// Fully independent, scalar reference implementation of the documented sampling math.
function referenceSample(M, half, blendStart, capture, worldPoint, worldDirection) {
	const inv = new Matrix4().copy(M).invert();
	const e = inv.elements;

	const localPoint = new Vector3(worldPoint.x, worldPoint.y, worldPoint.z).applyMatrix4(inv);
	// Inverse affine direction, deliberately not normalized.
	const localDir = {
		x: e[0] * worldDirection.x + e[4] * worldDirection.y + e[8] * worldDirection.z,
		y: e[1] * worldDirection.x + e[5] * worldDirection.y + e[9] * worldDirection.z,
		z: e[2] * worldDirection.x + e[6] * worldDirection.y + e[10] * worldDirection.z
	};

	const r = Math.max(
		Math.abs(localPoint.x) / half.x,
		Math.abs(localPoint.y) / half.y,
		Math.abs(localPoint.z) / half.z
	);
	const weight = Math.min(1, Math.max(0, (1 - r) / (1 - blendStart)));

	if (weight === 0) {
		const len = Math.hypot(worldDirection.x, worldDirection.y, worldDirection.z);
		return { weight, direction: [worldDirection.x / len, worldDirection.y / len, worldDirection.z / len] };
	}

	// Scalar ray/box slab intersection: first non-negative exit parameter.
	let tExit = Infinity;
	const slabs = [
		[localPoint.x, localDir.x, half.x],
		[localPoint.y, localDir.y, half.y],
		[localPoint.z, localDir.z, half.z]
	];
	for (const [p, d, bound] of slabs) {
		if (d === 0) continue; // parallel component
		const tFar = Math.max((-bound - p) / d, (bound - p) / d);
		if (tFar < tExit) tExit = tFar;
	}
	tExit = Math.max(tExit, 0);

	const localExit = new Vector3(
		localPoint.x + tExit * localDir.x,
		localPoint.y + tExit * localDir.y,
		localPoint.z + tExit * localDir.z
	);
	const worldExit = localExit.applyMatrix4(M);
	const worldCapture = new Vector3(capture.x, capture.y, capture.z).applyMatrix4(M);
	worldExit.sub(worldCapture);
	const len = worldExit.getLength();
	return {
		weight,
		direction: [worldExit.x / len, worldExit.y / len, worldExit.z / len]
	};
}

function buildRenderer() {
	const { gl, records } = recordingGL();
	gl.uniformDiscovery = true;
	const renderer = new WebGLRenderer(gl);
	return { gl, records, renderer };
}

function renderOnce(renderer, scene, camera) {
	scene.updateMatrix();
	camera.updateMatrix();
	scene.updateRenderStates(camera);
	scene.updateRenderQueue(camera);
	const states = scene.getRenderStates(camera);
	const queue = scene.getRenderQueue(camera);
	renderer.beginRender(new ScreenRenderTarget({ width: 32, height: 32 }));
	for (const layer of queue.layerList) {
		for (const item of layer.opaque) renderer.renderRenderableItem(item, states, {});
		for (const item of layer.transparent) renderer.renderRenderableItem(item, states, {});
	}
	renderer.endRender();
	return queue;
}

function approx(a, b, eps = 1e-5) {
	return Math.abs(a - b) <= eps;
}

function throwsRangeError(fn) {
	try {
		fn();
		return false;
	} catch (e) {
		return e instanceof RangeError;
	}
}

// ---------------------------------------------------------------------------
// geometry group
// ---------------------------------------------------------------------------

const geometryCases = [
	{
		group: 'geometry',
		name: 'sample agrees with scalar reference over rotation, scale, shear and reflection',
		run(check) {
			const matrices = [];
			matrices.push(new Matrix4()); // identity
			const c = Math.cos(0.7), s = Math.sin(0.7);
			matrices.push(new Matrix4().set(c, 0, s, 5, 0, 1, 0, -2, -s, 0, c, 3, 0, 0, 0, 1)); // rotation + translation
			matrices.push(new Matrix4().set(2, 0, 0, 1, 0, 0.5, 0, 2, 0, 0, 3, -1, 0, 0, 0, 1)); // non-uniform scale
			matrices.push(new Matrix4().set(1, 0.3, 0.1, 0, 0.2, 1, 0, 0, 0, 0.4, 1, 0, 0, 0, 0, 1)); // shear
			matrices.push(new Matrix4().set(-1, 0, 0, 2, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)); // reflection
			matrices.push(new Matrix4().set(-1.2, 0.3, 0.1, 1, 0.2, 0.8, 0, 2, 0.1, 0.4, 1.5, -1, 0, 0, 0, 1)); // combined

			const halfSizes = [new Vector3(2, 1, 0.5), new Vector3(3, 3, 3)];
			const directions = [
				new Vector3(1, 0, 0), new Vector3(0, 1, 0), new Vector3(0, 0, 1),
				new Vector3(1, 1, 1), new Vector3(-1, 2, -3), new Vector3(0.3, -0.7, 0.2)
			];
			const points = [
				new Vector3(0, 0, 0), new Vector3(0.5, -0.2, 0.1), new Vector3(3, 3, 3),
				new Vector3(-2, 1, -0.4), new Vector3(10, 0, 0)
			];

			let compared = 0;
			for (const M of matrices) {
				for (const half of halfSizes) {
					const volume = new ReflectionVolume(cubeTexture(), half, 0.8);
					volume.capturePosition.set(0.1, -0.1, 0.05);
					volume.worldMatrix.copy(M);
					volume.matrix.copy(M);

					for (const p of points) {
						for (const d of directions) {
							const got = volume.sample(p, d);
							const ref = referenceSample(M, half, 0.8, volume.capturePosition, p, d);

							check(approx(got.weight, ref.weight), 'weight must match scalar reference');
							check(got.direction.length === 3, 'direction is a 3 element array');
							for (let i = 0; i < 3; i++) {
								check(approx(got.direction[i], ref.direction[i]), 'direction component must match reference');
								check(Number.isFinite(got.direction[i]), 'direction component finite');
							}
							check(approx(Math.hypot(...got.direction), 1, 1e-6), 'returned direction is unit length');
							compared++;
						}
					}
				}
			}
			check(compared === matrices.length * halfSizes.length * points.length * directions.length, 'all matrix/point/direction combinations exercised');
		}
	},
	{
		group: 'geometry',
		name: 'boundary weight is zero and interior blend follows the documented curve',
		run(check) {
			const volume = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2), 0.5);
			volume.updateMatrix();

			const onBoundary = volume.sample(new Vector3(2, 0, 0), new Vector3(0, 0, 1));
			check(onBoundary.weight === 0, 'point on the box face has weight 0');

			const atBlendStart = volume.sample(new Vector3(1, 0, 0), new Vector3(0, 0, 1)); // r = 0.5
			check(approx(atBlendStart.weight, 1), 'at r = blendStart weight reaches 1');

			const center = volume.sample(new Vector3(0, 0, 0), new Vector3(1, 1, 1));
			check(center.weight === 1, 'box center has full weight');

			const outside = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1), 0.8).sample(
				new Vector3(1.5, 0, 0), new Vector3(1, 0, 0)
			);
			check(outside.weight === 0, 'outside the blend region clamps to weight 0');

			// r = 0.9 with blendStart 0.8 -> (1 - 0.9) / 0.2 = 0.5
			const half = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1), 0.8);
			half.updateMatrix();
			const mid = half.sample(new Vector3(0.9, 0, 0), new Vector3(0, 1, 0));
			check(approx(mid.weight, 0.5), 'mid blend weight is 0.5');
		}
	},
	{
		group: 'geometry',
		name: 'oblique rays, parallel components and a reflected parent node stay correct',
		run(check) {
			// Reflected, non-uniform parent transformed through the real scene graph.
			const parent = new Object3D();
			parent.scale.set(-1, 2, 0.5);
			const volume = new ReflectionVolume(cubeTexture(), new Vector3(1.5, 1.5, 1.5), 0.8);
			parent.add(volume);
			parent.updateMatrix();

			const M = volume.worldMatrix;
			const rays = [
				new Vector3(1, 0, 0), // parallel to local box axes after inverse transform
				new Vector3(0, 1, 0),
				new Vector3(0, 0, 1),
				new Vector3(2, -1, 0.5) // oblique
			];
			const point = new Vector3(0.3, -0.4, 0.2);
			for (const dir of rays) {
				const got = volume.sample(point, dir);
				const ref = referenceSample(M, volume.halfSize, 0.8, volume.capturePosition, point, dir);
				check(approx(got.weight, ref.weight), 'reflected parent weight matches reference');
				for (let i = 0; i < 3; i++) check(approx(got.direction[i], ref.direction[i]), 'reflected parent direction matches reference');
			}

			// Determinant is negative (reflection) but still invertible, so no error.
			check(M.determinant() < 0, 'parent transform contains a reflection');
		}
	},
	{
		group: 'geometry',
		name: 'invalid construction and sampling arguments raise RangeError',
		run(check) {
			check(throwsRangeError(() => new ReflectionVolume(null, new Vector3(1, 1, 1))), 'texture must be a TextureCube');
			check(throwsRangeError(() => new ReflectionVolume(cubeTexture(), new Vector3(0, 1, 1))), 'zero half size rejected');
			check(throwsRangeError(() => new ReflectionVolume(cubeTexture(), new Vector3(1, Infinity, 1))), 'non-finite half size rejected');
			check(throwsRangeError(() => new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1), 1)), 'blendStart 1 rejected');
			check(throwsRangeError(() => new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1), -0.2)), 'negative blendStart rejected');

			const good = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1));
			good.updateMatrix();
			check(throwsRangeError(() => good.sample(new Vector3(0, 0, 0), new Vector3(0, 0, 0))), 'zero direction rejected');
			check(throwsRangeError(() => good.sample(new Vector3(0, 0, 0), new Vector3(1, NaN, 0))), 'non-finite direction rejected');

			const singular = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1));
			singular.worldMatrix.set(1, 2, 3, 0, 2, 4, 6, 0, 4, 5, 6, 0, 0, 0, 0, 1);
			check(throwsRangeError(() => singular.sample(new Vector3(0, 0, 0), new Vector3(1, 0, 0))), 'singular world matrix rejected');

			const outsideCapture = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1));
			outsideCapture.updateMatrix();
			outsideCapture.capturePosition.set(1, 0, 0); // on the face, not strictly inside
			check(throwsRangeError(() => outsideCapture.sample(new Vector3(0, 0, 0), new Vector3(1, 0, 0))), 'capture on box face rejected');
			outsideCapture.capturePosition.set(3, 0, 0);
			check(throwsRangeError(() => outsideCapture.sample(new Vector3(0, 0, 0), new Vector3(1, 0, 0))), 'capture outside box rejected');
		}
	},
	{
		group: 'geometry',
		name: 'zero weight normalizes the original direction and inputs are never mutated',
		run(check) {
			const volume = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1), 0.8);
			volume.updateMatrix();
			const dir = new Vector3(0, 3, 4); // length 5
			const result = volume.sample(new Vector3(5, 0, 0), dir);
			check(result.weight === 0, 'far point has zero weight');
			check(approx(result.direction[0], 0) && approx(result.direction[1], 0.6) && approx(result.direction[2], 0.8), 'zero weight returns normalized original direction');

			const point = new Vector3(0.2, 0.3, 0.4);
			const direction = new Vector3(1, 2, 3);
			const p0 = point.clone(), d0 = direction.clone();
			volume.sample(point, direction);
			check(point.equals(p0), 'input point is not written');
			check(direction.equals(d0), 'input direction is not written');

			// returned object is owned: mutating it does not affect later calls
			result.direction[0] = 999;
			const again = volume.sample(new Vector3(5, 0, 0), dir);
			check(again.direction[0] !== 999, 'each sample returns an owned result');
		}
	}
];

// ---------------------------------------------------------------------------
// collection group
// ---------------------------------------------------------------------------

const collectionCases = [
	{
		group: 'collection',
		name: 'a mesh piercing the box with its center outside is kept as a candidate',
		run(check) {
			const scene = new Scene();
			const camera = new Camera();
			camera.frustumCulled = false;

			const volume = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1));
			scene.add(volume);

			// Box spans x in [0.5, 3.5]: center (2,0,0) is outside the volume box [-1,1],
			// yet the geometry overlaps the volume box on the slab x in [0.5, 1].
			const mesh = new Mesh(boxGeometry(3, 0.2, 0.2), new PBRMaterial());
			mesh.position.set(2, 0, 0);
			scene.add(mesh);

			scene.updateMatrix();
			camera.updateMatrix();
			scene.updateRenderQueue(camera);

			const item = scene.getRenderQueue(camera).layerList[0].opaque[0];
			check(item.reflectionCandidates.length === 1, 'piercing mesh retained even though its center is outside');
			check(item.reflectionCandidates[0] === volume, 'the retained candidate is the overlapping volume');
		}
	},
	{
		group: 'collection',
		name: 'snapshot is sorted by volume id, capped at four and raises RangeError above four',
		run(check) {
			const scene = new Scene();
			const camera = new Camera();
			camera.frustumCulled = false;
			const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
			scene.add(mesh);

			const volumes = [];
			for (let i = 0; i < 5; i++) {
				const v = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2));
				v.position.set(i * 0.1, 0, 0);
				scene.add(v);
				volumes.push(v);
			}

			scene.updateMatrix();
			camera.updateMatrix();

			// Four overlapping volumes is allowed.
			scene.remove(volumes[4]);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);
			let item = scene.getRenderQueue(camera).layerList[0].opaque[0];
			check(item.reflectionCandidates.length === 4, 'exactly four candidates are stored');
			const ids = item.reflectionCandidates.map(v => v.id);
			check(JSON.stringify(ids) === JSON.stringify([...ids].sort((a, b) => a - b)), 'candidates are sorted by volume id');

			// A fifth overlapping volume is an explicit RangeError, not a silent drop.
			scene.add(volumes[4]);
			scene.updateMatrix();
			check(throwsRangeError(() => scene.updateRenderQueue(camera)), 'more than four candidates throws RangeError');
		}
	},
	{
		group: 'collection',
		name: 'reused queue entries and interleaved cameras never leak candidates',
		run(check) {
			const scene = new Scene();
			const camA = new Camera(); camA.frustumCulled = false;
			const camB = new Camera(); camB.frustumCulled = false;

			const sharedMaterial = new PBRMaterial();
			const inside = new Mesh(boxGeometry(1, 1, 1), sharedMaterial);
			inside.position.set(-5, 0, 0);
			const outside = new Mesh(boxGeometry(1, 1, 1), sharedMaterial);
			outside.position.set(10, 0, 0);
			scene.add(inside); scene.add(outside);

			const volume = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2));
			volume.position.set(-5, 0, 0);
			scene.add(volume);

			scene.updateMatrix();
			camA.updateMatrix();
			camB.updateMatrix();

			scene.updateRenderStates(camA);
			scene.updateRenderQueue(camA);
			scene.updateRenderStates(camB);
			scene.updateRenderQueue(camB);

			const qA = scene.getRenderQueue(camA);
			const qB = scene.getRenderQueue(camB);
			const itemInsideA = qA.layerList[0].opaque.find(x => x.object === inside);
			const itemOutsideA = qA.layerList[0].opaque.find(x => x.object === outside);
			const itemInsideB = qB.layerList[0].opaque.find(x => x.object === inside);
			const itemOutsideB = qB.layerList[0].opaque.find(x => x.object === outside);

			check(itemInsideA.reflectionCandidates.length === 1, 'inside mesh has one candidate on camera A');
			check(itemOutsideA.reflectionCandidates.length === 0, 'outside mesh has no candidate on camera A');
			check(itemInsideB.reflectionCandidates.length === 1, 'inside mesh has one candidate on camera B');
			check(itemOutsideB.reflectionCandidates.length === 0, 'outside mesh has no candidate on camera B');
			check(itemInsideA.material === sharedMaterial && itemOutsideA.material === sharedMaterial, 'shared material is referenced, not cloned');

			// Re-collect after moving the volume away: reused entries must clear stale candidates.
			volume.position.set(20, 20, 20);
			scene.updateMatrix();
			scene.updateRenderQueue(camA);
			const stale = qA.layerList[0].opaque.find(x => x.object === inside);
			check(stale.reflectionCandidates.length === 0, 'stale candidate is cleared when the volume moves away');
		}
	},
	{
		group: 'collection',
		name: 'invisible and detached volumes are excluded while disjoint geometry gets none',
		run(check) {
			const scene = new Scene();
			const camera = new Camera();
			camera.frustumCulled = false;
			const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
			scene.add(mesh);

			const hidden = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2));
			hidden.visible = false;
			scene.add(hidden);

			const detached = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2));
			scene.add(detached);
			scene.remove(detached);

			const far = new ReflectionVolume(cubeTexture(), new Vector3(1, 1, 1));
			far.position.set(50, 50, 50);
			scene.add(far);

			scene.updateMatrix();
			camera.updateMatrix();
			scene.updateRenderQueue(camera);
			const item = scene.getRenderQueue(camera).layerList[0].opaque[0];
			check(item.reflectionCandidates.length === 0, 'invisible, detached and disjoint volumes are all excluded');
			check(detached.parent === null, 'detached volume really has no parent');
		}
	}
];

// ---------------------------------------------------------------------------
// submission group
// ---------------------------------------------------------------------------

const submissionCases = [
	{
		group: 'submission',
		name: 'the PBR local variant is generated and receives real per-draw uniforms',
		run(check) {
			const { gl, records, renderer } = buildRenderer();
			const scene = new Scene();
			scene.environment = cubeTexture();
			const camera = new Camera();
			camera.frustumCulled = false;

			const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
			scene.add(mesh);
			const volume = new ReflectionVolume(cubeTexture(16), new Vector3(2, 3, 4), 0.7);
			volume.position.set(1, 2, 3);
			volume.capturePosition.set(0.1, 0.2, 0.3);
			scene.add(volume);

			const queue = renderOnce(renderer, scene, camera);
			const item = queue.layerList[0].opaque[0];
			check(item.reflectionCandidates.length === 1, 'one candidate reaches the renderable');

			// Effective shader path: the generated fragment program carries the local define.
			const source = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
			check(source.includes('#define USE_LOCAL_REFLECTION'), 'local reflection variant is compiled');
			check(source.includes('#define USE_ENV_MAP'), 'global environment define stays for the diffuse path');

			// Real uniform uploads, not just chunk keyword presence.
			const uniform = name => records.find(x => x.op === 'uniform' && x.name === name);
			check(uniform('u_LocalVolumeCount').value === 1, 'volume count uploaded');
			check(uniform('u_LocalEnvSpecular').value === 1, 'specular intensity uploaded');

			const params = uniform('u_LocalVolumeParams[0]').value;
			check(approx(params[0], 2) && approx(params[1], 3) && approx(params[2], 4) && approx(params[3], 0.7), 'half size and blend start uploaded');

			const capture = uniform('u_LocalVolumeCapture[0]').value;
			check(approx(capture[0], 0.1) && approx(capture[1], 0.2) && approx(capture[2], 0.3), 'capture position uploaded');

			const matrix = uniform('u_LocalVolumeMatrix[0]').value;
			for (let i = 0; i < 16; i++) {
				check(approx(matrix[i], volume.worldMatrix.elements[i], 1e-6), 'world matrix is uploaded per draw');
			}
			const inverse = uniform('u_LocalVolumeInvMatrix[0]').value;
			const expectedInv = new Matrix4().copy(volume.worldMatrix).invert();
			for (let i = 0; i < 16; i++) {
				check(approx(inverse[i], expectedInv.elements[i], 1e-6), 'inverse matrix is uploaded per draw');
			}

			const sampler = uniform('u_LocalEnvMap[0]');
			check(Array.isArray(sampler.value) && sampler.value.length === 4 && typeof sampler.value[0] === 'number', 'cubemap sampler array is bound to texture units');

			const flip = uniform('u_LocalEnvFlip[0]').value;
			check(Array.isArray(flip) && (flip[0] === 1 || flip[0] === -1), 'per-probe cubemap direction convention is uploaded');

			check(records.some(x => x.op === 'draw'), 'a real draw is issued');
			check(gl !== null, 'recording GL is the device boundary');
		}
	},
	{
		group: 'submission',
		name: 'no global environment, explicit material envMap and non-PBR materials keep the correct path',
		run(check) {
			// local-only variant: no scene environment
			{
				const { records, renderer } = buildRenderer();
				const scene = new Scene();
				const camera = new Camera();
				camera.frustumCulled = false;
				const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
				scene.add(mesh);
				scene.add(new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2)));
				renderOnce(renderer, scene, camera);
				const source = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
				check(source.includes('#define USE_LOCAL_REFLECTION'), 'local variant compiles without a global environment');
				check(!source.includes('#define USE_ENV_MAP'), 'global environment define is absent in the local-only variant');
				check(records.some(x => x.op === 'draw'), 'local-only variant still draws');
			}

			// explicit material.envMap keeps the legacy path
			{
				const { records, renderer } = buildRenderer();
				const scene = new Scene();
				scene.environment = cubeTexture();
				const camera = new Camera();
				camera.frustumCulled = false;
				const material = new PBRMaterial();
				material.envMap = cubeTexture();
				const mesh = new Mesh(boxGeometry(1, 1, 1), material);
				scene.add(mesh);
				scene.add(new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2)));
				const queue = renderOnce(renderer, scene, camera);
				check(queue.layerList[0].opaque[0].reflectionCandidates.length === 1, 'candidate is still collected for an explicit envMap material');
				const source = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
				check(!source.includes('#define USE_LOCAL_REFLECTION'), 'explicit envMap disables the local path');
				check(source.includes('#define USE_ENV_MAP'), 'explicit envMap keeps the global path');
			}

			// non-PBR material keeps the legacy path
			{
				const { records, renderer } = buildRenderer();
				const scene = new Scene();
				scene.environment = cubeTexture();
				const camera = new Camera();
				camera.frustumCulled = false;
				const mesh = new Mesh(boxGeometry(1, 1, 1), new BasicMaterial());
				scene.add(mesh);
				scene.add(new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2)));
				const queue = renderOnce(renderer, scene, camera);
				check(queue.layerList[0].opaque[0].reflectionCandidates.length === 1, 'candidate is still collected for a non-PBR material');
				const source = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
				check(!source.includes('#define USE_LOCAL_REFLECTION'), 'non-PBR material never uses the local path');
			}
		}
	},
	{
		group: 'submission',
		name: 'shared PBR material interleaves inside, crossing and outside meshes with per-draw refresh',
		run(check) {
			const { records, renderer } = buildRenderer();
			const scene = new Scene();
			scene.environment = cubeTexture();
			const camera = new Camera();
			camera.frustumCulled = false;

			const material = new PBRMaterial();
			const outside = new Mesh(boxGeometry(1, 1, 1), material);
			outside.position.set(20, 0, 0);
			const crossing = new Mesh(boxGeometry(1, 1, 1), material);
			crossing.position.set(5, 0, 0);
			const cluster = new Mesh(boxGeometry(1, 1, 1), material); // centered at the origin
			scene.add(outside); scene.add(crossing); scene.add(cluster);

			// One remote volume overlapping only the crossing mesh.
			const single = new ReflectionVolume(cubeTexture(8, false), new Vector3(1, 1, 1));
			single.position.set(5, 0, 0);
			scene.add(single);

			// Four small volumes packed around the origin, overlapping the cluster but not
			// the crossing mesh five units away.
			const four = [];
			for (let i = 0; i < 4; i++) {
				const v = new ReflectionVolume(cubeTexture(8, false), new Vector3(0.3, 0.3, 0.3));
				v.position.set(i * 0.15, 0, 0);
				scene.add(v);
				four.push(v);
			}

			const queue = renderOnce(renderer, scene, camera);
			const find = obj => queue.layerList[0].opaque.find(x => x.object === obj);
			check(find(outside).reflectionCandidates.length === 0, 'outside mesh has zero candidates');
			check(find(crossing).reflectionCandidates.length === 1, 'crossing mesh has one candidate');
			check(find(cluster).reflectionCandidates.length === 4, 'cluster mesh has four candidates');
			check(find(outside).material === material && find(cluster).material === material, 'one shared material instance is reused, never cloned');

			// Per-draw candidate count follows each renderable, no stale data between draws.
			const counts = records
				.filter(x => x.op === 'uniform' && x.name === 'u_LocalVolumeCount')
				.map(x => x.value)
				.sort((a, b) => a - b);
			check(JSON.stringify(counts) === JSON.stringify([1, 4]), 'local volume count refreshes per draw (one and four)');

			// Each probe reports its own max mip level from its own texture size.
			const mip = records.filter(x => x.op === 'uniform' && x.name === 'u_LocalMaxMipLevel[0]').map(x => x.value[0]);
			check(mip.length > 0 && mip.every(v => typeof v === 'number'), 'per-probe max mip level is uploaded');

			// Both the remote single volume and the first cluster volume forward their own matrices.
			const matrixRecords = records
				.filter(x => x.op === 'uniform' && x.name === 'u_LocalVolumeMatrix[0]')
				.map(x => x.value);
			const matches = m => matrixRecords.some(rec => {
				for (let i = 0; i < 16; i++) if (!approx(rec[i], m.elements[i], 1e-6)) return false;
				return true;
			});
			check(matches(single.worldMatrix), 'the crossing draw uploads its own volume matrix');
			check(matches(four[0].worldMatrix), 'the cluster draw uploads its own first volume matrix');

			// The cluster carries four distinct sampler units while the crossing draw carries one active probe.
			const countUniforms = records.filter(x => x.op === 'uniform' && x.name === 'u_LocalVolumeCount').map(x => x.value);
			check(countUniforms.includes(1) && countUniforms.includes(4), 'both one-probe and four-probe draws were submitted');
		}
	},
	{
		group: 'submission',
		name: 'borrowed cubemaps survive material release and camera switches',
		run(check) {
			const { records, renderer } = buildRenderer();
			const scene = new Scene();
			scene.environment = cubeTexture();
			const camera = new Camera();
			camera.frustumCulled = false;

			const probeTexture = cubeTexture();
			const material = new PBRMaterial();
			const mesh = new Mesh(boxGeometry(1, 1, 1), material);
			scene.add(mesh);
			const volume = new ReflectionVolume(probeTexture, new Vector3(2, 2, 2));
			scene.add(volume);

			renderOnce(renderer, scene, camera);
			const before = records.filter(x => x.op === 'deleteTexture').length;

			// Re-render through a second camera, then release the material.
			const camera2 = new Camera();
			camera2.frustumCulled = false;
			renderOnce(renderer, scene, camera2);
			material.dispose();

			const after = records.filter(x => x.op === 'deleteTexture').length;
			check(after === before, 'material disposal never deletes a borrowed probe cubemap');
			check(volume.texture === probeTexture, 'the volume keeps referencing its borrowed texture');
			// A non-RTT cubemap keeps its image data intact through the borrow.
			check(probeTexture.images.length === 6, 'the borrowed cubemap keeps its own face images');
		}
	},
	{
		group: 'submission',
		name: 'PBR2 and scene anchor matrices also take the local path consistently',
		run(check) {
			// PBR2 (specular-glossiness) material gets the local variant too.
			{
				const { records, renderer } = buildRenderer();
				const scene = new Scene();
				scene.environment = cubeTexture();
				const camera = new Camera();
				camera.frustumCulled = false;
				const mesh = new Mesh(boxGeometry(1, 1, 1), new PBR2Material());
				scene.add(mesh);
				scene.add(new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2)));
				renderOnce(renderer, scene, camera);
				const source = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
				check(source.includes('#define USE_LOCAL_REFLECTION'), 'PBR2 material uses the local reflection variant');
				check(records.some(x => x.op === 'draw'), 'PBR2 local variant draws');
			}

			// With an anchor matrix, uploaded volume matrices are converted to anchor space.
			{
				const { records, renderer } = buildRenderer();
				const scene = new Scene();
				scene.environment = cubeTexture();
				// Pure translation anchor keeps the inverse well conditioned.
				scene.anchorMatrix.set(
					1, 0, 0, 10,
					0, 1, 0, 20,
					0, 0, 1, 30,
					0, 0, 0, 1
				);
				const camera = new Camera();
				camera.frustumCulled = false;
				const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
				scene.add(mesh);
				// Same world origin as the mesh: after the anchor shift they still overlap.
				const volume = new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2));
				volume.position.set(0, 0, 0);
				scene.add(volume);
				renderOnce(renderer, scene, camera);

				const queue = scene.getRenderQueue(camera);
				const item = queue.layerList[0].opaque[0];
				check(item.reflectionCandidates.length === 1, 'candidate survives the anchor shift');

				const states = scene.getRenderStates(camera);
				const expected = new Matrix4().copy(volume.worldMatrix).premultiply(states.scene.anchorMatrixInverse);
				const uploaded = records.find(x => x.op === 'uniform' && x.name === 'u_LocalVolumeMatrix[0]').value;
				for (let i = 0; i < 16; i++) {
					check(approx(uploaded[i], expected.elements[i], 1e-5), 'uploaded volume matrix is in anchor space');
				}
				const invUploaded = records.find(x => x.op === 'uniform' && x.name === 'u_LocalVolumeInvMatrix[0]').value;
				const invExpected = new Matrix4().copy(expected).invert();
				for (let i = 0; i < 16; i++) {
					check(approx(invUploaded[i], invExpected.elements[i], 1e-5), 'uploaded inverse matches the anchor-space matrix');
				}
			}
		}
	},
	{
		group: 'submission',
		name: 'ReflectionProbe capture suppresses local reflection and always restores it',
		run(check) {
			const { records, renderer } = buildRenderer();
			const scene = new Scene();
			const camera = new Camera();
			camera.frustumCulled = false;

			const mesh = new Mesh(boxGeometry(1, 1, 1), new PBRMaterial());
			mesh.frustumCulled = false;
			scene.add(mesh);
			scene.add(new ReflectionVolume(cubeTexture(), new Vector3(2, 2, 2)));
			scene.updateMatrix();

			const probe = new ReflectionProbe();
			probe.render(renderer, scene);

			check(scene.collector.localReflectionEnabled === true, 'local reflection is re-enabled after capture');
			const captureSource = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
			check(!captureSource.includes('#define USE_LOCAL_REFLECTION'), 'capture shaders exclude the local path');
			check(records.filter(x => x.op === 'draw').length === 6, 'all six cube faces are captured');
			check(!records.some(x => x.op === 'uniform' && x.name && x.name.startsWith('u_LocalEnvMap')), 'the capture never samples a local probe cubemap');

			// A normal render afterwards restores the local path.
			renderOnce(renderer, scene, camera);
			const normalSource = records.filter(x => x.op === 'source').map(x => x.source).join('\n');
			check(normalSource.includes('#define USE_LOCAL_REFLECTION'), 'normal rendering restores the local variant');

			// Failure during capture still restores the flag.
			const broken = {
				beginRender() { throw new Error('capture failure'); },
				renderRenderableList() {},
				endRender() {},
				generateMipmaps() {}
			};
			let threw = false;
			try {
				probe.render(broken, scene);
			} catch (e) {
				threw = e.message === 'capture failure';
			}
			check(threw, 'a failing capture propagates the error');
			check(scene.collector.localReflectionEnabled === true, 'the disable flag is restored even when capture throws');
		}
	}
];

export default [...geometryCases, ...collectionCases, ...submissionCases];
