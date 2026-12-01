import fs from 'node:fs';
import path from 'node:path';
import {
	WebGLRenderer, ScreenRenderTarget, Scene, Camera, Mesh, Geometry, Buffer, Attribute,
	PBRMaterial, TextureCube, Vector3, ReflectionVolume
} from 't3d';
import { recordingGL } from '../task_support/recording-gl.mjs';

// The example drives the real production chain (Scene -> RenderCollector ->
// WebGLRenderer -> PBR shader) with a recording WebGL2 context, then evaluates
// ReflectionVolume.sample at several world points and writes reflections.json.

function cubeTexture(size = 16) {
	const t = new TextureCube();
	for (let i = 0; i < 6; i++) {
		t.images.push({ rtt: true, data: null, width: size, height: size });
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

// Deterministic, linear-space stand-in for a cubemap lookup. Real applications
// sample the borrowed TextureCube in the PBR shader instead.
function proceduralColor(directionLike, tint) {
	const n = [
		0.5 + 0.5 * directionLike[0],
		0.5 + 0.5 * directionLike[1],
		0.5 + 0.5 * directionLike[2]
	];
	return [
		Math.min(1, n[0] * tint[0] + 0.05),
		Math.min(1, n[1] * tint[1] + 0.05),
		Math.min(1, n[2] * tint[2] + 0.05)
	];
}

function main() {
	const outputDir = process.argv[2];
	if (!outputDir) {
		throw new Error('Usage: node reflection-volumes.mjs <output-directory>');
	}

	const { gl, records } = recordingGL();
	gl.uniformDiscovery = true;
	const renderer = new WebGLRenderer(gl);

	const scene = new Scene();
	scene.environment = cubeTexture(32);

	const camera = new Camera();
	camera.frustumCulled = false;

	const material = new PBRMaterial();
	material.metalness = 1.0;
	material.roughness = 0.2;
	const mesh = new Mesh(boxGeometry(2, 2, 2), material);
	scene.add(mesh);

	// Three adjacent rooms, each with its own borrowed linear cubemap and tint.
	const roomDefs = [
		{ position: new Vector3(0, 0, 0), half: new Vector3(2, 2, 2), tint: [0.9, 0.3, 0.2] },
		{ position: new Vector3(3.2, 0, 0), half: new Vector3(2, 2, 2), tint: [0.2, 0.8, 0.4] },
		{ position: new Vector3(-3.2, 0, 0), half: new Vector3(2, 2, 2), tint: [0.3, 0.4, 0.95] }
	];
	const volumes = roomDefs.map(def => {
		const volume = new ReflectionVolume(cubeTexture(16), def.half, 0.8);
		volume.position.copy(def.position);
		scene.add(volume);
		return volume;
	});

	// Exercise the real renderer path once so the local variant is generated and
	// per-draw uniforms/textures are submitted through production code.
	scene.updateMatrix();
	camera.updateMatrix();
	scene.updateRenderStates(camera);
	scene.updateRenderQueue(camera);
	const states = scene.getRenderStates(camera);
	const queue = scene.getRenderQueue(camera);
	renderer.beginRender(new ScreenRenderTarget({ width: 32, height: 32 }));
	for (const layer of queue.layerList) {
		for (const item of layer.opaque) renderer.renderRenderableItem(item, states, {});
	}
	renderer.endRender();

	const renderable = queue.layerList[0].opaque[0];
	if (!renderable || renderable.reflectionCandidates.length < 1) {
		throw new Error('production render did not collect any reflection candidates');
	}
	if (!records.some(x => x.op === 'uniform' && x.name && x.name.startsWith('u_LocalVolumeMatrix'))) {
		throw new Error('production render did not submit local reflection matrices');
	}

	const reflectionDirection = new Vector3(1, 0.4, -0.6);
	const samplePoints = [
		new Vector3(0, 0, 0),       // deep inside the red room
		new Vector3(1.6, 0.5, 0.5), // near the red room boundary (blend region)
		new Vector3(3.2, -1, 1),    // inside the green room
		new Vector3(-3.2, 1, -1),   // inside the blue room
		new Vector3(8, 8, 8)        // outside every volume: global environment only
	];

	const samples = [];
	for (const point of samplePoints) {
		// Raw local weights and corrected cubemap directions from the production class.
		const local = [];
		let weightSum = 0;
		for (const volume of volumes) {
			const result = volume.sample(point, reflectionDirection);
			if (result.weight > 0) {
				local.push({ volume, weight: result.weight, direction: result.direction });
				weightSum += result.weight;
			}
		}

		// Mirror the shader blending: w0 = max(0, 1 - sum wi), D = max(1, sum wi).
		const denominator = Math.max(1, weightSum);
		const globalWeight = Math.max(0, 1 - weightSum) / denominator;

		const weights = [globalWeight];
		const globalDirection = [
			reflectionDirection.x / reflectionDirection.getLength(),
			reflectionDirection.y / reflectionDirection.getLength(),
			reflectionDirection.z / reflectionDirection.getLength()
		];
		let color = proceduralColor(globalDirection, [1, 1, 1]).map(c => c * globalWeight);

		for (const entry of local) {
			const normalizedWeight = entry.weight / denominator;
			weights.push(normalizedWeight);

			const def = roomDefs[volumes.indexOf(entry.volume)];
			const probeColor = proceduralColor(entry.direction, def.tint);
			for (let i = 0; i < 3; i++) color[i] += probeColor[i] * normalizedWeight;
		}

		// Representative direction: the corrected direction of the strongest local
		// probe, or the normalized reflection ray in the global-only case.
		let direction;
		if (local.length > 0) {
			local.sort((a, b) => b.weight - a.weight);
			direction = local[0].direction;
		} else {
			const len = reflectionDirection.getLength();
			direction = [reflectionDirection.x / len, reflectionDirection.y / len, reflectionDirection.z / len];
		}

		samples.push({
			point: [point.x, point.y, point.z],
			direction: direction,
			color: color.map(v => Number(v.toFixed(6))),
			weights: weights.map(v => Number(v.toFixed(6)))
		});
	}

	fs.mkdirSync(outputDir, { recursive: true });
	fs.writeFileSync(path.join(outputDir, 'reflections.json'), JSON.stringify({ samples }, null, 2));
}

main();
