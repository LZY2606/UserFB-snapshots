import assert from 'node:assert/strict';
import {
	Scene, Camera, Mesh, Object3D, Geometry, Buffer, Attribute, BoxGeometry,
	PBRMaterial, LambertMaterial, TextureCube, ReflectionVolume,
	Vector3, ScreenRenderTarget
} from '../src/main.js';
import { WebGLRenderer } from '../src/webgl/WebGLRenderer.js';
import { WebGLPrograms } from '../src/webgl/WebGLPrograms.js';
import { ReflectionProbe } from '../examples/jsm/probes/ReflectionProbe.js';
import { recordingGL } from '../task_support/recording-gl.mjs';

// ---------------------------------------------------------------------------
// Independent scalar math used to audit ReflectionVolume.sample.
// Deliberately does not call any production sample / batch ray-box code.
// ---------------------------------------------------------------------------

function invert4(elements) {
	// Work in row-major order.
	const m = [];
	for (let r = 0; r < 4; r++) {
		m.push([elements[r], elements[4 + r], elements[8 + r], elements[12 + r], r === 0 ? 1 : 0, r === 1 ? 1 : 0, r === 2 ? 1 : 0, r === 3 ? 1 : 0]);
	}

	for (let col = 0; col < 4; col++) {
		let pivot = col;
		for (let r = col + 1; r < 4; r++) {
			if (Math.abs(m[r][col]) > Math.abs(m[pivot][col])) pivot = r;
		}
		if (m[pivot][col] === 0) return null;

		const tmp = m[col]; m[col] = m[pivot]; m[pivot] = tmp;

		const divisor = m[col][col];
		for (let c = 0; c < 8; c++) m[col][c] /= divisor;

		for (let r = 0; r < 4; r++) {
			if (r === col) continue;
			const factor = m[r][col];
			if (factor === 0) continue;
			for (let c = 0; c < 8; c++) m[r][c] -= factor * m[col][c];
		}
	}

	const inverse = new Array(16);
	for (let r = 0; r < 4; r++) {
		for (let c = 0; c < 4; c++) inverse[c * 4 + r] = m[r][4 + c];
	}
	return inverse;
}

function transformPoint(elements, x, y, z) {
	const w = 1 / (elements[3] * x + elements[7] * y + elements[11] * z + elements[15]);
	return [
		(elements[0] * x + elements[4] * y + elements[8] * z + elements[12]) * w,
		(elements[1] * x + elements[5] * y + elements[9] * z + elements[13]) * w,
		(elements[2] * x + elements[6] * y + elements[10] * z + elements[14]) * w
	];
}

function transformDirection(elements, x, y, z) {
	return [
		elements[0] * x + elements[4] * y + elements[8] * z,
		elements[1] * x + elements[5] * y + elements[9] * z,
		elements[2] * x + elements[6] * y + elements[10] * z
	];
}

// First non-negative exit of the axis-aligned box [-half, +half] from origin
// along direction. Returns null when the direction has no component.
function scalarBoxExit(origin, direction, half) {
	let exit = Infinity;

	for (let i = 0; i < 3; i++) {
		const d = direction[i];
		if (d === 0) continue;
		const o = origin[i];
		const t0 = (-half[i] - o) / d;
		const t1 = (half[i] - o) / d;
		exit = Math.min(exit, Math.max(t0, t1));
	}

	if (exit === Infinity) return null;
	return Math.max(exit, 0);
}

function referenceSample(volume, point, direction) {
	const inverse = invert4(volume.worldMatrix.elements);
	if (!inverse) throw new Error('reference: singular matrix');

	const localPoint = transformPoint(inverse, point[0], point[1], point[2]);
	const localDirection = transformDirection(inverse, direction[0], direction[1], direction[2]);
	const half = [volume.halfSize.x, volume.halfSize.y, volume.halfSize.z];

	const r = Math.max(
		Math.abs(localPoint[0]) / half[0],
		Math.abs(localPoint[1]) / half[1],
		Math.abs(localPoint[2]) / half[2]
	);
	const weight = Math.min(1, Math.max(0, (1 - r) / (1 - volume.blendStart)));

	const length = Math.sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
	const normalized = [direction[0] / length, direction[1] / length, direction[2] / length];

	if (weight === 0) return { weight: 0, direction: normalized };

	const t = scalarBoxExit(localPoint, localDirection, half);
	if (t === null) return { weight, direction: normalized };

	const localExit = [localPoint[0] + t * localDirection[0], localPoint[1] + t * localDirection[1], localPoint[2] + t * localDirection[2]];
	const worldExit = transformPoint(volume.worldMatrix.elements, localExit[0], localExit[1], localExit[2]);
	const capture = volume.capturePosition;
	const worldCapture = transformPoint(volume.worldMatrix.elements, capture.x, capture.y, capture.z);

	let dx = worldExit[0] - worldCapture[0];
	let dy = worldExit[1] - worldCapture[1];
	let dz = worldExit[2] - worldCapture[2];
	const exitLength = Math.sqrt(dx * dx + dy * dy + dz * dz);
	if (!(exitLength > 0)) return { weight, direction: normalized };

	return { weight, direction: [dx / exitLength, dy / exitLength, dz / exitLength] };
}

// ---------------------------------------------------------------------------
// Fixtures.
// ---------------------------------------------------------------------------

function makeCubeTexture(size, data) {	const texture = new TextureCube();
	texture.images = [];
	for (let i = 0; i < 6; i++) {
		texture.images.push({ width: size, height: size, data: data || new Uint8Array(size * size * 4) });
	}
	texture.version++;
	return texture;
}

function makeBoxMesh(width = 1, height = 1, depth = 1) {
	const mesh = new Mesh(new BoxGeometry(width, height, depth), new PBRMaterial());
	mesh.frustumCulled = false;
	return mesh;
}

function makeCamera() {
	const camera = new Camera();
	camera.setPerspective(Math.PI / 3, 1, 0.1, 1000);
	camera.position.set(0, 0, 20);
	camera.lookAt(new Vector3(0, 0, 0), new Vector3(0, 1, 0));
	return camera;
}

function checkClose(check, actual, expected, message, epsilon = 1e-7) {
	const delta = Math.abs(actual - expected);
	check(delta <= epsilon * Math.max(1, Math.abs(expected)), `${message} expected=${expected} actual=${actual} delta=${delta}`);
}

function checkDirection(check, actual, expected, message, epsilon = 1e-7) {
	check(Array.isArray(actual) && actual.length === 3, `${message}: direction is a 3-array`);
	for (let i = 0; i < 3; i++) {
		const finite = Number.isFinite(actual[i]);
		check(finite, `${message}: component ${i} finite`);
		if (finite) checkClose(check, actual[i], expected[i], `${message}: component ${i}`, epsilon);
	}
}

function drawProgramRecord(records, drawIndex) {
	const draws = records.filter(r => r.op === 'draw');
	const draw = draws[drawIndex];
	const links = records.filter(r => r.op === 'link');
	const link = links.find(l => l.program === draw.program);
	return { draw, link, links, draws };
}

function lastUniform(records, name) {
	const matches = records.filter(r => r.op === 'uniform' && r.name === name);
	return matches.length > 0 ? matches[matches.length - 1] : undefined;
}

function uniformValuesByName(records, prefix) {
	const map = new Map();
	for (const record of records) {
		if (record.op === 'uniform' && record.name.startsWith(prefix)) map.set(record.name, record.value);
	}
	return map;
}

function textureIdOf(renderer, texture) {
	const properties = renderer._textures.get(texture);
	return properties.__webglTexture ? properties.__webglTexture.id : undefined;
}

// ---------------------------------------------------------------------------
// Cases.
// ---------------------------------------------------------------------------

const geometryCases = [
	{
		group: 'geometry',
		name: 'oblique ray matches an independent scalar ray/box exit',
		run(check) {
			const texture = makeCubeTexture(8);
			const volume = new ReflectionVolume(texture, new Vector3(2, 1, 3), 0.5);
			volume.capturePosition.set(0.25, -0.2, 0.4);
			volume.updateMatrix();

			const cases = [
				{ p: [0.4, 0.25, -0.3], d: [1, 0.4, 0.3] },
				{ p: [-0.9, 0.1, 0.2], d: [-0.3, 0.9, 0.25] },
				{ p: [0.1, -0.6, 1.2], d: [0.2, 0.1, -1] }
			];

			for (const item of cases) {
				const expected = referenceSample(volume, item.p, item.d);
				const actual = volume.sample(new Vector3(...item.p), new Vector3(...item.d));

				checkClose(check, actual.weight, expected.weight, 'weight');
				checkDirection(check, actual.direction, expected.direction, 'direction');
				check(actual.weight > 0, 'oblique sample is inside the blend region');
			}
		}
	},
	{
		group: 'geometry',
		name: 'parallel direction components are skipped, not normalized early',
		run(check) {
			const texture = makeCubeTexture(8);
			const volume = new ReflectionVolume(texture, new Vector3(1.5, 2.5, 1), 0.3);
			volume.capturePosition.set(0, 0, 0);
			volume.updateMatrix();

			const cases = [
				{ p: [0.6, 0, 0.1], d: [0, 1, 0] },
				{ p: [0, 1.1, 0], d: [1, 0, 0] },
				{ p: [0.2, -0.2, 0.2], d: [0, 0, -1] }
			];

			for (const item of cases) {
				const expected = referenceSample(volume, item.p, item.d);
				const actual = volume.sample(new Vector3(...item.p), new Vector3(...item.d));

				checkClose(check, actual.weight, expected.weight, 'weight with a parallel component');
				checkDirection(check, actual.direction, expected.direction, 'direction with a parallel component');

				const length = Math.hypot(...actual.direction);
				checkClose(check, length, 1, 'direction is unit length', 1e-6);
			}
		}
	},
	{
		group: 'geometry',
		name: 'rotated, non-uniformly scaled and reflected parent transform',
		run(check) {
			const texture = makeCubeTexture(8);

			const parent = new Object3D();
			parent.position.set(1.5, -0.5, 2);
			parent.euler.set(0.45, -1.1, 0.25);
			parent.scale.set(-1.25, 0.6, 1.8);

			const volume = new ReflectionVolume(texture, new Vector3(1, 2, 0.5), 0.4);
			volume.position.set(0.3, 0.4, -0.2);
			volume.capturePosition.set(0.1, -0.2, 0.15);
			parent.add(volume);
			parent.updateMatrix();

			const cases = [
				{ p: [1.6, -0.4, 1.9], d: [1, 0.2, -0.4] },
				{ p: [1.2, -0.7, 2.3], d: [-0.5, 1, 0.3] },
				{ p: [1.9, -0.2, 1.7], d: [0.2, -0.4, 1] }
			];

			for (const item of cases) {
				const expected = referenceSample(volume, item.p, item.d);
				const actual = volume.sample(new Vector3(...item.p), new Vector3(...item.d));

				checkClose(check, actual.weight, expected.weight, 'weight under affine parent');
				checkDirection(check, actual.direction, expected.direction, 'direction under affine parent');
			}

			// A reflected parent flips handedness; the ray/box math must still agree.
			check(volume.worldMatrix.determinant() < 0, 'parent transform is reflective');
		}
	},
	{
		group: 'geometry',
		name: 'blend boundaries: blendStart, box face and outside',
		run(check) {
			const texture = makeCubeTexture(8);
			const volume = new ReflectionVolume(texture, new Vector3(2, 2, 2), 0.5);
			volume.capturePosition.set(0, 0, 0);
			volume.updateMatrix();

			const direction = new Vector3(0, 1, 0);

			const atBlendStart = volume.sample(new Vector3(1, 0, 0), direction);
			checkClose(check, atBlendStart.weight, 1, 'weight is 1 exactly at blendStart');
			const blendStartLength = Math.hypot(1, 2, 0);
			checkDirection(check, atBlendStart.direction, [1 / blendStartLength, 2 / blendStartLength, 0], 'direction at blendStart is corrected');

			const onFace = volume.sample(new Vector3(2, 0.25, 0.5), direction);
			checkClose(check, onFace.weight, 0, 'weight is 0 on the box face');
			checkDirection(check, onFace.direction, [0, 1, 0], 'zero weight keeps the world direction');

			const outside = volume.sample(new Vector3(2.5, 0, 0), direction);
			checkClose(check, outside.weight, 0, 'weight is 0 outside the box');
			checkDirection(check, outside.direction, [0, 1, 0], 'outside keeps the world direction');

			const nonUnit = volume.sample(new Vector3(5, 0, 0), new Vector3(0, 3, 0));
			checkClose(check, nonUnit.weight, 0, 'outside weight with non-unit direction');
			checkDirection(check, nonUnit.direction, [0, 1, 0], 'outside normalizes the world direction');
		}
	},
	{
		group: 'geometry',
		name: 'overlapping volumes blend independently and normalize',
		run(check) {
			const textureA = makeCubeTexture(8);
			const textureB = makeCubeTexture(8);

			const volumeA = new ReflectionVolume(textureA, new Vector3(2, 2, 2), 0.5);
			volumeA.position.set(0.5, 0, 0);
			volumeA.capturePosition.set(0, 0, 0);
			volumeA.updateMatrix();

			const volumeB = new ReflectionVolume(textureB, new Vector3(1.5, 3, 2), 0.75);
			volumeB.position.set(-0.5, 0.25, 0);
			volumeB.capturePosition.set(0.1, 0, 0);
			volumeB.updateMatrix();

			const point = new Vector3(0.2, 0.1, 0.3);
			const direction = new Vector3(0.6, 0.8, 0.1);

			const expectedA = referenceSample(volumeA, [point.x, point.y, point.z], [direction.x, direction.y, direction.z]);
			const expectedB = referenceSample(volumeB, [point.x, point.y, point.z], [direction.x, direction.y, direction.z]);

			const actualA = volumeA.sample(point, direction);
			const actualB = volumeB.sample(point, direction);

			check(actualA.weight > 0 && actualB.weight > 0, 'both volumes influence the point');
			checkClose(check, actualA.weight, expectedA.weight, 'volume A weight');
			checkClose(check, actualB.weight, expectedB.weight, 'volume B weight');
			checkDirection(check, actualA.direction, expectedA.direction, 'volume A direction');
			checkDirection(check, actualB.direction, expectedB.direction, 'volume B direction');
			check(Math.abs(actualA.direction[0] - actualB.direction[0]) > 1e-4 ||
				Math.abs(actualA.direction[1] - actualB.direction[1]) > 1e-4 ||
				Math.abs(actualA.direction[2] - actualB.direction[2]) > 1e-4,
			'different capture positions yield different corrected directions');

			const totalWeight = actualA.weight + actualB.weight;
			const globalWeight = Math.max(0, 1 - totalWeight);
			const denominator = Math.max(1, totalWeight);
			const normalized = [globalWeight / denominator, actualA.weight / denominator, actualB.weight / denominator];
			checkClose(check, normalized.reduce((a, b) => a + b, 0), 1, 'blended weights normalize');
			check(globalWeight >= 0 && denominator >= 1, 'blend formula is w0=max(0,1-sum), D=max(1,sum)');
		}
	},
	{
		group: 'geometry',
		name: 'invalid inputs and states throw RangeError without mutating inputs or texture',
		run(check) {
			const texture = makeCubeTexture(8);
			let disposeCount = 0;
			texture.addEventListener('dispose', () => { disposeCount++; });

			let threw = false;
			try {
				new ReflectionVolume({}, new Vector3(1, 1, 1));
			} catch (e) {
				threw = e instanceof RangeError;
			}
			check(threw, 'non-cubemap texture throws RangeError');

			for (const half of [new Vector3(0, 1, 1), new Vector3(1, -1, 1), new Vector3(Infinity, 1, 1), new Vector3(NaN, 1, 1)]) {
				threw = false;
				try {
					new ReflectionVolume(texture, half);
				} catch (e) {
					threw = e instanceof RangeError;
				}
				check(threw, 'invalid halfSize throws RangeError');
			}

			for (const blend of [-0.1, 1, 1.5, NaN, Infinity]) {
				threw = false;
				try {
					new ReflectionVolume(texture, new Vector3(1, 1, 1), blend);
				} catch (e) {
					threw = e instanceof RangeError;
				}
				check(threw, 'invalid blendStart throws RangeError');
			}

			const volume = new ReflectionVolume(texture, new Vector3(1, 1, 1));
			volume.updateMatrix();

			const point = new Vector3(0.1, 0.2, 0.3);
			const direction = new Vector3(1, 0, 0);
			const pointCopy = point.clone();
			const directionCopy = direction.clone();

			for (const dir of [new Vector3(0, 0, 0), new Vector3(NaN, 1, 0), new Vector3(Infinity, 0, 0)]) {
				threw = false;
				try {
					volume.sample(point, dir);
				} catch (e) {
					threw = e instanceof RangeError;
				}
				check(threw, 'non-finite or zero direction throws RangeError');
			}

			check(point.equals(pointCopy), 'sample does not write the input point');
			check(direction.equals(directionCopy), 'sample does not write the input direction');

			// Non-finite point.
			threw = false;
			try {
				volume.sample(new Vector3(NaN, 0, 0), direction);
			} catch (e) {
				threw = e instanceof RangeError;
			}
			check(threw, 'non-finite point throws RangeError');

			// Capture position outside or on the face.
			for (const capture of [new Vector3(1, 0, 0), new Vector3(0, 1.01, 0), new Vector3(NaN, 0, 0)]) {
				volume.capturePosition.copy(capture);
				threw = false;
				try {
					volume.sample(point, direction);
				} catch (e) {
					threw = e instanceof RangeError;
				}
				check(threw, 'capturePosition outside/on the box or non-finite throws RangeError');
			}
			volume.capturePosition.set(0, 0, 0);

			// Singular transform.
			const singular = new ReflectionVolume(texture, new Vector3(1, 1, 1));
			singular.scale.set(1, 0, 1);
			singular.updateMatrix();
			threw = false;
			try {
				singular.sample(point, direction);
			} catch (e) {
				threw = e instanceof RangeError;
			}
			check(threw, 'singular transform throws RangeError');

			check(disposeCount === 0, 'borrowed texture is never disposed');
			check(texture.version > 0, 'borrowed texture is still usable');
		}
	}
];

// ---------------------------------------------------------------------------
// Collection cases.
// ---------------------------------------------------------------------------

function buildCollectionScene() {
	const scene = new Scene();
	const camera = makeCamera();
	scene.add(camera);

	const texture = makeCubeTexture(8);
	const volumeA = new ReflectionVolume(texture, new Vector3(2, 2, 2));
	volumeA.position.set(0, 0, 0);

	const volumeB = new ReflectionVolume(makeCubeTexture(8), new Vector3(2, 2, 2));
	volumeB.position.set(2, 0, 0);

	scene.add(volumeA);
	scene.add(volumeB);
	return { scene, camera, volumeA, volumeB, texture };
}

const collectionCases = [
	{
		group: 'collection',
		name: 'visible attached volumes are candidate snapshots sorted by id',
		run(check) {
			const { scene, camera, volumeA, volumeB, texture } = buildCollectionScene();

			const mesh = makeBoxMesh(0.5, 0.5, 0.5);
			mesh.position.set(0.3, 0, 0);
			scene.add(mesh);

			scene.updateMatrix();
			scene.updateRenderStates(camera);
			const queue = scene.updateRenderQueue(camera);
			const renderable = queue.layerList[0].opaque.find(r => r.object === mesh);

			check(!!renderable, 'mesh is collected');
			check(Array.isArray(renderable.reflectionVolumes), 'renderable stores a candidate snapshot');
			check(renderable.reflectionVolumes.length === 2, 'both overlapping volumes are candidates');
			check(renderable.reflectionVolumes[0] === volumeA && renderable.reflectionVolumes[1] === volumeB, 'candidates are sorted by volume id');
			check(renderable.reflectionVolumes[0].texture === texture, 'candidate keeps the borrowed texture');

			// Snapshot is stable when the collector runs again.
			const snapshot = renderable.reflectionVolumes;
			const extra = new ReflectionVolume(makeCubeTexture(8), new Vector3(1, 1, 1));
			extra.position.set(0, 0, 0);
			scene.add(extra);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);

			check(snapshot.length === 2, 'previously returned snapshot is not mutated');
			check(renderable.reflectionVolumes.length === 3, 'new collection sees the new volume');
		}
	},
	{
		group: 'collection',
		name: 'invisible, detached and disabled volumes are not collected',
		run(check) {
			const { scene, camera, volumeA, volumeB } = buildCollectionScene();

			const mesh = makeBoxMesh(0.5, 0.5, 0.5);
			mesh.position.set(0.3, 0, 0);
			scene.add(mesh);

			// Invisible volume.
			volumeB.visible = false;
			scene.updateMatrix();
			scene.updateRenderStates(camera);
			scene.updateRenderQueue(camera);

			let renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 1, 'invisible volume is skipped');

			// Detached volume.
			volumeB.visible = true;
			scene.remove(volumeB);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);
			renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 1, 'detached volume is skipped');

			// Re-attached volume.
			scene.add(volumeB);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);
			renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 2, 're-attached volume is collected again');

			// Disabled for probe capture.
			scene.reflectionVolumesEnabled = false;
			scene.updateRenderStates(camera);
			scene.updateRenderQueue(camera);
			renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 0, 'disabled scene yields no candidates');
			scene.reflectionVolumesEnabled = true;

			check(volumeA !== null, 'volume A remains usable');
		}
	},
	{
		group: 'collection',
		name: 'mesh crossing a box is kept even when its center is outside',
		run(check) {
			const scene = new Scene();
			const camera = makeCamera();
			scene.add(camera);

			const volume = new ReflectionVolume(makeCubeTexture(8), new Vector3(1, 1, 1));
			volume.position.set(3, 0, 0);
			scene.add(volume);

			// Long thin mesh spans from -5 to 5 on X; its center is far outside the volume.
			const mesh = makeBoxMesh(10, 0.2, 0.2);
			scene.add(mesh);

			scene.updateMatrix();
			scene.updateRenderStates(camera);
			const queue = scene.updateRenderQueue(camera);
			const renderable = queue.layerList[0].opaque.find(r => r.object === mesh);

			check(!!renderable, 'crossing mesh is collected');
			check(renderable.object.position.distanceTo(volume.position) > 1, 'mesh center is outside the volume');
			check(renderable.reflectionVolumes.length === 1, 'crossing mesh keeps the volume as a candidate');

			// A mesh fully outside is not a candidate.
			const farMesh = makeBoxMesh(0.5, 0.5, 0.5);
			farMesh.position.set(-6, 3, 0);
			scene.add(farMesh);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);
			const farRenderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === farMesh);
			check(farRenderable.reflectionVolumes.length === 0, 'outside mesh has no candidate');
		}
	},
	{
		group: 'collection',
		name: 'per-renderable snapshots survive queue reuse and interleaved cameras',
		run(check) {
			const { scene, camera, volumeA } = buildCollectionScene();

			const sharedMaterial = new PBRMaterial();

			const inMesh = makeBoxMesh(0.5, 0.5, 0.5);
			inMesh.material = sharedMaterial;
			inMesh.position.set(0.2, 0, 0);

			const outMesh = makeBoxMesh(0.5, 0.5, 0.5);
			outMesh.material = sharedMaterial;
			outMesh.position.set(-8, 0, 0);

			scene.add(inMesh);
			scene.add(outMesh);

			const cameraB = makeCamera();
			cameraB.position.set(0, 0, -20);
			cameraB.lookAt(new Vector3(0, 0, 0), new Vector3(0, 1, 0));
			scene.add(cameraB);

			scene.updateMatrix();

			const collect = (camera) => {
				scene.updateRenderStates(camera);
				const queue = scene.updateRenderQueue(camera);
				const list = queue.layerList[0].opaque;
				return {
					in: list.find(r => r.object === inMesh),
					out: list.find(r => r.object === outMesh)
				};
			};

			const firstA = collect(camera);
			const firstB = collect(cameraB);
			const secondA = collect(camera);
			const secondB = collect(cameraB);

			check(firstA.in.reflectionVolumes.length === 2, 'camera A inside mesh has 2 candidates');
			check(firstA.out.reflectionVolumes.length === 0, 'camera A outside mesh has 0 candidates');
			check(firstB.in.reflectionVolumes.length === 2, 'camera B inside mesh has 2 candidates');
			check(firstB.out.reflectionVolumes.length === 0, 'camera B outside mesh has 0 candidates');
			check(secondA.in.reflectionVolumes.length === 2, 'camera A snapshot is not corrupted by camera B');
			check(secondB.in.reflectionVolumes.length === 2, 'camera B snapshot is not corrupted by camera A');
			check(secondA.in.reflectionVolumes !== firstB.in.reflectionVolumes, 'per-camera snapshots are distinct arrays');
			check(secondA.in.reflectionVolumes[0] === volumeA, 'candidate identity is preserved after interleaving');

			// Shared-material multi-draw: a grouped mesh gets one snapshot per renderable.
			const multi = new Mesh(new BoxGeometry(1, 1, 1), [sharedMaterial, sharedMaterial]);
			multi.frustumCulled = false;
			multi.geometry.groups = [
				{ start: 0, count: 18, materialIndex: 0 },
				{ start: 18, count: 18, materialIndex: 1 }
			];
			multi.position.set(0.2, 0, 0);
			scene.add(multi);
			scene.updateMatrix();

			const cameraC = makeCamera();
			scene.add(cameraC);
			scene.updateMatrix();
			scene.updateRenderStates(cameraC);
			const queue = scene.updateRenderQueue(cameraC);
			const multiRenderables = queue.layerList[0].opaque.filter(r => r.object === multi);

			check(multiRenderables.length === 2, 'shared-material mesh produces multiple draws');
			check(multiRenderables[0].reflectionVolumes.length === 2, 'first draw keeps its own candidates');
			check(multiRenderables[1].reflectionVolumes.length === 2, 'second draw keeps its own candidates');
			check(multiRenderables[0].reflectionVolumes !== multiRenderables[1].reflectionVolumes, 'each draw has its own snapshot');
			check(multiRenderables[0].material === sharedMaterial, 'the caller material is shared, not cloned');
		}
	},
	{
		group: 'collection',
		name: 'more than four overlapping volumes throws RangeError instead of dropping',
		run(check) {
			const scene = new Scene();
			const camera = makeCamera();
			scene.add(camera);

			for (let i = 0; i < 4; i++) {
				const volume = new ReflectionVolume(makeCubeTexture(8), new Vector3(1.5, 1.5, 1.5));
				volume.position.set(0, 0, 0);
				scene.add(volume);
			}

			const mesh = makeBoxMesh(0.5, 0.5, 0.5);
			scene.add(mesh);

			scene.updateMatrix();
			scene.updateRenderStates(camera);
			scene.updateRenderQueue(camera);
			let renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 4, 'four overlapping volumes are all kept');

			const fifth = new ReflectionVolume(makeCubeTexture(8), new Vector3(1.5, 1.5, 1.5));
			scene.add(fifth);
			scene.updateMatrix();
			scene.updateRenderStates(camera);

			let threw = false;
			let error = null;
			try {
				scene.updateRenderQueue(camera);
			} catch (e) {
				threw = e instanceof RangeError;
				error = e;
			}
			check(threw, 'five candidates throw RangeError');
			check(!!error && /reflection volume/i.test(error.message), 'error message names reflection volumes');

			// Removing the fifth restores the queue.
			scene.remove(fifth);
			scene.updateMatrix();
			scene.updateRenderQueue(camera);
			renderable = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 4, 'collection recovers after the extra volume is removed');
		}
	}
];

// ---------------------------------------------------------------------------
// Submission cases.
// ---------------------------------------------------------------------------

function buildSubmissionScene() {
	const { gl, records } = recordingGL();
	const renderer = new WebGLRenderer(gl);

	const scene = new Scene();
	const camera = makeCamera();
	scene.add(camera);

	const material = new PBRMaterial();
	material.roughness = 0.25;
	material.metalness = 1;
	material.envMapIntensity = 1;

	const insideMesh = makeBoxMesh(0.6, 0.6, 0.6);
	insideMesh.material = material;
	insideMesh.position.set(0, 0, 0);

	const crossingMesh = makeBoxMesh(14, 0.4, 0.4);
	crossingMesh.material = material;
	crossingMesh.position.set(0, 0, 0);

	const outsideMesh = makeBoxMesh(0.6, 0.6, 0.6);
	outsideMesh.material = material;
	outsideMesh.position.set(0, 0, -30);

	scene.add(insideMesh);
	scene.add(crossingMesh);
	scene.add(outsideMesh);

	const target = new ScreenRenderTarget({ width: 32, height: 32 });

	return { gl, records, renderer, scene, camera, material, insideMesh, crossingMesh, outsideMesh, target };
}

function collectRenderables(scene, camera) {
	scene.updateMatrix();
	scene.updateRenderStates(camera);
	const queue = scene.updateRenderQueue(camera);
	const renderables = new Map();
	for (const layer of queue.layerList) {
		for (const renderable of layer.opaque) renderables.set(renderable.object, renderable);
	}
	return renderables;
}

const submissionCases = [
	{
		group: 'submission',
		name: 'interleaved draws switch the reflection volume variant and upload per-draw data',
		run(check) {
			const fixture = buildSubmissionScene();
			const { records, renderer, scene, camera, material } = fixture;

			// Four volumes share the same box; each mesh's overlap count differs.
			for (let i = 0; i < 4; i++) {
				const volume = new ReflectionVolume(makeCubeTexture(64), new Vector3(1, 1, 1));
				volume.position.set(0, 0, 0);
				scene.add(volume);
			}

			fixture.insideMesh.position.set(50, 0, 0); // outside all volumes for now

			const renderables = collectRenderables(scene, camera);

			// Reset counts: inside mesh has 4 candidates, crossing mesh has 4,
			// outside has 0; use a separate scene state below.
			const inside = renderables.get(fixture.insideMesh);
			const crossing = renderables.get(fixture.crossingMesh);
			const outside = renderables.get(fixture.outsideMesh);

			check(inside.reflectionVolumes.length === 0, 'inside mesh moved outside has 0 candidates');
			check(crossing.reflectionVolumes.length === 4, 'crossing mesh has 4 candidates');
			check(outside.reflectionVolumes.length === 0, 'outside mesh has 0 candidates');

			// Move inside mesh into the shared box and re-collect.
			fixture.insideMesh.position.set(0, 0, 0);
			fixture.insideMesh.updateMatrix();
			scene.updateMatrix();
			const updated = collectRenderables(scene, camera);
			const insideIn = updated.get(fixture.insideMesh);
			check(insideIn.reflectionVolumes.length === 4, 'inside mesh now sees 4 candidates');


			// Interleave: inside (4), outside (0), crossing (4), outside (0), inside (4).
			renderer.beginRender(fixture.target);
			const draws = [];
			for (const item of [insideIn, outside, crossing, outside, insideIn]) {
				const start = records.length;
				renderer.renderRenderableItem(item, scene.getRenderStates(camera), {});
				draws.push({ item, records: records.slice(start) });
			}
			renderer.endRender();

			// Variant per draw.
			const variantCounts = [];
			for (let i = 0; i < draws.length; i++) {
				const { link } = drawProgramRecord(records, i);
				check(!!link, 'draw has a linked program');
				check(!link.failed, 'program linked successfully');
				variantCounts.push(link.fragmentSource.includes('#define USE_REFLECTION_VOLUMES'));
			}

			check(variantCounts[0] === true, 'inside draw uses the reflection volume variant');
			check(variantCounts[1] === false, 'outside draw uses the plain variant');
			check(variantCounts[2] === true, 'crossing draw uses the reflection volume variant');
			check(variantCounts[3] === false, 'second outside draw uses the plain variant');
			check(variantCounts[4] === true, 'second inside draw uses the reflection volume variant');

			const insideLink0 = drawProgramRecord(records, 0).link;
			const outsideLink1 = drawProgramRecord(records, 1).link;
			const insideLink4 = drawProgramRecord(records, 4).link;

			check(insideLink0.fragmentSource.includes('u_ReflectionVolumeMap[4]'), 'four-candidate program declares four volume samplers');
			check(insideLink4.fragmentSource.includes('u_ReflectionVolumeMap[4]'), 'reused variant keeps four volume samplers');
			check(!outsideLink1.activeFragmentSource.includes('u_ReflectionVolumeMap'), 'plain variant declares no active volume sampler');
			check(!outsideLink1.activeFragmentSource.includes('getReflectionVolumeSpecular'), 'plain variant does not call volume sampling');
			check(insideLink0.activeFragmentSource.includes('getReflectionVolumeSpecular('), 'volume variant actively calls the blending function');
			check(insideLink0.activeFragmentSource.includes('u_ReflectionVolumeMap[4]'), 'all four sampler slots survive preprocessing');

			// Per-draw uploads.
			const insideUniforms = uniformValuesByName(draws[0].records, 'u_ReflectionVolume');
			check(insideUniforms.get('u_ReflectionVolumeCount')[0] === 4, 'inside draw uploads count 4');

			const uploadedMatrix = insideUniforms.get('u_ReflectionVolumeWorldMatrix[0]');
			check(Array.isArray(uploadedMatrix) && uploadedMatrix.length === 64, 'uploaded world matrices are a 4x4x4 array');
			const firstVolume = insideIn.reflectionVolumes[0];
			const firstElements = firstVolume.worldMatrix.elements;
			for (let i = 0; i < 16; i++) checkClose(check, uploadedMatrix[i], firstElements[i], `world matrix element ${i}`, 1e-6);

			const uploadedInverse = insideUniforms.get('u_ReflectionVolumeInverseMatrix[0]');
			check(Array.isArray(uploadedInverse) && uploadedInverse.length === 64, 'uploaded inverse matrices are a 4x4x4 array');
			const expectedInverse = invert4(firstElements);
			for (let i = 0; i < 16; i++) checkClose(check, uploadedInverse[i], expectedInverse[i], `inverse matrix element ${i}`, 1e-6);

			const uploadedHalfSize = insideUniforms.get('u_ReflectionVolumeHalfSize[0]');
			for (let v = 0; v < 4; v++) {
				const volume = insideIn.reflectionVolumes[v];
				checkClose(check, uploadedHalfSize[v * 3], volume.halfSize.x, `half size x of volume ${v}`, 1e-6);
				checkClose(check, uploadedHalfSize[v * 3 + 1], volume.halfSize.y, `half size y of volume ${v}`, 1e-6);
				checkClose(check, uploadedHalfSize[v * 3 + 2], volume.halfSize.z, `half size z of volume ${v}`, 1e-6);
			}

			const uploadedCapture = insideUniforms.get('u_ReflectionVolumeCapturePosition[0]');
			for (let v = 0; v < 4; v++) {
				const volume = insideIn.reflectionVolumes[v];
				checkClose(check, uploadedCapture[v * 3], volume.capturePosition.x, `capture x of volume ${v}`, 1e-6);
			}

			const uploadedBlend = insideUniforms.get('u_ReflectionVolumeBlendStart[0]');
			for (let v = 0; v < 4; v++) {
				checkClose(check, uploadedBlend[v], insideIn.reflectionVolumes[v].blendStart, `blendStart of volume ${v}`, 1e-6);
			}

			// Outside draw: count is 0 and the volume data is not uploaded.
			const outsideUniforms = uniformValuesByName(draws[1].records, 'u_ReflectionVolume');
			check(outsideUniforms.size === 0, 'plain draw uploads no volume uniforms');

			// The bound program exposes the array uniforms through WebGLUniforms
			// and they are routed through the per-draw internal uniform group.
			const insideProgram = renderer._materials.get(material).currentProgram;
			check(insideProgram.code !== undefined, 'material currently points at the volume program');
			const boundUniforms = insideProgram.getUniforms();
			check(boundUniforms.has('u_ReflectionVolumeMap'), 'WebGLUniforms exposes the cubemap array');
			check(boundUniforms.map.u_ReflectionVolumeMap.internalGroup === 6, 'cubemap array is in the per-draw reflection group');
			check(boundUniforms.map.u_ReflectionVolumeWorldMatrix.internalGroup === 6, 'world matrices are in the per-draw reflection group');
			check(boundUniforms.map.u_ReflectionVolumeCount.internalGroup === 6, 'volume count is in the per-draw reflection group');

			// Actual cubemap binding: the sampler units hold the borrowed textures.
			const sampler = insideUniforms.get('u_ReflectionVolumeMap[0]');
			check(Array.isArray(sampler) && sampler.length === 4, 'four sampler units are assigned');

			const cubeBinds = draws[0].records.filter(r => r.op === 'bindTexture' && r.type === fixture.gl.TEXTURE_CUBE_MAP);
			const expectedTextureIds = insideIn.reflectionVolumes.map(v => textureIdOf(renderer, v.texture));
			for (let v = 0; v < 4; v++) {
				const bound = cubeBinds.find(r => r.texture === expectedTextureIds[v]);
				check(!!bound, `volume ${v} texture is bound to the device`);
				check(bound.slot === fixture.gl.TEXTURE0 + sampler[v], `volume ${v} texture is bound on its sampler unit`);
			}

			// The shared caller material was never cloned or mutated.
			check(insideIn.material === material && outside.material === material && crossing.material === material, 'draws share the caller material');
			check(material.envMap === null, 'caller material envMap is untouched');
			check(scene.getRenderQueue(camera).layerList[0].opaque.filter(r => r.material === material).length >= 3, 'queue still references the caller material');
		}
	},
	{
		group: 'submission',
		name: 'no global environment: local volumes still shade with a black residual',
		run(check) {
			const fixture = buildSubmissionScene();
			const { records, renderer, scene, camera } = fixture;

			check(scene.environment === null, 'scene has no global environment');

			const texture = makeCubeTexture(64);
			const volume = new ReflectionVolume(texture, new Vector3(2, 2, 2));
			volume.position.set(0, 0, 0);
			scene.add(volume);

			fixture.insideMesh.position.set(0, 0, 0);
			fixture.crossingMesh.position.set(50, 0, 0);
			fixture.outsideMesh.position.set(60, 0, 0);

			const renderables = collectRenderables(scene, camera);
			const inside = renderables.get(fixture.insideMesh);
			check(inside.reflectionVolumes.length === 1, 'inside mesh has one candidate');

			renderer.beginRender(fixture.target);
			const start = records.length;
			renderer.renderRenderableItem(inside, scene.getRenderStates(camera), {});
			const drawRecords = records.slice(start);
			renderer.endRender();

			const { link } = drawProgramRecord(drawRecords, 0);
			check(link.fragmentSource.includes('#define USE_REFLECTION_VOLUMES'), 'volume variant is compiled');
			check(!link.fragmentSource.includes('#define USE_ENV_MAP'), 'no global env map define without scene.environment');
			check(!link.uniforms.some(u => u.name === 'envMap'), 'no active global envMap sampler');

			const uniforms = uniformValuesByName(drawRecords, 'u_ReflectionVolume');
			check(uniforms.get('u_ReflectionVolumeCount')[0] === 1, 'one local volume is uploaded');
			check(uniforms.get('u_ReflectionVolumeMipLevel[0]')[0] === 6, 'local mip range comes from the 64px cubemap');

			// The active shader still holds the w0/D blend and the black residual branch.
			check(link.activeFragmentSource.includes('max(0.0, 1.0 - totalWeight)'), 'active shader computes w0');
			check(link.activeFragmentSource.includes('max(1.0, totalWeight)'), 'active shader computes D');
			check(link.activeFragmentSource.includes('vec3 globalRadiance = vec3(0.0)'), 'active shader uses a black residual without a global env');
		}
	},
	{
		group: 'submission',
		name: 'explicit material.envMap and non-PBR materials keep the original path',
		run(check) {
			const fixture = buildSubmissionScene();
			const { records, renderer, scene, camera, material } = fixture;

			const texture = makeCubeTexture(32);
			const volume = new ReflectionVolume(texture, new Vector3(2, 2, 2));
			volume.position.set(0, 0, 0);
			scene.add(volume);

			const explicitEnvMap = makeCubeTexture(32);
			material.envMap = explicitEnvMap;

			fixture.insideMesh.position.set(0, 0, 0);
			fixture.crossingMesh.position.set(50, 0, 0);
			fixture.outsideMesh.position.set(60, 0, 0);

			const renderables = collectRenderables(scene, camera);
			const inside = renderables.get(fixture.insideMesh);
			check(inside.reflectionVolumes.length === 1, 'mesh still overlaps a volume');

			renderer.beginRender(fixture.target);
			const start = records.length;
			renderer.renderRenderableItem(inside, scene.getRenderStates(camera), {});
			const explicitRecords = records.slice(start);
			renderer.endRender();

			let { link } = drawProgramRecord(explicitRecords, 0);
			check(link.fragmentSource.includes('#define USE_ENV_MAP'), 'explicit envMap still compiles the environment path');
			check(!link.fragmentSource.includes('#define USE_REFLECTION_VOLUMES'), 'explicit envMap disables the volume variant');
			check(!link.activeFragmentSource.includes('u_ReflectionVolumeMap'), 'explicit envMap program has no active volume samplers');
			check(uniformValuesByName(explicitRecords, 'u_ReflectionVolume').size === 0, 'explicit envMap uploads no volume data');

			// Non-PBR material: same volume overlap, original path.
			const lambert = new LambertMaterial();
			fixture.insideMesh.material = lambert;
			scene.updateMatrix();
			scene.updateRenderStates(camera);
			const queue = scene.updateRenderQueue(camera);
			const lambertRenderable = queue.layerList[0].opaque.find(r => r.object === fixture.insideMesh);
			check(lambertRenderable.reflectionVolumes.length === 1, 'non-PBR mesh still has candidates in the queue');

			const start2 = records.length;
			renderer.beginRender(fixture.target);
			renderer.renderRenderableItem(lambertRenderable, scene.getRenderStates(camera), {});
			const lambertRecords = records.slice(start2);
			renderer.endRender();

			link = drawProgramRecord(lambertRecords, 0).link;
			check(!link.fragmentSource.includes('#define USE_REFLECTION_VOLUMES'), 'non-PBR material keeps the original shader');
			check(uniformValuesByName(lambertRecords, 'u_ReflectionVolume').size === 0, 'non-PBR material uploads no volume data');

			// WebGLPrograms variant selection is driven per draw by the candidate count.
			const programs = new WebGLPrograms(fixture.gl, renderer._state, renderer.capabilities, renderer.gpuMemory);
			const lightingState = renderer._lights.setLightingGroup(
				scene.collector.lightingData.getGroup(0), renderer._passInfo, renderer.lightingOptions, scene.getRenderStates(camera).camera
			).state;
			const materialForProps = new PBRMaterial();
			const objectForProps = makeBoxMesh(1, 1, 1);
			objectForProps.updateMatrix();

			const propsZero = programs.generateProps(materialForProps, objectForProps, lightingState, scene.getRenderStates(camera), 0);
			check(propsZero.numReflectionVolumes === 0, 'zero candidates selects the plain variant');

			for (let n = 1; n <= 4; n++) {
				const props = programs.generateProps(materialForProps, objectForProps, lightingState, scene.getRenderStates(camera), n);
				check(props.numReflectionVolumes === n, `${n} candidates are encoded in the variant props`);
			}

			// Distinct candidate counts are distinct program variants.
			const codes = new Set();
			for (let n = 0; n <= 4; n++) {
				const props = programs.generateProps(materialForProps, objectForProps, lightingState, scene.getRenderStates(camera), n);
				codes.add(programs.generateProgramCode(props, materialForProps));
			}
			check(codes.size === 5, 'each candidate count produces a distinct program variant');

			const programVariants = programs._programs.length;
			check(programVariants === 0, 'generateProps does not allocate programs by itself');
		}
	},
	{
		group: 'submission',
		name: 'global and local mip ranges come from their own texture sizes',
		run(check) {
			const fixture = buildSubmissionScene();
			const { records, renderer, scene, camera } = fixture;

			const globalEnvironment = makeCubeTexture(256);
			scene.environment = globalEnvironment;

			const localTexture = makeCubeTexture(16);
			const volume = new ReflectionVolume(localTexture, new Vector3(2, 2, 2));
			volume.position.set(0, 0, 0);
			scene.add(volume);

			fixture.insideMesh.position.set(0, 0, 0);
			fixture.crossingMesh.position.set(50, 0, 0);
			fixture.outsideMesh.position.set(60, 0, 0);

			const renderables = collectRenderables(scene, camera);
			const inside = renderables.get(fixture.insideMesh);

			renderer.beginRender(fixture.target);
			const start = records.length;
			renderer.renderRenderableItem(inside, scene.getRenderStates(camera), {});
			const drawRecords = records.slice(start);
			renderer.endRender();

			const { link } = drawProgramRecord(drawRecords, 0);
			check(link.fragmentSource.includes('#define USE_ENV_MAP'), 'global env path stays active');
			check(link.fragmentSource.includes('#define USE_REFLECTION_VOLUMES'), 'local volumes are active');

			const globalMip = lastUniform(drawRecords, 'maxMipLevel');
			check(!!globalMip, 'global maxMipLevel is uploaded');
			check(globalMip.value[0] === 8, 'global 256px cubemap has mip range 8');

			const localMip = lastUniform(drawRecords, 'u_ReflectionVolumeMipLevel[0]');
			check(!!localMip, 'local mip range is uploaded');
			check(localMip.value[0] === 4, 'local 16px cubemap has mip range 4');

			const specular = lastUniform(drawRecords, 'u_ReflectionVolumeSpecular');
			check(!!specular, 'local specular intensity is uploaded');
			checkClose(check, specular.value[0], scene.envSpecularIntensity * inside.material.envMapIntensity, 'local intensity follows env specular intensity');

			// Global environment texture and local texture are both bound.
			const cubeBinds = drawRecords.filter(r => r.op === 'bindTexture' && r.type === fixture.gl.TEXTURE_CUBE_MAP);
			const globalId = textureIdOf(renderer, globalEnvironment);
			const localId = textureIdOf(renderer, localTexture);
			check(cubeBinds.some(r => r.texture === globalId), 'global environment cubemap is bound');
			check(cubeBinds.some(r => r.texture === localId), 'local reflection cubemap is bound');
			check(globalId !== localId, 'global and local bind different textures');
		}
	},
	{
		group: 'submission',
		name: 'ReflectionProbe capture disables local reflections and restores the scene',
		run(check) {
			const { gl, records } = recordingGL();
			const renderer = new WebGLRenderer(gl);

			const scene = new Scene();
			const camera = makeCamera();
			scene.add(camera);

			const probe = new ReflectionProbe();
			probe.position.set(0, 0, 0);

			const mesh = makeBoxMesh(0.5, 0.5, 0.5);
			const material = new PBRMaterial();
			material.metalness = 1;
			mesh.material = material;
			mesh.position.set(0, 0, 0);
			mesh.frustumCulled = false;
			scene.add(mesh);

			// The volume borrows the probe's own capture texture: during capture it
			// must not be sampled while the same texture is being rendered to.
			const volume = new ReflectionVolume(probe.renderTexture, new Vector3(1, 1, 1));
			volume.position.set(0, 0, 0);
			scene.add(volume);

			scene.updateMatrix();
			scene.updateRenderStates(camera);
			const queue = scene.updateRenderQueue(camera);
			const renderable = queue.layerList[0].opaque.find(r => r.object === mesh);
			check(renderable.reflectionVolumes.length === 1, 'mesh overlaps the probe-backed volume before capture');

			probe.render(renderer, scene);

			check(scene.reflectionVolumesEnabled === true, 'scene flag is restored after capture');
			check(records.some(r => r.op === 'draw'), 'probe actually rendered');

			const links = records.filter(r => r.op === 'link');
			check(links.length > 0, 'probe capture linked programs');
			check(links.every(l => !l.fragmentSource.includes('#define USE_REFLECTION_VOLUMES')), 'capture never compiles the local reflection variant');

			const captureId = textureIdOf(renderer, probe.renderTexture);
			const captureAsSampler = records.some(r => r.op === 'uniform' &&
				r.name.startsWith('u_ReflectionVolumeMap') &&
				r.value.some(unit => unit >= 0));
			check(!captureAsSampler, 'capture texture is not sampled as a reflection volume while capturing');
			check(captureId !== undefined, 'capture texture is allocated on the device');

			// Failure path restores the flag too.
			scene.reflectionVolumesEnabled = true;
			const originalBeginRender = renderer.beginRender;
			let calls = 0;
			renderer.beginRender = function(target) {
				calls++;
				if (calls === 3) throw new Error('synthetic probe failure');
				return originalBeginRender.call(this, target);
			};

			let threw = false;
			try {
				probe.render(renderer, scene);
			} catch (e) {
				threw = e.message === 'synthetic probe failure';
			}
			renderer.beginRender = originalBeginRender;

			check(threw, 'probe render propagates the synthetic error');
			check(scene.reflectionVolumesEnabled === true, 'scene flag is restored after a failed capture');

			// A normal draw after capture uses the volume again.
			scene.updateMatrix();
			scene.updateRenderStates(camera);
			scene.updateRenderQueue(camera);
			const afterCapture = scene.getRenderQueue(camera).layerList[0].opaque.find(r => r.object === mesh);
			check(afterCapture.reflectionVolumes.length === 1, 'volume is collected again after capture');

			// Borrowed textures survive material release and renderer state resets.
			let disposeCount = 0;
			const onDispose = () => { disposeCount++; };
			probe.renderTexture.addEventListener('dispose', onDispose);

			material.dispose();
			renderer.resetState();
			renderer.resetVertexArrayBindings(true);

			check(disposeCount === 0, 'material release does not dispose the borrowed capture texture');
			check(probe.renderTexture.version > 0, 'borrowed texture is still alive');

			probe.renderTexture.removeEventListener('dispose', onDispose);
		}
	}
];

export default [
	...geometryCases,
	...collectionCases,
	...submissionCases
];
