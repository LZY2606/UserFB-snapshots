/**
 * Headless morph-target demo: a tiny skinned character with a mouth-open
 * expression channel and a walking-bone translation channel.
 *
 * Run with the repository loader:
 *   node --loader ./task_support/loader.mjs example/morph-target.mjs
 *
 * It builds an in-memory glTF document, parses it with the real GLTF loader,
 * drives it through TrackClip.setTime (milliseconds) and Scene.update, then
 * reads back the morphed bind-space draw attributes and the CPU skinning
 * palette at two moments. A final MORPH_DEMO_OK line means every check passed.
 */
import assert from 'node:assert/strict';
import GLTF from '../src/loader/GLTF.js';
import Shader from '../src/Shader.js';
import shadowmapSource from '../src/shader/source/shadowmap.glsl.js';

Shader.import(shadowmapSource);

const F = (a) => new Float32Array(a);

// --- Mesh data -------------------------------------------------------------
// Three vertices: one bound fully to each bone, one shared 50/50.
const positions = F([0, 0, 0, 1, 0, 0, 0, 1, 0]);
const normals = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);
const skinWeights = F([1, 0, 0, 0, 0, 1, 0, 0, 0.5, 0.5, 0, 0]);
const joints = F([0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0]);
// Mouth-open expression: every vertex pushes out along +z.
const mouthDelta = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);

// Non-unit inverse bind matrices: bone 0 lives at (+2,0,0) in bind pose,
// bone 1 at (0,+3,0).
const inverseBind = F([
    1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2, 0, 0, 1,
    1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -3, 0, 1
]);

// --- Animation data (glTF times are seconds) -------------------------------
const weightTime = F([0, 1]);
const weightOut = F([0, 1]); // single morph target, closed -> open
const boneTime = F([0, 1]);
const boneOut = F([2, 0, 0, 6, 0, 0]); // bone 0 slides x: 2 -> 6

function pack(arrs) {
    let byteLength = 0;
    const views = arrs.map((a) => {
        const byteOffset = byteLength;
        byteLength += a.byteLength;
        return { buffer: 0, byteOffset, byteLength: a.byteLength };
    });
    const bytes = new Uint8Array(byteLength);
    let off = 0;
    for (const a of arrs) {
        bytes.set(new Uint8Array(a.buffer, a.byteOffset, a.byteLength), off);
        off += a.byteLength;
    }
    return { bytes, views };
}

const meshPack = pack([positions, normals, skinWeights, joints, mouthDelta]);
const animPack = pack([weightTime, weightOut, boneTime, boneOut]);
const ibmPack = pack([inverseBind]);

const bufferViews = meshPack.views;
const animViewOffset = bufferViews.length;
animPack.views.forEach((v) => { v.buffer = 1; bufferViews.push(v); });
const ibmViewIndex = bufferViews.length;
ibmPack.views.forEach((v) => { v.buffer = 2; bufferViews.push(v); });

const doc = {
    asset: { version: '2.0' },
    buffers: [
        { byteLength: meshPack.bytes.byteLength },
        { byteLength: animPack.bytes.byteLength },
        { byteLength: ibmPack.bytes.byteLength }
    ],
    bufferViews,
    accessors: [
        { bufferView: 0, componentType: 5126, type: 'VEC3', count: 3 }, // 0 position
        { bufferView: 1, componentType: 5126, type: 'VEC3', count: 3 }, // 1 normal
        { bufferView: 2, componentType: 5126, type: 'VEC4', count: 3 }, // 2 weights
        { bufferView: 3, componentType: 5126, type: 'VEC4', count: 3 }, // 3 joints
        { bufferView: 4, componentType: 5126, type: 'VEC3', count: 3 }, // 4 morph delta
        { bufferView: animViewOffset + 0, componentType: 5126, type: 'SCALAR', count: 2 }, // 5
        { bufferView: animViewOffset + 1, componentType: 5126, type: 'SCALAR', count: 2 }, // 6
        { bufferView: animViewOffset + 2, componentType: 5126, type: 'SCALAR', count: 2 }, // 7
        { bufferView: animViewOffset + 3, componentType: 5126, type: 'VEC3', count: 2 },   // 8
        { bufferView: ibmViewIndex, componentType: 5126, type: 'MAT4', count: 2 }          // 9
    ],
    meshes: [{
        primitives: [{
            attributes: { POSITION: 0, NORMAL: 1, WEIGHTS_0: 2, JOINTS_0: 3 },
            targets: [{ POSITION: 4 }]
        }]
    }],
    skins: [{ joints: [1, 2], inverseBindMatrices: 9 }],
    nodes: [
        { mesh: 0, skin: 0, name: 'character' },
        { name: 'bone0', translation: [2, 0, 0] },
        { name: 'bone1' }
    ],
    scenes: [{ nodes: [0, 1, 2] }],
    scene: 0,
    animations: [{
        samplers: [
            { input: 5, output: 6, interpolation: 'LINEAR' },
            { input: 7, output: 8, interpolation: 'LINEAR' }
        ],
        channels: [
            { sampler: 0, target: { node: 0, path: 'weights' } },
            { sampler: 1, target: { node: 1, path: 'translation' } }
        ]
    }]
};

const result = new GLTF({ includeTexture: false }).parse(doc, [
    meshPack.bytes.buffer, animPack.bytes.buffer, ibmPack.bytes.buffer
]);
const character = result.nodes[0];
const bone0 = result.nodes[1];
const skeleton = character.skeleton;
const clip = result.clips[0];

function skinOnCPU(palette, vertexIndex, bindPositions) {
    // Bind-space positions already include the morph deltas; the skin
    // palette must never be applied to world-space positions a second time.
    const p = [
        bindPositions[vertexIndex * 3],
        bindPositions[vertexIndex * 3 + 1],
        bindPositions[vertexIndex * 3 + 2]
    ];
    const w = [
        skinWeights[vertexIndex * 4],
        skinWeights[vertexIndex * 4 + 1]
    ];
    const out = [0, 0, 0];
    for (let b = 0; b < 2; b++) {
        const tx = palette[b * 16 + 12];
        const ty = palette[b * 16 + 13];
        const tz = palette[b * 16 + 14];
        for (let c = 0; c < 3; c++) {
            const pc = p[c] + [tx, ty, tz][c];
            out[c] += w[b] * pc;
        }
    }
    return out;
}

// Evaluate two moments. clip.setTime keeps ClayGL's millisecond convention.
for (const tms of [250, 750]) {
    clip.setTime(tms);
    result.scene.update();
    skeleton.update();

    const expectedWeight = tms / 1000; // linear 0 -> 1 over one glTF second
    const weights = character.getMorphWeights();
    assert.ok(Math.abs(weights[0] - expectedWeight) < 1e-6, 'weights sampled in seconds');

    // Non-zero expression in the actual draw attributes (bind space).
    const morphed = character.geometry.attributes.position.value;
    for (let v = 0; v < 3; v++) {
        assert.ok(Math.abs(morphed[v * 3 + 2] - expectedWeight) < 1e-6,
            'morphed z carries the mouth-open expression');
    }

    // Bone 0 x goes 2 -> 6; palette x = bone x - bind x(2).
    const palette = skeleton.getSubSkinMatrices(character.__uid__, character.joints);
    const expectedBone0Tx = (2 + 4 * expectedWeight) - 2;
    assert.ok(Math.abs(palette[12] - expectedBone0Tx) < 1e-6, 'bone animation reaches the palette');

    const skinned = [0, 1, 2].map((v) => skinOnCPU(palette, v, morphed));
    console.log('t=' + tms + 'ms weight=' + expectedWeight
        + ' bone0Tx=' + expectedBone0Tx
        + ' morphedZ=' + Array.from(morphed.filter((_, i) => i % 3 === 2)).join(',')
        + ' skinned=' + JSON.stringify(skinned));
}

// Zero weight restores the base bind-space shape before skinning.
clip.setTime(0);
result.scene.update();
assert.deepEqual(Array.from(character.geometry.attributes.position.value), Array.from(positions));
assert.ok(bone0.position.x === 2, 'TRS channel still drives the bone node');

console.log('MORPH_DEMO_OK');
