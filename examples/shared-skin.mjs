/**
 * examples/shared-skin.mjs
 *
 * Demonstrates one shared world-space bone palette driving several ordinary MeshInstances.
 *
 * Usage:
 *   node examples/shared-skin.mjs [output-dir]
 *
 * Runs two animation rounds with two SharedSkinPoses, each driving two draw roots (four draws per
 * frame), drives the real Renderer.beginFrame / LayerComposition publish path with the
 * NullGraphicsDevice, and writes poses.json:
 *
 *   { frames: [ { time, draws: [ { positions: [x,y,z, ...] } ] } ] }
 *
 * The emitted positions are the skinned world points reconstructed from the exact palette snapshot
 * the pose uploaded that round (the same 12-float-per-bone layout the GLSL/WGSL skin chunks read).
 *
 * This example uses only Node built-ins and the engine source modules - no npm packages.
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { NullGraphicsDevice } from '../src/platform/graphics/null/null-graphics-device.js';
import {
    SEMANTIC_BLENDINDICES, SEMANTIC_BLENDWEIGHT, TYPE_UINT8
} from '../src/platform/graphics/constants.js';
import { Mat4 } from '../src/core/math/mat4.js';
import { GraphNode } from '../src/scene/graph-node.js';
import { Skin } from '../src/scene/skin.js';
import { SkinInstance } from '../src/scene/skin-instance.js';
import { Mesh } from '../src/scene/mesh.js';
import { MeshInstance } from '../src/scene/mesh-instance.js';
import { Scene } from '../src/scene/scene.js';
import { Renderer } from '../src/scene/renderer/renderer.js';
import { Layer } from '../src/scene/layer.js';
import { LayerComposition } from '../src/scene/composition/layer-composition.js';
import { StandardMaterial } from '../src/scene/materials/standard-material.js';
import { SharedSkinPose } from '../src/scene/shared-skin-pose.js';
import { AnimData } from '../src/framework/anim/evaluator/anim-data.js';
import { AnimTrack } from '../src/framework/anim/evaluator/anim-track.js';
import { AnimCurve } from '../src/framework/anim/evaluator/anim-curve.js';
import { AnimClip } from '../src/framework/anim/evaluator/anim-clip.js';
import { AnimEvaluator } from '../src/framework/anim/evaluator/anim-evaluator.js';
import { DefaultAnimBinder } from '../src/framework/anim/binder/default-anim-binder.js';
import { INTERPOLATION_LINEAR } from '../src/framework/anim/constants.js';

const outputDir = process.argv[2] ?? path.join(path.dirname(fileURLToPath(import.meta.url)), '..', 'shared-skin-output');
fs.mkdirSync(outputDir, { recursive: true });

// ---------------------------------------------------------------------------
// Scalar LBS reference over the published 12-float palette (shader-equivalent)
// ---------------------------------------------------------------------------

function paletteBoneMatrix(mp, boneIndex) {
    const b = boneIndex * 12;
    const m = new Float32Array(16);
    m[0] = mp[b + 0]; m[1] = mp[b + 4]; m[2] = mp[b + 8]; m[3] = 0;
    m[4] = mp[b + 1]; m[5] = mp[b + 5]; m[6] = mp[b + 9]; m[7] = 0;
    m[8] = mp[b + 2]; m[9] = mp[b + 6]; m[10] = mp[b + 10]; m[11] = 0;
    m[12] = mp[b + 3]; m[13] = mp[b + 7]; m[14] = mp[b + 11]; m[15] = 1;
    return m;
}

function transformPoint(m, x, y, z) {
    return [
        m[0] * x + m[4] * y + m[8] * z + m[12],
        m[1] * x + m[5] * y + m[9] * z + m[13],
        m[2] * x + m[6] * y + m[10] * z + m[14]
    ];
}

function skinnedWorldPositions(streams, palette) {
    const { positions, blendIndices, blendWeights } = streams;
    const vertexCount = positions.length / 3;
    const out = [];
    for (let v = 0; v < vertexCount; v++) {
        const p = [positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]];
        const acc = [0, 0, 0];
        for (let k = 0; k < 4; k++) {
            const w = blendWeights[v * 4 + k];
            if (w === 0) continue;
            const m = paletteBoneMatrix(palette, blendIndices[v * 4 + k]);
            const q = transformPoint(m, p[0], p[1], p[2]);
            acc[0] += w * q[0];
            acc[1] += w * q[1];
            acc[2] += w * q[2];
        }
        out.push(acc[0], acc[1], acc[2]);
    }
    return out.map(v => Number(v.toFixed(6)));
}

// ---------------------------------------------------------------------------
// Rig: real GraphNode hierarchy + Skin + SkinInstance source + AnimEvaluator
// ---------------------------------------------------------------------------

function buildRig(device, name, boneCount, moveX, moveY) {
    const skeletonRoot = new GraphNode(`${name}-skeleton`);
    skeletonRoot.setLocalPosition(name === 'pose-a' ? -4 : 6, 0, 0);
    skeletonRoot.setLocalEulerAngles(0, name === 'pose-a' ? 12 : -18, 0);

    const bones = [];
    for (let i = 0; i < boneCount; i++) {
        const bone = new GraphNode(`bone${i}`);
        if (i > 0) bone.setLocalPosition(0, 1, 0);
        (i === 0 ? skeletonRoot : bones[i - 1]).addChild(bone);
        bones.push(bone);
    }

    // Non-identity inverse bind matrices so the palette is not just the bone world transform.
    const inverseBindPose = bones.map((_, i) => new Mat4().setTranslate(0.3 * (i + 1), -0.4 * (i + 1), 0.1 * (i + 1)));
    const skin = new Skin(device, inverseBindPose, bones.map(b => b.name));
    const source = new SkinInstance(skin);
    source.bones = bones;

    const track = new AnimTrack(`${name}-anim`, 1,
        [new AnimData(1, [0, 1])],
        [new AnimData(3, [0, 0, 0, moveX, moveY, 0])],
        [new AnimCurve([{ entityPath: ['bone0'], component: 'graph', propertyPath: ['localPosition'] }], 0, 0, INTERPOLATION_LINEAR)]
    );
    const evaluator = new AnimEvaluator(new DefaultAnimBinder(skeletonRoot));
    evaluator.addClip(new AnimClip(track, 0, 1, true, false));

    return { name, skeletonRoot, bones, skin, source, evaluator };
}

function buildQuadMesh(device, rig, boneCount) {
    const positions = new Float32Array([0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0]);
    const normals = new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]);
    const blendIndices = new Uint8Array(16);
    const blendWeights = new Float32Array(16);
    const assign = (v, pairs) => {
        for (let k = 0; k < 4; k++) {
            const [bi, w] = pairs[k] || [0, 0];
            blendIndices[v * 4 + k] = Math.min(bi, boneCount - 1);
            blendWeights[v * 4 + k] = w;
        }
    };
    assign(0, [[0, 1]]);
    assign(1, [[0, 0.5], [1, 0.5]]);
    assign(2, boneCount >= 3 ? [[1, 0.5], [2, 0.5]] : [[1, 1]]);
    assign(3, [[0, 0.5], [1, 0.5]]);

    const mesh = new Mesh(device);
    mesh.setPositions(positions);
    mesh.setNormals(normals);
    mesh.setVertexStream(SEMANTIC_BLENDINDICES, blendIndices, 4, 4, TYPE_UINT8);
    mesh.setVertexStream(SEMANTIC_BLENDWEIGHT, blendWeights, 4);
    mesh.setIndices([0, 1, 2, 0, 2, 3]);
    mesh.skin = rig.skin;
    mesh.update();

    return { mesh, positions, normals, blendIndices, blendWeights };
}

// ---------------------------------------------------------------------------
// Scene: two shared poses, each consumed by two MeshInstances on distinct draw roots
// ---------------------------------------------------------------------------

const device = new NullGraphicsDevice();
const scene = new Scene(device);
scene.clusteredLightingEnabled = false;
const renderer = new Renderer(device, scene);
const material = new StandardMaterial();

const layer = new Layer({ name: 'shared-skin-example' });
const composition = new LayerComposition('shared-skin-example');
composition.push(layer);

const rigA = buildRig(device, 'pose-a', 2, 1.6, 0.4);
const rigB = buildRig(device, 'pose-b', 3, -1.2, 0.6);
const streamsA = buildQuadMesh(device, rigA, 2);
const streamsB = buildQuadMesh(device, rigB, 3);

const poseA = new SharedSkinPose(rigA.source);
const poseB = new SharedSkinPose(rigB.source);

const drawRoots = [
    new GraphNode('draw-A1'),
    new GraphNode('draw-A2'),
    new GraphNode('draw-B1'),
    new GraphNode('draw-B2')
];
drawRoots[0].setLocalPosition(10, 0, 0);
drawRoots[0].setLocalScale(2, 2, 2);            // positive-determinant non-unit root
drawRoots[1].setLocalPosition(60, -2, 1);
drawRoots[2].setLocalPosition(-30, 3, 0);
drawRoots[2].setLocalScale(1.5, 1.5, 1.5);
drawRoots[3].setLocalPosition(120, 0, -1);

const draws = [
    { name: 'draw-A1', mi: new MeshInstance(streamsA.mesh, material, drawRoots[0]), pose: poseA, streams: streamsA },
    { name: 'draw-A2', mi: new MeshInstance(streamsA.mesh, material, drawRoots[1]), pose: poseA, streams: streamsA },
    { name: 'draw-B1', mi: new MeshInstance(streamsB.mesh, material, drawRoots[2]), pose: poseB, streams: streamsB },
    { name: 'draw-B2', mi: new MeshInstance(streamsB.mesh, material, drawRoots[3]), pose: poseB, streams: streamsB }
];
for (const draw of draws) {
    draw.mi.setSharedSkinPose(draw.pose);
}
layer.addMeshInstances(draws.map(d => d.mi));

const frameDeltas = [0.25, 0.5]; // cursors at t=0.25 and t=0.75
const frames = [];

for (let frame = 0; frame < 2; frame++) {
    rigA.evaluator.update(frameDeltas[frame]);
    rigB.evaluator.update(frameDeltas[frame]);
    const time = frame === 0 ? 0.25 : 0.75;

    // BeginFrame collects the shared consumers from the Layer and runs the single CPU round:
    // each pose evaluates every bone once (bone.world * inverseBind) and publishes its snapshot.
    renderer.beginFrame(composition);

    // GPU stage: upload each pose snapshot once for this round.
    renderer.updateGpuSkinMatrices(draws.map(d => d.mi));

    const frameDraws = [];
    for (const draw of draws) {
        // Binding (as the render loop does per draw) selects this draw's pose texture.
        renderer.setSkinning(device, draw.mi);
        const positions = skinnedWorldPositions(draw.streams, draw.pose.matrixPalette);
        frameDraws.push({ name: draw.name, positions });
    }

    frames.push({ time, draws: frameDraws });
    console.log(`frame ${frame} t=${time}: ` + frameDraws.map(d =>
        `${d.name}[0]=(${d.positions.slice(0, 3).map(v => v.toFixed(3)).join(',')})`).join('  '));
}

const output = { frames };
const outputFile = path.join(outputDir, 'poses.json');
fs.writeFileSync(outputFile, `${JSON.stringify(output, null, 2)}\n`, 'utf8');

// Metric summary proving the sharing: 2 poses x (2/3 bones) evaluated once per round,
// one texture upload per pose per round, four bindings per round.
console.log(`wrote ${outputFile}`);
console.log(`poses=2 drawsPerFrame=${draws.length} frames=${frames.length}`);
console.log(`poseA boneEvaluations=${poseA.stats.boneEvaluations} uploads=${poseA.stats.uploads} binds=${poseA.stats.binds}`);
console.log(`poseB boneEvaluations=${poseB.stats.boneEvaluations} uploads=${poseB.stats.uploads} binds=${poseB.stats.binds}`);

// Release resources (the poses own their textures; the borrowed sources are not destroyed by them).
for (const draw of draws) draw.mi.destroy();
poseA.destroy();
poseB.destroy();
renderer.destroy();
material.destroy();
device.destroy();
