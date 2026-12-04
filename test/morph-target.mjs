import assert from 'node:assert/strict';
import GLTF from '../src/loader/GLTF.js';
import Scene from '../src/Scene.js';
import Node from '../src/Node.js';
import Joint from '../src/Joint.js';
import Skeleton from '../src/Skeleton.js';
import Shader from '../src/Shader.js';
import shadowmapSource from '../src/shader/source/shadowmap.glsl.js';

Shader.import(shadowmapSource);

const F = (a) => new Float32Array(a);
const EPS = 1e-5;

function approx(a, b, eps) {
    return Math.abs(a - b) <= (eps == null ? EPS : eps);
}
function approxArray(actual, expected, eps) {
    const tolerance = typeof eps === 'number' ? eps : EPS;
    assert.equal(actual.length, expected.length);
    for (let i = 0; i < expected.length; i++) {
        assert.ok(approx(actual[i], expected[i], tolerance),
            'index ' + i + ': ' + actual[i] + ' != ' + expected[i]);
    }
}

// Pack a list of typed arrays into one glTF buffer, one view per array.
// Returns the doc fragments plus a pristine copy of every input array so
// tests can prove the glTF input buffers are never rewritten.
function packBuffers(arrays) {
    const snapshots = arrays.map((a) => new a.constructor(a));
    let byteLength = 0;
    const bufferViews = arrays.map((a) => {
        const byteOffset = byteLength;
        byteLength += a.byteLength;
        return { buffer: 0, byteOffset, byteLength: a.byteLength };
    });
    const bytes = new Uint8Array(byteLength);
    let off = 0;
    for (const a of arrays) {
        bytes.set(new Uint8Array(a.buffer, a.byteOffset, a.byteLength), off);
        off += a.byteLength;
    }
    // Snapshot the exact bytes handed to the parser to prove sparse accessors
    // never write back into the glTF input buffer.
    const inputSnapshot = bytes.slice();
    return {
        buffer: bytes.buffer,
        bufferViews,
        snapshots,
        verifyUntouched(check) {
            for (let i = 0; i < arrays.length; i++) {
                const cur = arrays[i];
                const snap = snapshots[i];
                for (let j = 0; j < snap.length; j++) {
                    check(cur[j] === snap[j], 'input buffer ' + i + '[' + j + '] was modified');
                }
            }
            const current = new Uint8Array(bytes.buffer);
            check(current.length === inputSnapshot.length, 'input buffer length unchanged');
            for (let b = 0; b < inputSnapshot.length; b++) {
                check(current[b] === inputSnapshot[b], 'parsed glTF input byte ' + b + ' was rewritten');
            }
        }
    };
}

function parseDoc(doc, buffers) {
    return new GLTF({ includeTexture: false }).parse(doc, buffers);
}

// Minimal mock GL: records (re)uploads without any WebGL context.
function createMockGL() {
    let nextId = 1;
    const uploads = [];
    return {
        ARRAY_BUFFER: 34962,
        ELEMENT_ARRAY_BUFFER: 34963,
        DYNAMIC_DRAW: 35048,
        STATIC_DRAW: 35044,
        uploads,
        createBuffer() { return { id: nextId++ }; },
        bindBuffer() {},
        bufferData(target, data, usage) {
            uploads.push({ target, data: data.slice ? data.slice() : data, usage, length: data.length });
        },
        deleteBuffer() {}
    };
}

// ---------------------------------------------------------------------------
// Loader group
// ---------------------------------------------------------------------------

const loaderCases = [
    {
        group: 'loader',
        name: 'shared-mesh nodes keep independent weights across primitives and restore the base shape',
        run(check) {
            // Two primitives, two morph targets each; two nodes share the mesh.
            const p0 = F([0, 0, 0, 1, 0, 0, 0, 1, 0]);
            const p1 = F([2, 0, 0, 3, 0, 0, 2, 1, 0]);
            const t0a = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);
            const t0b = F([1, 0, 0, 1, 0, 0, 1, 0, 0]);
            const t1a = F([0, 1, 0, 0, 1, 0, 0, 1, 0]);
            const t1b = F([0, 0, 2, 0, 0, 2, 0, 0, 2]);
            const packed = packBuffers([p0, p1, t0a, t0b, t1a, t1b]);
            const doc = {
                asset: { version: '2.0' },
                buffers: [{ byteLength: packed.buffer.byteLength }],
                bufferViews: packed.bufferViews,
                accessors: [0, 1, 2, 3, 4, 5].map((i) => ({
                    bufferView: i, componentType: 5126, type: 'VEC3', count: 3
                })),
                meshes: [{
                    primitives: [
                        {
                            attributes: { POSITION: 0 },
                            targets: [{ POSITION: 2 }, { POSITION: 3 }]
                        },
                        {
                            attributes: { POSITION: 1 },
                            targets: [{ POSITION: 4 }, { POSITION: 5 }]
                        }
                    ]
                }],
                nodes: [
                    { mesh: 0, name: 'first' },
                    { mesh: 0, name: 'second' }
                ],
                scenes: [{ nodes: [0, 1] }],
                scene: 0
            };
            const result = parseDoc(doc, [packed.buffer]);
            const scene = result.scene;
            const first = result.nodes[0];
            const second = result.nodes[1];
            check(first instanceof Node && second instanceof Node, 'nodes created');

            // Multi-primitive node owns child meshes that share one weight set.
            const firstPrim0 = first.childAt(0);
            const firstPrim1 = first.childAt(1);
            const secondPrim0 = second.childAt(0);
            check(firstPrim0 && firstPrim1, 'two primitives under node');
            check(firstPrim0.geometry !== secondPrim0.geometry, 'each node owns its work geometry');
            check(firstPrim0.geometry.morph === secondPrim0.geometry.morph, 'morph descriptor (base/targets) is shared');

            // Geometry identity must never change frame to frame.
            const geoRef = firstPrim0.geometry;
            scene.update();
            check(firstPrim0.geometry === geoRef, 'geometry identity stable after update');

            // Defaults are all zero and the draw attributes equal the base shape.
            approxArray(first.getMorphWeights(), [0, 0]);
            approxArray(firstPrim0.geometry.attributes.position.value, p0);

            check(first.setMorphWeights([1, 0]) === first, 'setMorphWeights returns the node');
            second.setMorphWeights([0, 0.5]);
            scene.update();

            // first: base + targetA ; second: base + 0.5 * targetB
            approxArray(firstPrim0.geometry.attributes.position.value,
                [0, 0, 1, 1, 0, 1, 0, 1, 1]);
            approxArray(secondPrim0.geometry.attributes.position.value,
                [0.5, 0, 0, 1.5, 0, 0, 0.5, 1, 0]);
            // Both primitives of a node follow the same node weights.
            approxArray(firstPrim1.geometry.attributes.position.value,
                [2, 1, 0, 3, 1, 0, 2, 2, 0]);
            // The other node is not dragged along.
            approxArray(second.childAt(1).geometry.attributes.position.value,
                [2, 0, 1, 3, 0, 1, 2, 1, 1]);

            // getMorphWeights returns a copy.
            const exposed = first.getMorphWeights();
            exposed[0] = 99;
            check(first.getMorphWeights()[0] === 1, 'returned weights are a copy');

            // Negative and >1 weights are allowed finite values.
            first.setMorphWeights([-0.25, 1.5]);
            scene.update();
            // t0a moves z by +1, t0b moves x by +1 per vertex.
            approxArray(firstPrim0.geometry.attributes.position.value, [
                1.5, 0, -0.25,
                2.5, 0, -0.25,
                1.5, 1, -0.25
            ]);

            // Zero weights restore the base shape exactly.
            first.setMorphWeights([0, 0]);
            second.setMorphWeights([0, 0]);
            scene.update();
            approxArray(firstPrim0.geometry.attributes.position.value, p0);
            approxArray(secondPrim0.geometry.attributes.position.value, p0);
            approxArray(firstPrim1.geometry.attributes.position.value, p1);

            // Validation throws RangeError and keeps the previous values.
            assert.throws(() => first.setMorphWeights([1]), RangeError);
            assert.throws(() => first.setMorphWeights([1, NaN]), RangeError);
            assert.throws(() => first.setMorphWeights([1, Infinity]), RangeError);
            approxArray(first.getMorphWeights(), [0, 0]);

            // Existing buffer upload mechanism is notified on the same buffers.
            const gl = createMockGL();
            const renderer = { gl, __uid__: 11, getMaxJointNumber: () => 64 };
            const chunkBefore = geoRef.getBufferChunks(renderer)[0];
            const uploadCountBefore = gl.uploads.length;
            first.setMorphWeights([1, 0]);
            scene.update();
            geoRef.getBufferChunks(renderer);
            check(gl.uploads.length > uploadCountBefore, 'morph triggers buffer re-upload');
            const chunkAfter = geoRef.getBufferChunks(renderer)[0];
            check(chunkBefore.attributeBuffers[0].buffer === chunkAfter.attributeBuffers[0].buffer,
                'reuses the existing GL buffer instead of rebuilding geometry');

            // Unchanged weights must not recompute or re-upload.
            const uploadCountStable = gl.uploads.length;
            first.setMorphWeights([1, 0]);
            scene.update();
            geoRef.getBufferChunks(renderer);
            check(gl.uploads.length === uploadCountStable, 'unchanged weights do not re-upload buffers');

            packed.verifyUntouched(check);
        }
    },
    {
        group: 'loader',
        name: 'sparse targets (u8/u16/u32 indices, zero-base accessor), missing attributes and weight precedence',
        run(check) {
            // 4 vertices. Base positions and normals/tangents.
            const basePos = F([0, 0, 0, 1, 0, 0, 2, 0, 0, 3, 0, 0]);
            const baseNrm = F([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]);
            const baseTan = F([1, 0, 0, 1, 1, 0, 0, -1, 1, 0, 0, -1, 1, 0, 0, -1]);
            // Dense base deltas of target A, partially overridden by sparse.
            const densePosDelta = F([9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9]);
            const sparsePosValues = F([0, 0, 5, 0, 0, 7]); // vertices 1 and 3
            const sparsePosIdx = new Uint8Array([1, 3]); // unsigned byte indices
            const sparseNrmValues = F([1, 0, 0, 0, 1, 0]); // zero-base normal target
            const sparseNrmIdx = new Uint16Array([0, 2]); // unsigned short
            const sparseTanValues = F([0, 1, 0, 0, 0, 1]); // zero-base tangent target
            const sparseTanIdx = new Uint32Array([1, 2]); // unsigned int
            const packed = packBuffers([
                basePos, baseNrm, baseTan, densePosDelta,
                sparsePosIdx, sparsePosValues,
                sparseNrmIdx, sparseNrmValues,
                sparseTanIdx, sparseTanValues
            ]);
            const accessors = [
                { bufferView: 0, componentType: 5126, type: 'VEC3', count: 4 },
                { bufferView: 1, componentType: 5126, type: 'VEC3', count: 4 },
                { bufferView: 2, componentType: 5126, type: 'VEC4', count: 4 },
                // Target A position: dense base + u8 sparse overrides
                {
                    bufferView: 3, componentType: 5126, type: 'VEC3', count: 4,
                    sparse: {
                        count: 2,
                        indices: { bufferView: 4, componentType: 5121, byteOffset: 0 },
                        values: { bufferView: 5, byteOffset: 0 }
                    }
                },
                // Target B normal: no bufferView => zero base, u16 sparse
                {
                    componentType: 5126, type: 'VEC3', count: 4,
                    sparse: {
                        count: 2,
                        indices: { bufferView: 6, componentType: 5123, byteOffset: 0 },
                        values: { bufferView: 7, byteOffset: 0 }
                    }
                },
                // Target C tangent: no bufferView => zero base, u32 sparse
                {
                    componentType: 5126, type: 'VEC3', count: 4,
                    sparse: {
                        count: 2,
                        indices: { bufferView: 8, componentType: 5125, byteOffset: 0 },
                        values: { bufferView: 9, byteOffset: 0 }
                    }
                }
            ];
            const doc = {
                asset: { version: '2.0' },
                buffers: [{ byteLength: packed.buffer.byteLength }],
                bufferViews: packed.bufferViews,
                accessors,
                meshes: [{
                    // mesh.weights selects target A by default
                    weights: [1, 0, 0],
                    primitives: [{
                        attributes: { POSITION: 0, NORMAL: 1, TANGENT: 2 },
                        // A has no NORMAL/TANGENT, B has no POSITION/TANGENT, C no POSITION/NORMAL
                        targets: [{ POSITION: 3 }, { NORMAL: 4 }, { TANGENT: 5 }]
                    }]
                }],
                // node.weights override mesh.weights: target B is active initially.
                nodes: [
                    { mesh: 0, name: 'sparse-node', weights: [0, 1, 0] },
                    // No node weights: mesh.weights [1,0,0] must apply.
                    { mesh: 0, name: 'default-node' }
                ],
                scenes: [{ nodes: [0, 1] }],
                scene: 0
            };
            const result = parseDoc(doc, [packed.buffer]);
            const node = result.nodes[0];
            const geometry = node.geometry;
            const defaultNode = result.nodes[1];

            // Node weights win over mesh.weights: target B (normal-only) active.
            result.scene.update();
            approxArray(geometry.attributes.position.value, basePos, 'node weights override mesh weights');
            approxArray(geometry.attributes.normal.value.slice(0, 3),
                [1 / Math.SQRT2, 0, 1 / Math.SQRT2]);

            // The other node independently falls back to mesh.weights (target A).
            approxArray(defaultNode.getMorphWeights(), [1, 0, 0]);
            approxArray(defaultNode.geometry.attributes.position.value, [
                9, 9, 9, 1, 0, 5, 11, 9, 9, 3, 0, 7
            ]);

            // Explicitly selecting target A reproduces the sparse position target.
            node.setMorphWeights([1, 0, 0]);
            result.scene.update();
            const expectedPosA = [
                9, 9, 9, // vertex 0 keeps dense base delta
                1 + 0, 0 + 0, 0 + 5, // sparse override (0,0,5)
                11, 9, 9, // vertex 2 dense
                3 + 0, 0 + 0, 0 + 7 // sparse override (0,0,7)
            ];
            approxArray(geometry.attributes.position.value, expectedPosA);

            // Back to the sparse normal target.
            node.setMorphWeights([0, 1, 0]);
            result.scene.update();
            approxArray(geometry.attributes.position.value, basePos, 'target B has no POSITION delta');
            const morphedNormals = geometry.attributes.normal.value;
            // v0: (1,0,1) normalized; v2: (0,1,1) normalized; others unchanged.
            approxArray(morphedNormals.slice(0, 3), [1 / Math.SQRT2, 0, 1 / Math.SQRT2]);
            approxArray(morphedNormals.slice(6, 9), [0, 1 / Math.SQRT2, 1 / Math.SQRT2]);
            approxArray(morphedNormals.slice(3, 6), [0, 0, 1]);

            // Tangent target: xyz morphed and re-orthogonalized, w handedness kept.
            node.setMorphWeights([0, 0, 1]);
            result.scene.update();
            const tangent = geometry.attributes.tangent.value;
            check(tangent[7] === -1, 'tangent w of vertex 1 keeps base handedness');
            check(tangent[11] === -1, 'tangent w of vertex 2 keeps base handedness');
            // v1 base tangent (1,0,0,-1) + delta (0,1,0), normal is base (0,0,1):
            // already orthogonal, unitized => (1/sqrt2, 1/sqrt2, 0)
            approxArray(tangent.slice(4, 7), [1 / Math.SQRT2, 1 / Math.SQRT2, 0]);

            // All targets at once, then back to zero restores base arrays.
            node.setMorphWeights([1, 1, 1]);
            result.scene.update();
            node.setMorphWeights([0, 0, 0]);
            result.scene.update();
            approxArray(geometry.attributes.position.value, basePos);
            approxArray(geometry.attributes.normal.value, baseNrm);
            approxArray(geometry.attributes.tangent.value, baseTan);

            packed.verifyUntouched(check);
        }
    }
];

// ---------------------------------------------------------------------------
// Sampling group
// ---------------------------------------------------------------------------

function morphMeshDoc(meshArrays, nodeCount) {
    const packed = packBuffers(meshArrays);
    const accessors = meshArrays.map((_, i) => ({
        bufferView: i, componentType: 5126, type: 'VEC3', count: 3
    }));
    const nodes = [];
    for (let i = 0; i < nodeCount; i++) {
        nodes.push({ mesh: 0, name: 'morph' + i });
    }
    const doc = {
        asset: { version: '2.0' },
        buffers: [{ byteLength: packed.buffer.byteLength }],
        bufferViews: packed.bufferViews,
        accessors,
        meshes: [{
            primitives: [{
                attributes: { POSITION: 0 },
                // One morph target per delta array after the base.
                targets: meshArrays.slice(1).map((_, i) => ({ POSITION: i + 1 }))
            }]
        }],
        nodes,
        scenes: [{ nodes: nodes.map((_, i) => i) }],
        scene: 0
    };
    return { doc, buffer: packed.buffer };
}

const samplingCases = [
    {
        group: 'sampling',
        name: 'LINEAR and STEP weights use flat SCALAR output with clamping, distinct key times and TRS',
        run(check) {
            const base = F([0, 0, 0, 1, 0, 0, 0, 1, 0]);
            const d0 = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);
            const d1 = F([1, 0, 0, 1, 0, 0, 1, 0, 0]);
            const { doc, buffer } = morphMeshDoc([base, d0, d1], 2);

            // Sampler inputs/outputs (seconds in glTF).
            const linearTime = F([0, 1]);
            const linearOut = F([0, 0, 2, 2]); // 2 keys x 2 weights
            const stepTime = F([0.5, 1.5]);
            const stepOut = F([0.5, 0.5, 1.5, 1.5]);
            const trsTime = F([0, 2]);
            const trsOut = F([0, 0, 0, 4, 0, 0]);
            const extra = packBuffers([linearTime, linearOut, stepTime, stepOut, trsTime, trsOut]);
            doc.buffers.push({ byteLength: extra.buffer.byteLength });
            const baseViewCount = doc.bufferViews.length;
            extra.bufferViews.forEach((v) => {
                v.buffer = 1;
                doc.bufferViews.push(v);
            });
            const v = (i) => baseViewCount + i;
            doc.accessors.push(
                { bufferView: v(0), componentType: 5126, type: 'SCALAR', count: 2 },
                { bufferView: v(1), componentType: 5126, type: 'SCALAR', count: 4 },
                { bufferView: v(2), componentType: 5126, type: 'SCALAR', count: 2 },
                { bufferView: v(3), componentType: 5126, type: 'SCALAR', count: 4 },
                { bufferView: v(4), componentType: 5126, type: 'SCALAR', count: 2 },
                { bufferView: v(5), componentType: 5126, type: 'VEC3', count: 2 }
            );
            const a = (i) => baseViewCount + i;
            doc.animations = [{
                samplers: [
                    { input: a(0), output: a(1), interpolation: 'LINEAR' },
                    { input: a(2), output: a(3), interpolation: 'STEP' },
                    { input: a(4), output: a(5), interpolation: 'LINEAR' }
                ],
                channels: [
                    { sampler: 0, target: { node: 0, path: 'weights' } },
                    { sampler: 1, target: { node: 1, path: 'weights' } },
                    { sampler: 2, target: { node: 0, path: 'translation' } }
                ]
            }];
            const result = parseDoc(doc, [buffer, extra.buffer]);
            check(result.clips.length === 1, 'one clip created');
            const clip = result.clips[0];
            const n0 = result.nodes[0];
            const n1 = result.nodes[1];
            const weightsTrack = clip.tracks.find((t) => t.targetNodeIndex === 0
                && t.channels.weights);
            check(weightsTrack && weightsTrack.channels.weights.length === 4,
                'weights channel is a flat SCALAR array, not vec3 samples');

            // LINEAR weights, seconds -> milliseconds.
            clip.setTime(0);
            approxArray(n0.getMorphWeights(), [0, 0]);
            clip.setTime(500);
            approxArray(n0.getMorphWeights(), [1, 1]);
            clip.setTime(1000);
            approxArray(n0.getMorphWeights(), [2, 2]);
            // Clamp beyond both ends.
            clip.setTime(5000);
            approxArray(n0.getMorphWeights(), [2, 2]);
            clip.setTime(-1000);
            approxArray(n0.getMorphWeights(), [0, 0]);

            // STEP weights on a different key timeline.
            clip.setTime(500);
            approxArray(n1.getMorphWeights(), [0.5, 0.5]);
            clip.setTime(1000);
            approxArray(n1.getMorphWeights(), [0.5, 0.5], 'STEP holds the previous key');
            clip.setTime(1500);
            approxArray(n1.getMorphWeights(), [1.5, 1.5]);

            // TRS channel with its own key times still works.
            clip.setTime(1000);
            check(approx(n0.position.x, 2), 'TRS translation sampled at half of 2s');

            // Reverse, far-to-near and repeated sampling never accumulate.
            clip.setTime(1000);
            clip.setTime(200);
            clip.setTime(1000);
            approxArray(n0.getMorphWeights(), [2, 2]);
            clip.setTime(500);
            clip.setTime(500);
            approxArray(n0.getMorphWeights(), [1, 1]);
            result.scene.update();
            approxArray(n0.geometry ? n0.geometry.attributes.position.value
                : n0.childAt(0).geometry.attributes.position.value,
            [1, 0, 1, 2, 0, 1, 1, 1, 1]);
        }
    },
    {
        group: 'sampling',
        name: 'CUBICSPLINE weights and TRS scale tangents by adjacent key seconds',
        run(check) {
            const base = F([0, 0, 0, 1, 0, 0, 0, 1, 0]);
            const d0 = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);
            const { doc, buffer } = morphMeshDoc([base, d0], 2);

            // One morph target, two keys one second apart.
            // Per key: in-tangent, value, out-tangent.
            const wTime = F([0, 1]);
            const wOut = F([
                0, 0, 2, // key0: in=0, v=0, out=2 / second
                3, 1, 0  // key1: in=3 / second, v=1, out=0
            ]);
            // Translation cubic spline, same timeline semantics.
            const tTime = F([0, 1]);
            const tOut = F([
                0, 0, 0, 0, 0, 0, 10, 0, 0, // key0
                0, 0, 0, 2, 0, 0, 0, 0, 0   // key1 value (2,0,0)
            ]);
            const extra = packBuffers([wTime, wOut, tTime, tOut]);
            doc.buffers.push({ byteLength: extra.buffer.byteLength });
            const baseViewCount = doc.bufferViews.length;
            extra.bufferViews.forEach((vw) => { vw.buffer = 1; doc.bufferViews.push(vw); });
            const v = (i) => baseViewCount + i;
            doc.accessors.push(
                { bufferView: v(0), componentType: 5126, type: 'SCALAR', count: 2 },
                { bufferView: v(1), componentType: 5126, type: 'SCALAR', count: 6 },
                { bufferView: v(2), componentType: 5126, type: 'SCALAR', count: 2 },
                { bufferView: v(3), componentType: 5126, type: 'VEC3', count: 6 }
            );
            const a = (i) => baseViewCount + i;
            doc.animations = [{
                samplers: [
                    { input: a(0), output: a(1), interpolation: 'CUBICSPLINE' },
                    { input: a(2), output: a(3), interpolation: 'CUBICSPLINE' }
                ],
                channels: [
                    { sampler: 0, target: { node: 0, path: 'weights' } },
                    { sampler: 1, target: { node: 1, path: 'translation' } }
                ]
            }];
            const result = parseDoc(doc, [buffer, extra.buffer]);
            const clip = result.clips[0];
            const n0 = result.nodes[0];
            const n1 = result.nodes[1];

            clip.setTime(0);
            check(approx(n0.getMorphWeights()[0], 0), 'cubic start value');
            clip.setTime(1000);
            check(approx(n0.getMorphWeights()[0], 1), 'cubic end value');
            // Hand-computed midpoint with dt = 1 second: 0.375.
            clip.setTime(500);
            check(approx(n0.getMorphWeights()[0], 0.375, 1e-6),
                'cubic spline midpoint matches tangent math in seconds');

            // Translation midpoint: v0=0, out0=10, in1=0, v1=2.
            // 0.125*10 + 0.5*2 = 2.25
            check(approx(n1.position.x, 2.25, 1e-6), 'TRS cubic spline still works');

            // Clamping keeps end values.
            clip.setTime(9000);
            check(approx(n0.getMorphWeights()[0], 1), 'cubic clamps to end value');
            check(approx(n1.position.x, 2, 1e-6), 'TRS clamps to end value');

            // The sampled weight really drives the draw attributes after update.
            clip.setTime(500);
            result.scene.update();
            const pos = n0.geometry.attributes.position.value;
            approxArray(pos, [0, 0, 0.375, 1, 0, 0.375, 0, 1, 0.375], 1e-6);
        }
    }
];

// ---------------------------------------------------------------------------
// Skinning group
// ---------------------------------------------------------------------------

function skinDoc(withMorph) {
    const positions = F([0, 0, 0, 1, 0, 0, 0, 1, 0]);
    const normals = F([0, 0, 1, 0, 0, 1, 0, 0, 1]);
    const weights4 = F([1, 0, 0, 0, 0, 1, 0, 0, 0.5, 0.5, 0, 0]);
    const joints = F([0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0]);
    const arrays = [positions, normals, weights4, joints];
    let morphDelta = null;
    if (withMorph) {
        morphDelta = F([0, 0, 2, 0, 0, 2, 0, 0, 2]);
        arrays.push(morphDelta);
    }
    const packed = packBuffers(arrays);
    const accessors = [
        { bufferView: 0, componentType: 5126, type: 'VEC3', count: 3 },
        { bufferView: 1, componentType: 5126, type: 'VEC3', count: 3 },
        { bufferView: 2, componentType: 5126, type: 'VEC4', count: 3 },
        { bufferView: 3, componentType: 5126, type: 'VEC4', count: 3 }
    ];
    if (withMorph) {
        accessors.push({ bufferView: 4, componentType: 5126, type: 'VEC3', count: 3 });
    }
    // Non-unit inverse bind matrices: pure translations.
    const ibm = F([
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2, 1, 0, 1,
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 4, -1, 3, 1
    ]);
    const ibmPacked = packBuffers([ibm]);
    const ibmViewIndex = packed.bufferViews.length;
    ibmPacked.bufferViews.forEach((vw) => { vw.buffer = 1; packed.bufferViews.push(vw); });
    accessors.push({ bufferView: ibmViewIndex, componentType: 5126, type: 'MAT4', count: 2 });
    const ibmAccessorIndex = accessors.length - 1;

    const primitive = {
        attributes: { POSITION: 0, NORMAL: 1, WEIGHTS_0: 2, JOINTS_0: 3 }
    };
    if (withMorph) {
        primitive.targets = [{ POSITION: 4 }];
    }
    const doc = {
        asset: { version: '2.0' },
        buffers: [
            { byteLength: packed.buffer.byteLength },
            { byteLength: ibmPacked.buffer.byteLength }
        ],
        bufferViews: packed.bufferViews,
        accessors,
        meshes: [{ primitives: [primitive] }],
        skins: [{ joints: [1, 2], inverseBindMatrices: ibmAccessorIndex }],
        nodes: [
            { mesh: 0, skin: 0, name: 'character', translation: [10, 10, 10] },
            { name: 'joint0' },
            { name: 'joint1' }
        ],
        scenes: [{ nodes: [0, 1, 2] }],
        scene: 0
    };
    return { doc, buffers: [packed.buffer, ibmPacked.buffer], morphDelta };
}

const skinningCases = [
    {
        group: 'skinning',
        name: 'morph is applied in bind space then skinned with a non-unit inverse bind matrix',
        run(check) {
            const { doc, buffers } = skinDoc(true);
            const result = parseDoc(doc, buffers);
            const character = result.nodes[0];
            const joint0 = result.nodes[1];
            const joint1 = result.nodes[2];
            const mesh = character; // single primitive node is replaced by a Mesh
            const skeleton = mesh.skeleton;
            check(skeleton instanceof Skeleton, 'skeleton attached');
            check(Array.isArray(mesh.joints) && mesh.joints.length === 2, 'joint indices attached');

            // Move the bones away from the bind pose.
            joint0.position.set(5, 0, 0);
            joint1.position.set(0, 6, 0);
            result.scene.update();
            skeleton.update();

            const palette = skeleton.getSubSkinMatrices(mesh.__uid__, mesh.joints);
            // S0 = translation(5,0,0) * IBM0(-2,1,0) = translation(3,1,0)
            approxArray(palette.slice(12, 16), [3, 1, 0, 1]);
            // S1 = translation(0,6,0) * IBM1(4,-1,3) = translation(4,5,3)
            approxArray(palette.slice(16 + 12, 16 + 16), [4, 5, 3, 1]);

            // Zero weights: bind-space positions stay untouched by node world transform.
            character.setMorphWeights([0]);
            result.scene.update();
            approxArray(mesh.geometry.attributes.position.value,
                [0, 0, 0, 1, 0, 0, 0, 1, 0], 1e-6);

            // Morph first (bind space), skinning is a separate step afterwards.
            character.setMorphWeights([1]);
            result.scene.update();
            const morphed = mesh.geometry.attributes.position.value;
            approxArray(morphed, [0, 0, 2, 1, 0, 2, 0, 1, 2], 1e-6);

            function skinnedPoint(p, weights) {
                const out = [0, 0, 0];
                const skinT = [[3, 1, 0], [4, 5, 3]];
                for (let k = 0; k < 2; k++) {
                    const w = weights[k];
                    for (let c = 0; c < 3; c++) {
                        out[c] += w * (p[c] + skinT[k][c]);
                    }
                }
                return out;
            }
            // v0 fully on joint0
            approxArray(skinnedPoint([0, 0, 2], [1, 0]), [3, 1, 2]);
            // v1 fully on joint1
            approxArray(skinnedPoint([1, 0, 2], [0, 1]), [5, 5, 5]);
            // v2 split 50/50
            approxArray(skinnedPoint([0, 1, 2], [0.5, 0.5]),
                [0.5 * (3) + 0.5 * (4), 0.5 * (2) + 0.5 * (6), 0.5 * (2) + 0.5 * (5)]);

            // Bounding box belongs to this instance and tracks morphed points.
            const bbox = mesh.geometry.boundingBox;
            check(approx(bbox.max.array[2], 2), 'bounding box follows the morphed shape');
            character.setMorphWeights([0]);
            result.scene.update();
            check(approx(bbox.max.array[2], 0), 'bounding box restored with base shape');
        }
    },
    {
        group: 'skinning',
        name: 'normal/tangent morph with zero-length fallback and unmorpped skinning path',
        run(check) {
            // Build a tangent-bearing skinned mesh whose normal delta cancels
            // the base normal at vertex 0 when fully weighted.
            const positions = F([0, 0, 0, 1, 0, 0]);
            const normals = F([1, 0, 0, 0, 1, 0]);
            const tangents = F([0, 1, 0, 1, 1, 0, 0, -1]);
            const weights4 = F([1, 0, 0, 0, 1, 0, 0, 0]);
            const joints = F([0, 0, 0, 0, 0, 0, 0, 0]);
            const normalDelta = F([-1, 0, 0, 1, 0, 0]); // cancels v0 normal -> zero length
            const tangentDelta = F([1, 0, 0, 0, -1, 0]);
            const packed = packBuffers([
                positions, normals, tangents, weights4, joints, normalDelta, tangentDelta
            ]);
            const ibm = F([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]);
            const ibmPacked = packBuffers([ibm]);
            const ibmView = packed.bufferViews.length;
            ibmPacked.bufferViews.forEach((vw) => { vw.buffer = 1; packed.bufferViews.push(vw); });
            const doc = {
                asset: { version: '2.0' },
                buffers: [{ byteLength: packed.buffer.byteLength }, { byteLength: ibmPacked.buffer.byteLength }],
                bufferViews: packed.bufferViews,
                accessors: [
                    { bufferView: 0, componentType: 5126, type: 'VEC3', count: 2 },
                    { bufferView: 1, componentType: 5126, type: 'VEC3', count: 2 },
                    { bufferView: 2, componentType: 5126, type: 'VEC4', count: 2 },
                    { bufferView: 3, componentType: 5126, type: 'VEC4', count: 2 },
                    { bufferView: 4, componentType: 5126, type: 'VEC4', count: 2 },
                    { bufferView: 5, componentType: 5126, type: 'VEC3', count: 2 },
                    { bufferView: 6, componentType: 5126, type: 'VEC3', count: 2 },
                    { bufferView: ibmView, componentType: 5126, type: 'MAT4', count: 1 }
                ],
                meshes: [{
                    primitives: [{
                        attributes: { POSITION: 0, NORMAL: 1, TANGENT: 2, WEIGHTS_0: 3, JOINTS_0: 4 },
                        targets: [{ NORMAL: 5, TANGENT: 6 }]
                    }]
                }],
                skins: [{ joints: [1], inverseBindMatrices: 7 }],
                nodes: [
                    { mesh: 0, skin: 0, name: 'character' },
                    { name: 'joint0' }
                ],
                scenes: [{ nodes: [0, 1] }],
                scene: 0
            };
            const result = parseDoc(doc, [packed.buffer, ibmPacked.buffer]);
            const character = result.nodes[0];
            const joint0 = result.nodes[1];
            const skeleton = character.skeleton;
            const geometry = character.geometry;

            character.setMorphWeights([1]);
            result.scene.update();
            const normal = geometry.attributes.normal.value;
            // v0 normal (1,0,0) + (-1,0,0) = 0 length -> keep base direction.
            approxArray(normal.slice(0, 3), [1, 0, 0]);
            // v1 normal (0,1,0)+(1,0,0) normalized.
            approxArray(normal.slice(3, 6), [1 / Math.SQRT2, 1 / Math.SQRT2, 0]);
            for (let i = 0; i < normal.length; i++) {
                check(isFinite(normal[i]), 'no NaN in morphed normals');
            }

            const tangent = geometry.attributes.tangent.value;
            check(tangent[3] === 1 && tangent[7] === -1, 'tangent handedness preserved');
            // v0 tangent (0,1,0)+(1,0,0) = (1,1,0), orthogonal to normal (1,0,0):
            // subtract dot=1 * normal -> (0,1,0), unitized.
            approxArray(tangent.slice(0, 3), [0, 1, 0]);
            for (let i = 0; i < tangent.length; i++) {
                check(isFinite(tangent[i]), 'no NaN in morphed tangents');
            }

            // Bone animation still drives the palette with the identity IBM.
            joint0.position.set(7, 0, 0);
            result.scene.update();
            skeleton.update();
            const palette = skeleton.getSubSkinMatrices(character.__uid__, character.joints);
            approxArray(palette.slice(12, 16), [7, 0, 0, 1]);

            // Unmorphed skinning path remains available.
            character.setMorphWeights([0]);
            result.scene.update();
            approxArray(geometry.attributes.normal.value, [1, 0, 0, 0, 1, 0]);
            approxArray(geometry.attributes.tangent.value, [0, 1, 0, 1, 1, 0, 0, -1]);
        }
    }
];

const cases = [...loaderCases, ...samplingCases, ...skinningCases];

export default cases;
export { cases };
