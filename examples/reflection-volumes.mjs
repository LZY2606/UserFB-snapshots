import fs from 'node:fs';
import path from 'node:path';
import {
	Scene, Camera, Mesh, BoxGeometry, PBRMaterial, TextureCube, ReflectionVolume,
	Vector3, AmbientLight, DirectionalLight, ScreenRenderTarget
} from '../src/main.js';
import { WebGLRenderer } from '../src/webgl/WebGLRenderer.js';
import { recordingGL } from '../task_support/recording-gl.mjs';

// This example runs the production entry points end to end:
// WebGLRenderer -> Scene collection -> PBR program/uniform submission.
// It then reads back the per-draw uniforms that were actually uploaded to the
// device and evaluates the shader's blend formula for a few world points.

const outputDir = process.argv[2];
if (!outputDir) {
	console.error('usage: node examples/reflection-volumes.mjs <output-directory>');
	process.exitCode = 1;
} else {
	fs.mkdirSync(outputDir, { recursive: true });
	main(outputDir);
}

function main(outputDir) {

function makeCubemap(size, rgb) {
	const texture = new TextureCube();
	texture.encoding = 'linear';
	texture.images = [];
	const face = new Uint8Array(size * size * 4);
	for (let i = 0; i < size * size; i++) {
		face[i * 4 + 0] = rgb[0];
		face[i * 4 + 1] = rgb[1];
		face[i * 4 + 2] = rgb[2];
		face[i * 4 + 3] = 255;
	}
	for (let i = 0; i < 6; i++) texture.images.push({ width: size, height: size, data: face.slice() });
	texture.version++;
	return texture;
}

function makeMesh(size, material, position) {
	const mesh = new Mesh(new BoxGeometry(size, size, size), material);
	mesh.position.copy(position);
	mesh.frustumCulled = false;
	return mesh;
}

const { gl, records } = recordingGL();
const renderer = new WebGLRenderer(gl);

const scene = new Scene();
const camera = new Camera();
camera.setPerspective(Math.PI / 3, 1, 0.1, 1000);
camera.position.set(0, 1.5, 9);
camera.lookAt(new Vector3(0, 0, 0), new Vector3(0, 1, 0));
scene.add(camera);

const ambient = new AmbientLight(0xffffff);
ambient.intensity = 0.15;
scene.add(ambient);

const directional = new DirectionalLight(0xffffff);
directional.intensity = 0.5;
directional.position.set(4, 6, 3);
directional.lookAt(new Vector3(0, 0, 0), new Vector3(0, 1, 0));
scene.add(directional);

const globalColor = [0.10, 0.12, 0.16];
scene.environment = makeCubemap(64, [26, 31, 41]);

const volumeColors = new Map();

const material = new PBRMaterial();
material.roughness = 0.18;
material.metalness = 1;
material.envMapIntensity = 1;

const roomA = makeMesh(0.8, material, new Vector3(-2.2, 0, 0));
const roomB = makeMesh(0.8, material, new Vector3(0, 0, 0));
const crossing = makeMesh(0.8, material, new Vector3(0, 0, 0));
crossing.scale.set(9, 0.4, 0.4);
const outside = makeMesh(0.8, material, new Vector3(0, 0, -8));
scene.add(roomA);
scene.add(roomB);
scene.add(crossing);
scene.add(outside);

const volumeA = new ReflectionVolume(makeCubemap(32, [230, 90, 40]), new Vector3(1.6, 1.2, 1.2), 0.65);
volumeA.position.set(-2.2, 0, 0);
volumeA.capturePosition.set(0, 0, 0);

const volumeB = new ReflectionVolume(makeCubemap(16, [40, 160, 230]), new Vector3(1.2, 1.6, 1.2), 0.8);
volumeB.position.set(0, 0, 0);
volumeB.capturePosition.set(0.1, 0, 0);

volumeColors.set(volumeA.texture, [230 / 255, 90 / 255, 40 / 255]);
volumeColors.set(volumeB.texture, [40 / 255, 160 / 255, 230 / 255]);

scene.add(volumeA);
scene.add(volumeB);

scene.updateMatrix();
scene.updateRenderStates(camera);
scene.updateRenderQueue(camera);

const renderables = new Map();
for (const layer of scene.getRenderQueue(camera).layerList) {
	for (const renderable of layer.opaque) renderables.set(renderable.object, renderable);
}

const renderTarget = new ScreenRenderTarget({ width: 64, height: 64 });
renderer.beginRender(renderTarget);

// Track the device uniform state across draws: uniforms are only re-uploaded
// when their value changes, so a draw may rely on values set by an earlier one.
const deviceUniforms = new Map();
const deviceCubeBindings = new Map();
const draws = new Map();
for (const [mesh, renderable] of renderables) {
	const start = records.length;
	renderer.renderRenderableItem(renderable, scene.getRenderStates(camera), {});
	const drawRecords = records.slice(start);
	const draw = drawRecords.find(r => r.op === 'draw');
	if (!draw) continue;

	for (const record of drawRecords) {
		if (record.op === 'uniform') {
			deviceUniforms.set(record.name, record.value);
		} else if (record.op === 'activeTexture') {
			deviceUniforms.set('__activeSlot', record.slot);
		} else if (record.op === 'bindTexture' && record.type === gl.TEXTURE_CUBE_MAP) {
			deviceCubeBindings.set(record.slot, record.texture);
		}
	}

	const link = records.filter(r => r.op === 'link').find(l => l.program === draw.program);
	draws.set(mesh, {
		renderable,
		link,
		uniforms: [...deviceUniforms],
		cubeBindings: new Map(deviceCubeBindings)
	});
}

renderer.endRender();

function uniformValue(uniforms, name) {
	for (let i = 0; i < uniforms.length; i++) {
		if (uniforms[i][0] === name) return uniforms[i][1];
	}
	return undefined;
}

function transformPoint(elements, point) {
	return [
		elements[0] * point[0] + elements[4] * point[1] + elements[8] * point[2] + elements[12],
		elements[1] * point[0] + elements[5] * point[1] + elements[9] * point[2] + elements[13],
		elements[2] * point[0] + elements[6] * point[1] + elements[10] * point[2] + elements[14]
	];
}

function evaluateBlend(draw, worldPoint) {
	const uniforms = draw.uniforms;
	const count = uniformValue(uniforms, 'u_ReflectionVolumeCount');
	const volumeCount = count ? count[0] : 0;

	const worldMatrices = uniformValue(uniforms, 'u_ReflectionVolumeWorldMatrix[0]');
	const inverseMatrices = uniformValue(uniforms, 'u_ReflectionVolumeInverseMatrix[0]');
	const halfSizes = uniformValue(uniforms, 'u_ReflectionVolumeHalfSize[0]');
	const captures = uniformValue(uniforms, 'u_ReflectionVolumeCapturePosition[0]');
	const blends = uniformValue(uniforms, 'u_ReflectionVolumeBlendStart[0]');
	const specular = uniformValue(uniforms, 'u_ReflectionVolumeSpecular');
	const specularScale = specular ? specular[0] : 1;

	const cameraPosition = [camera.position.x, camera.position.y, camera.position.z];
	const worldDirection = [
		worldPoint[0] - cameraPosition[0],
		worldPoint[1] - cameraPosition[1],
		worldPoint[2] - cameraPosition[2]
	];
	const directionLength = Math.hypot(...worldDirection) || 1;
	worldDirection[0] /= directionLength;
	worldDirection[1] /= directionLength;
	worldDirection[2] /= directionLength;

	// Resolve the actual cubemap bound for each volume through the sampler units.
	const samplerUnits = uniformValue(uniforms, 'u_ReflectionVolumeMap[0]');
	const textureIds = new Map();
	for (const [slot, textureId] of draw.cubeBindings) textureIds.set(textureId, slot);
	const volumeTextures = new Map();
	for (const [texture, color] of volumeColors) {
		// Map texture -> device id via the renderer's texture properties.
		const properties = renderer._textures.get(texture);
		if (properties.__webglTexture) volumeTextures.set(properties.__webglTexture.id, color);
	}

	const weights = [];
	const accumulated = [0, 0, 0];
	let lastCorrectedDirection = null;

	for (let i = 0; i < volumeCount; i++) {
		const inverse = inverseMatrices.slice(i * 16, (i + 1) * 16);
		const world = worldMatrices.slice(i * 16, (i + 1) * 16);
		const half = halfSizes.slice(i * 3, (i + 1) * 3);

		const localPoint = transformPoint(inverse, worldPoint);
		const localDirection = [
			inverse[0] * worldDirection[0] + inverse[4] * worldDirection[1] + inverse[8] * worldDirection[2],
			inverse[1] * worldDirection[0] + inverse[5] * worldDirection[1] + inverse[9] * worldDirection[2],
			inverse[2] * worldDirection[0] + inverse[6] * worldDirection[1] + inverse[10] * worldDirection[2]
		];

		const r = Math.max(
			Math.abs(localPoint[0]) / half[0],
			Math.abs(localPoint[1]) / half[1],
			Math.abs(localPoint[2]) / half[2]
		);
		const weight = Math.min(1, Math.max(0, (1 - r) / (1 - blends[i])));
		weights.push(weight);

		if (weight <= 0) continue;

		let exit = Infinity;
		for (let axis = 0; axis < 3; axis++) {
			const d = localDirection[axis];
			if (d === 0) continue;
			const t0 = (-half[axis] - localPoint[axis]) / d;
			const t1 = (half[axis] - localPoint[axis]) / d;
			exit = Math.min(exit, Math.max(t0, t1));
		}
		if (!Number.isFinite(exit)) exit = 0;
		if (exit < 0) exit = 0;

		const localExit = [
			localPoint[0] + exit * localDirection[0],
			localPoint[1] + exit * localDirection[1],
			localPoint[2] + exit * localDirection[2]
		];
		const worldExit = transformPoint(world, localExit);
		const worldCapture = transformPoint(world, captures.slice(i * 3, (i + 1) * 3));
		const corrected = [worldExit[0] - worldCapture[0], worldExit[1] - worldCapture[1], worldExit[2] - worldCapture[2]];
		const correctedLength = Math.hypot(corrected[0], corrected[1], corrected[2]) || 1;
		lastCorrectedDirection = [corrected[0] / correctedLength, corrected[1] / correctedLength, corrected[2] / correctedLength];

		const samplerUnit = samplerUnits ? samplerUnits[i] : -1;
		// activeTexture slots are GL constants; sampler uniforms hold unit indices.
		const boundTextureId = draw.cubeBindings.get(gl.TEXTURE0 + samplerUnit);
		const color = volumeTextures.get(boundTextureId) || [0, 0, 0];

		accumulated[0] += weight * color[0];
		accumulated[1] += weight * color[1];
		accumulated[2] += weight * color[2];
	}

	const totalWeight = weights.reduce((a, b) => a + b, 0);
	const globalWeight = Math.max(0, 1 - totalWeight);
	const denominator = Math.max(1, totalWeight);

	const globalUniform = uniformValue(uniforms, 'envMap');
	const globalRadiance = globalUniform ? globalColor : [0, 0, 0];
	const color = [
		(globalWeight * globalRadiance[0] + accumulated[0] * specularScale) / denominator,
		(globalWeight * globalRadiance[1] + accumulated[1] * specularScale) / denominator,
		(globalWeight * globalRadiance[2] + accumulated[2] * specularScale) / denominator
	];

	const finalWeights = [globalWeight, ...weights].map(w => w / denominator);

	return { color, weights: finalWeights, correctedDirection: lastCorrectedDirection };
}

const sampleTargets = [	{ mesh: roomA, local: [0, 0, 1] },
	{ mesh: roomB, local: [0, 0, 1] },
	{ mesh: crossing, local: [2, 0, 0.5] },
	{ mesh: outside, local: [0, 0, 1] }
];

const samples = [];
for (const target of sampleTargets) {
	const draw = draws.get(target.mesh);
	if (!draw) continue;

	const worldPoint = transformPoint(target.mesh.worldMatrix.elements, target.local);
	const blend = evaluateBlend(draw, worldPoint);

	// World-space reflection of the view ray about the front (+Z) face normal.
	const dx = worldPoint[0] - camera.position.x;
	const dy = worldPoint[1] - camera.position.y;
	const dz = worldPoint[2] - camera.position.z;
	const length = Math.hypot(dx, dy, dz) || 1;
	const viewX = dx / length, viewY = dy / length, viewZ = dz / length;
	const dotZ = viewZ;
	const direction = [viewX, viewY, viewZ - 2 * dotZ];
	const directionLength = Math.hypot(direction[0], direction[1], direction[2]) || 1;
	direction[0] /= directionLength;
	direction[1] /= directionLength;
	direction[2] /= directionLength;

	samples.push({
		point: worldPoint,
		direction,
		color: blend.color,
		weights: blend.weights
	});
}

const output = { samples };
fs.writeFileSync(path.join(outputDir, 'reflections.json'), JSON.stringify(output, null, 2));
console.log(`reflections.json samples=${samples.length}`);
}
