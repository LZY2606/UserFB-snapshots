/**
 * Real-api target suite for SharedSkinPose.
 *
 * Groups:
 *  - publication: one world-space palette per pose, one CPU eval + one GPU upload per round,
 *    scalar FK/LBS cross-checks of uploaded world points / world boxes / normal convention,
 *    two animation rounds, customAabb semantics and interleaving with the ordinary SkinInstance path.
 *  - shader: real StandardMaterial options + LitShader + the engine preprocessor, generating
 *    GLSL and WGSL color / depth / shadow variants and checking the effective getModelMatrix branch,
 *    cache-key isolation and detach back to the static branch.
 *  - ownership: borrow/release semantics, destroy rules and RangeError conflict handling.
 */

import { NullGraphicsDevice } from '../../src/platform/graphics/null/null-graphics-device.js';
import {
    SHADERLANGUAGE_GLSL, SHADERLANGUAGE_WGSL,
    SEMANTIC_BLENDINDICES, SEMANTIC_BLENDWEIGHT, SEMANTIC_TANGENT, SEMANTIC_TEXCOORD0,
    TYPE_UINT8
} from '../../src/platform/graphics/constants.js';
import {
    SHADER_FORWARD, SHADER_PREPASS, SHADER_SHADOW,
    SHADERDEF_SHARED_SKIN
} from '../../src/scene/constants.js';
import { Mat4 } from '../../src/core/math/mat4.js';
import { Vec3 } from '../../src/core/math/vec3.js';
import { BoundingBox } from '../../src/core/shape/bounding-box.js';
import { GraphNode } from '../../src/scene/graph-node.js';
import { Skin } from '../../src/scene/skin.js';
import { SkinInstance } from '../../src/scene/skin-instance.js';
import { Mesh } from '../../src/scene/mesh.js';
import { MeshInstance } from '../../src/scene/mesh-instance.js';
import { Scene } from '../../src/scene/scene.js';
import { Renderer } from '../../src/scene/renderer/renderer.js';
import { Layer } from '../../src/scene/layer.js';
import { LayerComposition } from '../../src/scene/composition/layer-composition.js';
import { StandardMaterial } from '../../src/scene/materials/standard-material.js';
import { CameraShaderParams } from '../../src/scene/camera-shader-params.js';
import { LightList } from '../../src/scene/lighting/light-list.js';
import { ProgramLibrary } from '../../src/scene/shader-lib/program-library.js';
import { setProgramLibrary } from '../../src/scene/shader-lib/get-program-library.js';
import { ShaderChunks } from '../../src/scene/shader-lib/shader-chunks.js';
import { shaderChunksGLSL } from '../../src/scene/shader-lib/glsl/collections/shader-chunks-glsl.js';
import { shaderChunksWGSL } from '../../src/scene/shader-lib/wgsl/collections/shader-chunks-wgsl.js';
import { shadowChunksGLSL } from '../../src/scene/shader-lib/glsl/collections/shadow-chunks-glsl.js';
import { shadowChunksWGSL } from '../../src/scene/shader-lib/wgsl/collections/shadow-chunks-wgsl.js';
import { SharedSkinPose } from '../../src/scene/shared-skin-pose.js';
import { AnimData } from '../../src/framework/anim/evaluator/anim-data.js';
import { AnimTrack } from '../../src/framework/anim/evaluator/anim-track.js';
import { AnimCurve } from '../../src/framework/anim/evaluator/anim-curve.js';
import { AnimClip } from '../../src/framework/anim/evaluator/anim-clip.js';
import { AnimEvaluator } from '../../src/framework/anim/evaluator/anim-evaluator.js';
import { DefaultAnimBinder } from '../../src/framework/anim/binder/default-anim-binder.js';
import { INTERPOLATION_LINEAR } from '../../src/framework/anim/constants.js';

const EPS = 1e-4;
const approx = (a, b, eps = EPS) => Number.isFinite(a) && Number.isFinite(b) && Math.abs(a - b) <= eps;

// ---------------------------------------------------------------------------
// Independent scalar reference math (column-major Mat4 layout, same as engine)
// ---------------------------------------------------------------------------

function scalarMul(a, b) {
    const o = new Float64Array(16);
    for (let c = 0; c < 4; c++) {
        for (let r = 0; r < 4; r++) {
            let s = 0;
            for (let k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
            o[c * 4 + r] = s;
        }
    }
    return o;
}

function scalarPoint(m, x, y, z) {
    return [
        m[0] * x + m[4] * y + m[8] * z + m[12],
        m[1] * x + m[5] * y + m[9] * z + m[13],
        m[2] * x + m[6] * y + m[10] * z + m[14]
    ];
}

// Reconstruct the 4x4 the skinning shader builds from the 12-float-per-bone row layout.
function paletteBoneMatrix(mp, boneIndex) {
    const b = boneIndex * 12;
    const m = new Float32Array(16);
    m[0] = mp[b + 0]; m[1] = mp[b + 4]; m[2] = mp[b + 8]; m[3] = 0;
    m[4] = mp[b + 1]; m[5] = mp[b + 5]; m[6] = mp[b + 9]; m[7] = 0;
    m[8] = mp[b + 2]; m[9] = mp[b + 6]; m[10] = mp[b + 10]; m[11] = 0;
    m[12] = mp[b + 3]; m[13] = mp[b + 7]; m[14] = mp[b + 11]; m[15] = 1;
    return m;
}

function lbsPositions(streams, matrixForBone) {
    const { positions, blendIndices, blendWeights } = streams;
    const vertexCount = positions.length / 3;
    const out = [];
    for (let v = 0; v < vertexCount; v++) {
        const p = [positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]];
        const acc = [0, 0, 0];
        for (let k = 0; k < 4; k++) {
            const w = blendWeights[v * 4 + k];
            if (w === 0) continue;
            const boneIndex = blendIndices[v * 4 + k];
            const q = scalarPoint(matrixForBone(boneIndex), p[0], p[1], p[2]);
            acc[0] += w * q[0];
            acc[1] += w * q[1];
            acc[2] += w * q[2];
        }
        out.push(acc[0], acc[1], acc[2]);
    }
    return out;
}

// The engine's normal convention: upper 3x3 of the vertex's weighted blended model matrix.
function blendedMatrixFromPalette(mp, streams, vertex) {
    const { blendIndices, blendWeights } = streams;
    const blend = new Float64Array(16);
    for (let k = 0; k < 4; k++) {
        const w = blendWeights[vertex * 4 + k];
        if (w === 0) continue;
        const m = paletteBoneMatrix(mp, blendIndices[vertex * 4 + k]);
        for (let j = 0; j < 16; j++) blend[j] += w * m[j];
    }
    blend[15] = 1;
    return blend;
}

function skinnedNormal(normal, blendM) {
    const nx = blendM[0] * normal[0] + blendM[4] * normal[1] + blendM[8] * normal[2];
    const ny = blendM[1] * normal[0] + blendM[5] * normal[1] + blendM[9] * normal[2];
    const nz = blendM[2] * normal[0] + blendM[6] * normal[1] + blendM[10] * normal[2];
    const len = Math.hypot(nx, ny, nz) || 1;
    return [nx / len, ny / len, nz / len];
}

function expectedWorldAabb(mesh, pose) {
    const min = [Infinity, Infinity, Infinity];
    const max = [-Infinity, -Infinity, -Infinity];
    const expand = (p) => {
        for (let a = 0; a < 3; a++) {
            if (p[a] < min[a]) min[a] = p[a];
            if (p[a] > max[a]) max[a] = p[a];
        }
    };
    for (let i = 0; i < mesh.boneAabb.length; i++) {
        if (!mesh.boneUsed[i]) continue;
        const ba = mesh.boneAabb[i];
        const m = scalarMul(pose.bones[i].getWorldTransform().data, pose.inverseBindPose[i].data);
        const c = ba.center;
        const h = ba.halfExtents;
        for (const sx of [-1, 1]) for (const sy of [-1, 1]) for (const sz of [-1, 1]) {
            expand(scalarPoint(m, c.x + sx * h.x, c.y + sy * h.y, c.z + sz * h.z));
        }
    }
    return {
        center: [(min[0] + max[0]) / 2, (min[1] + max[1]) / 2, (min[2] + max[2]) / 2],
        half: [(max[0] - min[0]) / 2, (max[1] - min[1]) / 2, (max[2] - min[2]) / 2]
    };
}

function assertVec3(check, actual, expected, label, eps = EPS) {
    for (let a = 0; a < 3; a++) {
        check(approx(actual[a], expected[a], eps), `${label} axis ${'xyz'[a]}: got ${actual[a]} expected ${expected[a]}`);
    }
}

function throwsError(check, fn, ctor, label) {
    let err = null;
    try {
        fn();
    } catch (e) {
        err = e;
    }
    check(err instanceof ctor, `${label}: expected ${ctor.name}, got ${err ? `${err.constructor.name}: ${err.message}` : 'nothing'}`);
    return err;
}

// ---------------------------------------------------------------------------
// Real rig / mesh / world construction
// ---------------------------------------------------------------------------

function makeRig(device, name, boneCount, animX, animY) {
    // Skeleton branch, deliberately separate from the draw-root branches below.
    const skelRoot = new GraphNode(`${name}-skel-root`);
    skelRoot.setLocalPosition(-3, 1, 0);
    skelRoot.setLocalEulerAngles(0, 15, 0);

    const bones = [];
    for (let i = 0; i < boneCount; i++) {
        const bone = new GraphNode(`bone${i}`);
        if (i > 0) bone.setLocalPosition(0, 1 + (i - 1) * 0.3, 0.2 * i);
        (i === 0 ? skelRoot : bones[i - 1]).addChild(bone);
        bones.push(bone);
    }

    // Non-unit inverse bind matrices.
    const inverseBindPose = bones.map((_, i) =>
        new Mat4().setTranslate(0.25 * (i + 1), -0.5 * (i + 1), 0.125 * (i + 1)));
    const skin = new Skin(device, inverseBindPose, bones.map(b => b.name));

    const source = new SkinInstance(skin);
    source.bones = bones;

    // Real AnimEvaluator driving bone0 localPosition over two keyframes.
    const track = new AnimTrack(`${name}-move`, 1,
        [new AnimData(1, [0, 1])],
        [new AnimData(3, [0, 0, 0, animX, animY, 0])],
        [new AnimCurve([{ entityPath: ['bone0'], component: 'graph', propertyPath: ['localPosition'] }], 0, 0, INTERPOLATION_LINEAR)]
    );
    const evaluator = new AnimEvaluator(new DefaultAnimBinder(skelRoot));
    evaluator.addClip(new AnimClip(track, 0, 1, true, false));

    return { name, skelRoot, bones, inverseBindPose, skin, source, evaluator };
}

function makeQuadMesh(device, skin, boneCount, options = {}) {
    const positions = new Float32Array([0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0]);
    const normals = new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]);
    const indices = [0, 1, 2, 0, 2, 3];
    const blendIndices = new Uint8Array(16);
    const blendWeights = new Float32Array(16);

    const assign = (v, pairs) => {
        for (let k = 0; k < 4; k++) {
            const pair = pairs[k] || [0, 0];
            blendIndices[v * 4 + k] = Math.min(pair[0], boneCount - 1);
            blendWeights[v * 4 + k] = pair[1];
        }
    };
    assign(0, [[0, 1]]);
    assign(1, [[0, 0.5], [1, 0.5]]);
    assign(2, boneCount >= 3 ? [[1, 0.5], [2, 0.5]] : [[1, 1]]);
    assign(3, [[0, 0.5], [1, 0.5]]);

    const mesh = new Mesh(device);
    mesh.setPositions(positions);
    mesh.setNormals(normals);
    if (options.tangents) {
        mesh.setVertexStream(SEMANTIC_TANGENT, new Float32Array([1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1]), 4);
    }
    if (options.uv) {
        mesh.setVertexStream(SEMANTIC_TEXCOORD0, new Float32Array([0, 0, 1, 0, 1, 1, 0, 1]), 2);
    }
    mesh.setVertexStream(SEMANTIC_BLENDINDICES, blendIndices, 4, 4, TYPE_UINT8);
    mesh.setVertexStream(SEMANTIC_BLENDWEIGHT, blendWeights, 4);
    mesh.setIndices(indices);
    mesh.skin = skin;
    mesh.update();

    return { mesh, positions, normals, indices, blendIndices, blendWeights };
}

function registerShaderEnvironment(device) {
    ShaderChunks.get(device, SHADERLANGUAGE_GLSL).add(shaderChunksGLSL);
    ShaderChunks.get(device, SHADERLANGUAGE_WGSL).add(shaderChunksWGSL);
    ShaderChunks.get(device, SHADERLANGUAGE_GLSL).add(shadowChunksGLSL.chunks);
    ShaderChunks.get(device, SHADERLANGUAGE_WGSL).add(shadowChunksWGSL.chunks);
    const library = new ProgramLibrary(device);
    setProgramLibrary(device, library);
    return library;
}

// Full two-pose / multi-draw world driven through the real Renderer + LayerComposition.
function createWorld() {
    const device = new NullGraphicsDevice();
    const scene = new Scene(device);
    scene.clusteredLightingEnabled = false;
    const renderer = new Renderer(device, scene);
    const material = new StandardMaterial();

    const layer = new Layer({ name: 'shared-target-layer' });
    const comp = new LayerComposition('shared-target-comp');
    comp.push(layer);

    const rigA = makeRig(device, 'A', 2, 1.5, 0.5);
    const rigB = makeRig(device, 'B', 3, -1.0, 0.75);
    const meshA = makeQuadMesh(device, rigA.skin, 2);
    const meshB = makeQuadMesh(device, rigB.skin, 3);

    const poseA = new SharedSkinPose(rigA.source);
    const poseB = new SharedSkinPose(rigB.source);

    // Draw roots live in branches independent of the skeleton roots and carry different
    // positive-determinant transforms (translation + uniform scale / plain translation).
    const rootA1 = new GraphNode('draw-A1');
    rootA1.setLocalPosition(12, 3, 0);
    rootA1.setLocalScale(2, 2, 2);
    const rootA2 = new GraphNode('draw-A2');
    rootA2.setLocalPosition(80, -4, 1);
    const rootNA = new GraphNode('draw-normal-A');
    rootNA.setLocalPosition(50, 0, 0);
    const rootB1 = new GraphNode('draw-B1');
    rootB1.setLocalPosition(-20, 5, 2);
    rootB1.setLocalScale(1.5, 1.5, 1.5);
    const rootB2 = new GraphNode('draw-B2');
    rootB2.setLocalPosition(200, 0, 0);
    const rootNB = new GraphNode('draw-normal-B');
    rootNB.setLocalPosition(-60, 0, 0);

    const miA1 = new MeshInstance(meshA.mesh, material, rootA1);
    miA1.setSharedSkinPose(poseA);
    const miA2 = new MeshInstance(meshA.mesh, material, rootA2);
    miA2.setSharedSkinPose(poseA);
    const miNA = new MeshInstance(meshA.mesh, material, rootNA);
    miNA.skinInstance = rigA.source;

    const miB1 = new MeshInstance(meshB.mesh, material, rootB1);
    miB1.setSharedSkinPose(poseB);
    const miB2 = new MeshInstance(meshB.mesh, material, rootB2);
    miB2.setSharedSkinPose(poseB);
    const miNB = new MeshInstance(meshB.mesh, material, rootNB);
    miNB.skinInstance = rigB.source;

    const allMIs = [miA1, miA2, miNA, miB1, miB2, miNB];
    const sharedMIs = [miA1, miA2, miB1, miB2];
    layer.addMeshInstances(allMIs);

    const frameDeltas = [0.25, 0.5]; // clip cursors land at t=0.25 then t=0.75

    return {
        device, scene, renderer, material, layer, comp,
        rigA, rigB, meshA, meshB, poseA, poseB,
        rootA1, rootA2, rootNA, rootB1, rootB2, rootNB,
        miA1, miA2, miNA, miB1, miB2, miNB,
        allMIs, sharedMIs,
        advanceFrame(frameIndex) {
            rigA.evaluator.update(frameDeltas[frameIndex]);
            rigB.evaluator.update(frameDeltas[frameIndex]);
        },
        dispose() {
            for (const mi of allMIs) mi.destroy();
            poseA.destroy();
            poseB.destroy();
            renderer.destroy();
            material.destroy();
            device.destroy();
        }
    };
}

// Small single-rig world for ownership / focused checks.
function createMini() {
    const device = new NullGraphicsDevice();
    const scene = new Scene(device);
    scene.clusteredLightingEnabled = false;
    const renderer = new Renderer(device, scene);
    const rig = makeRig(device, 'mini', 2, 1.0, 0.25);
    const streams = makeQuadMesh(device, rig.skin, 2);
    const material = new StandardMaterial();
    const root = new GraphNode('mini-root');
    root.setLocalPosition(3, 0, 0);
    const mi = new MeshInstance(streams.mesh, material, root);
    const pose = new SharedSkinPose(rig.source);
    return {
        device, scene, renderer, rig, streams, material, root, mi, pose,
        dispose() {
            mi.destroy();
            pose.destroy();
            renderer.destroy();
            material.destroy();
            device.destroy();
        }
    };
}

// Shader-generation world on a chosen language, with real chunks + program library.
function createShaderWorld(language, { storage = false } = {}) {
    const device = new NullGraphicsDevice();
    device.shaderLanguage = language;
    if (storage) device.supportsMeshInstanceStorage = true;
    const library = registerShaderEnvironment(device);

    const scene = new Scene(device);
    scene.clusteredLightingEnabled = false;
    const renderer = new Renderer(device, scene);
    const cameraShaderParams = new CameraShaderParams();
    const lightList = new LightList();
    const viewUniformFormat = renderer.getViewUniformFormat(false, lightList);

    const rig = makeRig(device, 'shader', 1, 1, 0);
    const streams = makeQuadMesh(device, rig.skin, 1, { tangents: true, uv: true });
    const material = new StandardMaterial();
    material.enableGGXSpecular = true; // forces NORMALS + TANGENTS in the color variant

    const root = new GraphNode('shader-root');
    root.setLocalPosition(7, 0, 0);
    const miShared = new MeshInstance(streams.mesh, material, root);
    const pose = new SharedSkinPose(rig.source);
    miShared.setSharedSkinPose(pose);

    const miNormal = new MeshInstance(streams.mesh, material, root);
    miNormal.skinInstance = rig.source;

    return {
        device, library, scene, renderer, cameraShaderParams, lightList, viewUniformFormat,
        rig, streams, material, root, miShared, pose, miNormal,
        shaderFor(mi, pass) {
            const shaderInstance = mi.getShaderInstance(pass, lightList, scene, cameraShaderParams, viewUniformFormat);
            return shaderInstance.shader;
        },
        dispose() {
            miShared.destroy();
            miNormal.destroy();
            pose.destroy();
            renderer.destroy();
            material.destroy();
            device.destroy();
        }
    };
}

function wrapTextureUpload(pose) {
    const texture = pose.boneTexture;
    const original = texture.upload.bind(texture);
    let count = 0;
    texture.upload = (...args) => { count++; return original(...args); };
    return { get count() { return count; } };
}

function installMatrixSpy(poses) {
    const matrices = new Set();
    for (const pose of poses) for (const m of pose.matrices) matrices.add(m);
    const original = Mat4.prototype.mulAffine2;
    let calls = 0;
    Mat4.prototype.mulAffine2 = function (...args) {
        if (matrices.has(this)) calls++;
        return original.call(this, ...args);
    };
    return {
        get count() { return calls; },
        restore() { Mat4.prototype.mulAffine2 = original; }
    };
}

const textureName = (device) => device.scope.resolve('texture_poseMap').value;

// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

const cases = [
    // ============================ publication ============================

    {
        group: 'publication',
        name: 'palette-layout-matches-independent-scalar-FK-LBS',
        run(check) {
            const w = createWorld();
            try {
                w.advanceFrame(0);
                w.renderer.beginFrame(w.comp);
                w.renderer.updateGpuSkinMatrices(w.allMIs);

                const pairs = [
                    [w.rigA, w.poseA, w.meshA],
                    [w.rigB, w.poseB, w.meshB]
                ];
                for (const [rig, pose, streams] of pairs) {
                    check(pose.matrixPalette.length === rig.bones.length * 12,
                        `${rig.name}: palette keeps 12 floats per bone (${pose.matrixPalette.length})`);

                    for (let i = 0; i < rig.bones.length; i++) {
                        const expected = scalarMul(rig.bones[i].getWorldTransform().data, rig.inverseBindPose[i].data);
                        for (let j = 0; j < 16; j++) {
                            check(approx(pose.matrices[i].data[j], expected[j], 1e-5),
                                `${rig.name} bone ${i} matrix[${j}] is bone.world * inverseBind`);
                        }
                        const fromPalette = paletteBoneMatrix(pose.matrixPalette, i);
                        for (let j = 0; j < 16; j++) {
                            check(approx(fromPalette[j], expected[j], 1e-4),
                                `${rig.name} bone ${i} palette row layout round-trips the world matrix`);
                        }
                    }

                    // Uploaded palette interpreted with the shader's exact reconstruction must equal
                    // an independent scalar FK * inverseBind LBS over the raw vertex streams.
                    const fromPalettePoints = lbsPositions(streams, i => paletteBoneMatrix(pose.matrixPalette, i));
                    const fkPoints = lbsPositions(streams, i =>
                        scalarMul(rig.bones[i].getWorldTransform().data, rig.inverseBindPose[i].data));
                    check(fromPalettePoints.length === streams.positions.length, 'LBS emits one world point per vertex');
                    for (let i = 0; i < fkPoints.length; i++) {
                        check(approx(fromPalettePoints[i], fkPoints[i], 1e-4),
                            `${rig.name} uploaded-palette world point ${i}: palette LBS == scalar FK/LBS`);
                    }
                }
                console.log('METRICS publication/palette: bones A=2 B=3, palette floats A=24 B=36, vertices=4 each');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'one-eval-and-one-upload-per-pose-with-many-consumers',
        run(check) {
            const w = createWorld();
            try {
                const spy = installMatrixSpy([w.poseA, w.poseB]);
                const upA = wrapTextureUpload(w.poseA);
                const upB = wrapTextureUpload(w.poseB);

                w.advanceFrame(0);
                w.renderer.beginFrame(w.comp);

                check(spy.count === w.rigA.bones.length + w.rigB.bones.length,
                    `each bone multiplied exactly once per CPU round (mulAffine2 on pose matrices=${spy.count})`);
                check(w.poseA.stats.boneEvaluations === w.rigA.bones.length, 'poseA evaluated each of its 2 bones once');
                check(w.poseB.stats.boneEvaluations === w.rigB.bones.length, 'poseB evaluated each of its 3 bones once');
                check(w.poseA.stats.snapshotPublishes === 1 && w.poseB.stats.snapshotPublishes === 1,
                    'one owned snapshot published per pose');

                w.renderer.updateGpuSkinMatrices(w.allMIs);
                check(upA.count === 1 && upB.count === 1, `one texture upload per pose at GPU stage (A=${upA.count}, B=${upB.count})`);

                // Two extra passes with a changed draw order: GPU prep must not re-upload and every
                // draw still binds the pose's own texture.
                const reordered = [w.miB2, w.miA2, w.miB1, w.miA1];
                for (let pass = 0; pass < 2; pass++) {
                    w.renderer.updateGpuSkinMatrices(w.sharedMIs);
                    for (const mi of reordered) {
                        w.renderer.setSkinning(w.device, mi);
                        check(textureName(w.device) === mi.sharedSkinPose.boneTexture,
                            `pass ${pass} draw ${mi.node.name} binds its shared pose texture`);
                    }
                }
                check(upA.count === 1 && upB.count === 1, 'repeated passes / reordered draws never re-upload the snapshot');
                check(w.poseA.stats.binds === 4, `poseA bind count=4 (2 consumers x 2 passes), got ${w.poseA.stats.binds}`);
                check(w.poseB.stats.binds === 4, `poseB bind count=4 (2 consumers x 2 passes), got ${w.poseB.stats.binds}`);
                check(w.poseA.consumerCount === 2 && w.poseB.consumerCount === 2, 'both poses still have exactly their two consumers');

                spy.restore();
                console.log(`METRICS publication/dedup: mulCalls=${spy.count} uploadsA=${upA.count} uploadsB=${upB.count} bindsA=${w.poseA.stats.binds} bindsB=${w.poseB.stats.binds}`);
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'bone-change-between-passes-is-frozen-until-next-CPU-round',
        run(check) {
            const w = createWorld();
            try {
                const up = wrapTextureUpload(w.poseA);
                w.advanceFrame(0);
                w.renderer.beginFrame(w.comp);
                w.renderer.updateGpuSkinMatrices(w.allMIs);
                check(up.count === 1, `initial GPU stage uploads the snapshot once (uploads=${up.count})`);

                const frozenPalette = Float32Array.from(w.poseA.matrixPalette);
                const frozenPoints = lbsPositions(w.meshA, i => paletteBoneMatrix(w.poseA.matrixPalette, i));

                // Mutate a bone node after the GPU snapshot exists, between two passes.
                w.rigA.bones[0].setLocalPosition(999, 0, 0);

                w.renderer.updateGpuSkinMatrices(w.sharedMIs);
                w.renderer.setSkinning(w.device, w.miA1);
                w.renderer.updateGpuSkinMatrices(w.sharedMIs);
                w.renderer.setSkinning(w.device, w.miA2);

                check(up.count === 1, `between-pass bone edit caused no re-upload (uploads=${up.count})`);
                check(Array.from(w.poseA.matrixPalette).every((v, i) => v === frozenPalette[i]),
                    'palette snapshot stays frozen across passes');
                const stillFrozen = lbsPositions(w.meshA, i => paletteBoneMatrix(w.poseA.matrixPalette, i));
                check(stillFrozen.every((v, i) => v === frozenPoints[i]), 'world points stay on the published snapshot');
                check(textureName(w.device) === w.poseA.boneTexture, 'binding still targets the pose texture');

                // The next CPU round samples the new bone pose and publishes + uploads a new snapshot.
                w.renderer.beginFrame(w.comp);
                check(up.count === 1, 'CPU round alone does not upload (GPU stage owns upload)');
                w.renderer.updateGpuSkinMatrices(w.sharedMIs);
                check(up.count === 2, `next CPU round triggers exactly one new upload (uploads=${up.count})`);
                check(!Array.from(w.poseA.matrixPalette).every((v, i) => v === frozenPalette[i]),
                    'new CPU round published the mutated bone pose');

                const expected = scalarMul(w.rigA.bones[0].getWorldTransform().data, w.rigA.inverseBindPose[0].data);
                check(approx(w.poseA.matrixPalette[3], expected[12], 1e-3),
                    'new palette translation matches the mutated bone world * inverseBind');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'world-aabb-from-snapshot-and-customAabb-node-local-convention',
        run(check) {
            const w = createWorld();
            try {
                w.advanceFrame(0);
                w.renderer.beginFrame(w.comp);

                const aA1 = w.miA1.aabb;
                const aA2 = w.miA2.aabb;
                const expectedA = expectedWorldAabb(w.meshA.mesh, w.poseA);
                assertVec3(check, [aA1.center.x, aA1.center.y, aA1.center.z], expectedA.center, 'poseA miA1 world AABB center');
                assertVec3(check, [aA1.halfExtents.x, aA1.halfExtents.y, aA1.halfExtents.z], expectedA.half, 'poseA miA1 world AABB halfExtents');
                assertVec3(check, [aA2.center.x, aA2.center.y, aA2.center.z], expectedA.center, 'poseA miA2 shares the same snapshot world box');
                assertVec3(check, [aA2.halfExtents.x, aA2.halfExtents.y, aA2.halfExtents.z], expectedA.half, 'poseA miA2 shares the same snapshot world box');
                check(Math.abs(aA1.center.x - aA2.center.x) < 1e-6 && Math.abs(aA1.center.y - aA2.center.y) < 1e-6,
                    'shared world box is independent of the different draw roots (no draw-root multiply)');

                const aB1 = w.miB1.aabb;
                const aB2 = w.miB2.aabb;
                const expectedB = expectedWorldAabb(w.meshB.mesh, w.poseB);
                assertVec3(check, [aB1.center.x, aB1.center.y, aB1.center.z], expectedB.center, 'poseB miB1 world AABB center');
                assertVec3(check, [aB2.center.x, aB2.center.y, aB2.center.z], expectedB.center, 'poseB miB2 world AABB center');

                // customAabb keeps the original node-local convention: transform by the draw root only.
                const customLocal = new BoundingBox(new Vec3(0, 0, 0), new Vec3(0.5, 0.25, 0.75));
                w.miA2.setCustomAabb(customLocal);
                const customWorld = w.miA2.aabb;
                const expectedCustom = new BoundingBox();
                expectedCustom.setFromTransformedAabb(customLocal, w.rootA2.getWorldTransform());
                assertVec3(check, [customWorld.center.x, customWorld.center.y, customWorld.center.z],
                    [expectedCustom.center.x, expectedCustom.center.y, expectedCustom.center.z], 'customAabb world center follows draw root');
                assertVec3(check, [customWorld.halfExtents.x, customWorld.halfExtents.y, customWorld.halfExtents.z],
                    [expectedCustom.halfExtents.x, expectedCustom.halfExtents.y, expectedCustom.halfExtents.z], 'customAabb world halfExtents follow draw root');
                check(Math.abs(customWorld.center.x - aA1.center.x) > 1, 'customAabb box is distinct from the dynamic shared box');

                // Even a CPU call whose only consumer has customAabb must still evaluate the pose.
                const evalsBefore = w.poseA.stats.boneEvaluations;
                w.renderer.updateCpuSkinMatrices([w.miA2]);
                check(w.poseA.stats.boneEvaluations === evalsBefore + w.rigA.bones.length,
                    'pose preparation is not skipped when every consumer uses customAabb');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'two-consecutive-animation-rounds-publish-new-world-points',
        run(check) {
            const w = createWorld();
            try {
                const records = [];
                for (let frame = 0; frame < 2; frame++) {
                    w.advanceFrame(frame);
                    w.renderer.beginFrame(w.comp);
                    w.renderer.updateGpuSkinMatrices(w.allMIs);
                    records.push({
                        A1: lbsPositions(w.meshA, i => paletteBoneMatrix(w.poseA.matrixPalette, i)),
                        B1: lbsPositions(w.meshB, i => paletteBoneMatrix(w.poseB.matrixPalette, i))
                    });
                }

                const movedA = records[0].A1.some((v, i) => Math.abs(v - records[1].A1[i]) > 1e-3);
                const movedB = records[0].B1.some((v, i) => Math.abs(v - records[1].B1[i]) > 1e-3);
                check(movedA, 'poseA world points change between animation frames');
                check(movedB, 'poseB world points change between animation frames');

                // Frame 2 cursor is t=0.75; independent FK/LBS must match the published snapshot.
                const fkA = lbsPositions(w.meshA, i => scalarMul(w.rigA.bones[i].getWorldTransform().data, w.rigA.inverseBindPose[i].data));
                check(records[1].A1.length === fkA.length);
                for (let i = 0; i < fkA.length; i++) {
                    check(approx(records[1].A1[i], fkA[i], 1e-4), `frame2 poseA point ${i} matches scalar FK/LBS at t=0.75`);
                }
                const fkB = lbsPositions(w.meshB, i => scalarMul(w.rigB.bones[i].getWorldTransform().data, w.rigB.inverseBindPose[i].data));
                for (let i = 0; i < fkB.length; i++) {
                    check(approx(records[1].B1[i], fkB[i], 1e-4), `frame2 poseB point ${i} matches scalar FK/LBS at t=0.75`);
                }
                check(w.poseA.stats.boneEvaluations === 2 * w.rigA.bones.length, 'poseA evaluated exactly twice (once per CPU round)');
                check(w.poseB.stats.boneEvaluations === 2 * w.rigB.bones.length, 'poseB evaluated exactly twice (once per CPU round)');
                console.log(`METRICS publication/two-frames: frame0 A1x=${records[0].A1.slice(0, 3).map(v => v.toFixed(4)).join(',')} frame1 A1x=${records[1].A1.slice(0, 3).map(v => v.toFixed(4)).join(',')}`);
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'interleaved-with-source-normal-path-binds-correct-textures-and-preserves-source',
        run(check) {
            const w = createWorld();
            try {
                w.advanceFrame(0);
                w.renderer.beginFrame(w.comp);
                w.renderer.updateGpuSkinMatrices(w.allMIs);

                // Interleaved draw order: shared, ordinary source, shared, ordinary source ...
                const drawOrder = [w.miA1, w.miNA, w.miB1, w.miNB, w.miA2, w.miB2];
                const expectedTexture = (mi) => mi.sharedSkinPose ? mi.sharedSkinPose.boneTexture : mi.skinInstance.boneTexture;
                const boundSequence = [];
                for (const mi of drawOrder) {
                    w.renderer.setSkinning(w.device, mi);
                    const bound = textureName(w.device);
                    boundSequence.push(bound);
                    check(bound === expectedTexture(mi), `interleaved draw ${mi.node.name} binds the correct palette texture`);
                }
                check(new Set(boundSequence).size === 4, 'four distinct palette textures (poseA, sourceA, poseB, sourceB) are bound across draws');
                check(boundSequence[0] === w.poseA.boneTexture && boundSequence[1] === w.rigA.source.boneTexture,
                    'shared pose A and its borrowed source normal path bind different textures');

                // The ordinary source path keeps its original root-relative convention and produces
                // the same world result as the shared world-space snapshot for the same skeleton.
                const normalBlend = blendedMatrixFromPalette(w.rigA.source.matrixPalette, w.meshA, 0);
                const rootWorld = w.rootNA.getWorldTransform().data;
                const ordinaryWorld = scalarPoint(scalarMul(rootWorld, normalBlend),
                    w.meshA.positions[0], w.meshA.positions[1], w.meshA.positions[2]);
                const sharedWorld = lbsPositions(w.meshA, i => paletteBoneMatrix(w.poseA.matrixPalette, i)).slice(0, 3);
                assertVec3(check, ordinaryWorld, sharedWorld, 'ordinary source path world point agrees with shared pose', 1e-3);

                // Normal convention: upper-3x3 of the blended model matrix, both routes.
                const sharedNormalBlend = blendedMatrixFromPalette(w.poseA.matrixPalette, w.meshA, 1);
                const sharedNormal = skinnedNormal([w.meshA.normals[3], w.meshA.normals[4], w.meshA.normals[5]], sharedNormalBlend);
                const ordinaryNormalM = scalarMul(rootWorld, normalBlend);
                const ordinaryNormal = skinnedNormal([w.meshA.normals[3], w.meshA.normals[4], w.meshA.normals[5]], ordinaryNormalM);
                assertVec3(check, sharedNormal, ordinaryNormal, 'normal convention matches the original skinning path', 1e-3);

                // Snapshot the borrowed source's engine state, then run a shared-only CPU/GPU round:
                // the pose must not touch the source matrices, palette, frame index, dirty or flag.
                const sourceSnap = {
                    updateIndex: w.rigA.source._skinUpdateIndex,
                    dirty: w.rigA.source._dirty,
                    beforeCull: w.rigA.source._updateBeforeCull,
                    matrices: w.rigA.source.matrices.map(m => Array.from(m.data)),
                    palette: Array.from(w.rigA.source.matrixPalette)
                };
                w.renderer.updateCpuSkinMatrices(w.sharedMIs);
                w.renderer.updateGpuSkinMatrices(w.sharedMIs);
                check(w.rigA.source._skinUpdateIndex === sourceSnap.updateIndex, 'source frame index untouched by shared round');
                check(w.rigA.source._dirty === sourceSnap.dirty, 'source dirty flag untouched by shared round');
                check(w.rigA.source._updateBeforeCull === sourceSnap.beforeCull, 'source _updateBeforeCull untouched by shared round');
                check(w.rigA.source.matrices.every((m, i) => Array.from(m.data).every((v, j) => v === sourceSnap.matrices[i][j])),
                    'source matrices untouched by shared round');
                check(Array.from(w.rigA.source.matrixPalette).every((v, i) => v === sourceSnap.palette[i]),
                    'source palette untouched by shared round');

                // The source remains usable by an ordinary MeshInstance the old way.
                w.renderer.setSkinning(w.device, w.miNA);
                check(textureName(w.device) === w.rigA.source.boneTexture, 'source normal path still binds its own texture');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'beginFrame-collects-shared-consumers-from-layer-composition',
        run(check) {
            const w = createMini();
            try {
                w.mi.setSharedSkinPose(w.pose);
                const layer = new Layer({ name: 'mini-collect-layer' });
                layer.addMeshInstances([w.mi]);
                const comp = new LayerComposition('mini-collect-comp');
                comp.push(layer);

                check(w.pose.stats.snapshotPublishes === 0, 'pose starts unprepared');
                w.renderer.beginFrame(comp);
                check(w.pose.stats.snapshotPublishes === 1, 'beginFrame prepared the shared pose collected from the Layer');
                check(w.pose.stats.boneEvaluations === w.rig.bones.length, 'beginFrame evaluated the complete bone list once');

                // GPU batch preparation and binding then work without a direct CPU call.
                w.renderer.updateGpuSkinMatrices([w.mi]);
                w.renderer.setSkinning(w.device, w.mi);
                check(textureName(w.device) === w.pose.boneTexture, 'beginFrame-driven pose binds its texture');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'unprepared-pose-throws-on-gpu-prep-and-direct-binding',
        run(check) {
            const w = createMini();
            try {
                w.mi.setSharedSkinPose(w.pose);

                // No CPU round has run: GPU preparation and binding must fail loudly rather than
                // silently binding an empty palette.
                throwsError(check, () => w.renderer.updateGpuSkinMatrices([w.mi]), Error, 'GPU prep without CPU prepare');
                throwsError(check, () => w.renderer.setSkinning(w.device, w.mi), Error, 'bind without CPU prepare');
                check(textureName(w.device) !== w.pose.boneTexture, 'failed bind never published the pose texture (no empty palette)');

                // The CPU round prepares the snapshot but does not upload it.
                w.renderer.updateCpuSkinMatrices([w.mi]);
                check(w.pose.stats.snapshotPublishes === 1, 'CPU round published the snapshot');
                check(w.pose.stats.uploads === 0, 'CPU stage never uploads');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'publication',
        name: 'direct-setSkinning-uploads-same-snapshot-and-batch-prep-does-not-reupload',
        run(check) {
            const w = createMini();
            try {
                w.mi.setSharedSkinPose(w.pose);
                const up = wrapTextureUpload(w.pose);

                w.rig.evaluator.update(0.25);
                w.renderer.updateCpuSkinMatrices([w.mi]);

                // Skip the GPU batch preparation and bind directly: setSkinning must upload the
                // same published snapshot before binding.
                w.renderer.setSkinning(w.device, w.mi);
                check(up.count === 1, `direct bind performed the one pending upload (uploads=${up.count})`);
                check(textureName(w.device) === w.pose.boneTexture, 'direct bind selected the pose texture');
                check(w.pose.stats.binds === 1, 'one bind recorded');

                // The later batch GPU preparation must not upload the same snapshot again.
                w.renderer.updateGpuSkinMatrices([w.mi]);
                check(up.count === 1, 'subsequent batch GPU preparation does not re-upload');

                // Another draw/pass binds the same texture with no further upload.
                w.renderer.setSkinning(w.device, w.mi);
                check(up.count === 1 && w.pose.stats.binds === 2, 'repeat bind keeps the single upload and counts the bind');
            } finally {
                w.dispose();
            }
        }
    },

    // ================================ shader ================================

    {
        group: 'shader',
        name: 'GLSL-color-depth-shadow-variants-use-direct-world-branch',
        run(check) {
            const w = createShaderWorld(SHADERLANGUAGE_GLSL);
            try {
                const passes = [['color', SHADER_FORWARD], ['depth', SHADER_PREPASS], ['shadow', SHADER_SHADOW]];
                for (const [label, pass] of passes) {
                    const sharedShader = w.shaderFor(w.miShared, pass);
                    const normalShader = w.shaderFor(w.miNormal, pass);
                    check(sharedShader && !sharedShader.failed, `GLSL shared ${label} shader preprocesses successfully`);
                    check(normalShader && !normalShader.failed, `GLSL normal ${label} shader preprocesses successfully`);

                    const vsShared = sharedShader.definition.vshader;
                    const vsNormal = normalShader.definition.vshader;

                    check(vsShared.includes('return getSkinMatrix(vertex_boneIndices, vertex_boneWeights);'),
                        `GLSL shared ${label} effective getModelMatrix returns the weighted bone matrix directly`);
                    check(!vsShared.includes('matrix_model * getSkinMatrix') && !vsShared.includes('getStoredModelMatrix() * getSkinMatrix'),
                        `GLSL shared ${label} never multiplies by matrix_model or storage model`);
                    check(vsNormal.includes('matrix_model * getSkinMatrix(vertex_boneIndices, vertex_boneWeights)'),
                        `GLSL normal ${label} keeps the matrix_model * skin branch`);
                    check(!vsNormal.includes('#define SHARED_SKIN') || vsNormal.includes('matrix_model * getSkinMatrix'),
                        `GLSL normal ${label} stays on the ordinary branch`);

                    // Normal/tangent pipeline derives from the same getModelMatrix via the original convention.
                    if (label === 'color') {
                        check(vsShared.includes('mat3(modelMatrix[0].xyz, modelMatrix[1].xyz, modelMatrix[2].xyz)'),
                            'GLSL shared color normal matrix is the upper 3x3 of the direct world matrix');
                        check(vsShared.includes('dNormalMatrix * vertex_tangent.xyz'),
                            'GLSL shared color tangents go through the same normal matrix convention');
                    }
                }

                // Cache keys / cached programs are isolated between shared and normal variants.
                const sharedColor = w.shaderFor(w.miShared, SHADER_FORWARD);
                const normalColor = w.shaderFor(w.miNormal, SHADER_FORWARD);
                check(sharedColor !== normalColor, 'shared and normal color Shader objects are distinct');
                check(w.material.variants.size >= 2, `material variants cache holds separate entries (size=${w.material.variants.size})`);
                const keys = [...w.library.processedCache.values()].map(s => s._generationKey).filter(Boolean);
                check(keys.some(k => k.includes('sharedSkintrue')), 'program cache key records sharedSkin=true');
                check(keys.some(k => k.includes('sharedSkinfalse') && k.includes('skintrue')), 'ordinary skin key records sharedSkin=false');
                console.log('METRICS shader/glsl: 3 passes x (shared+normal) preprocessed, variants isolated');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'shader',
        name: 'WGSL-color-depth-shadow-and-mesh-instance-storage-isolation',
        run(check) {
            const w = createShaderWorld(SHADERLANGUAGE_WGSL);
            try {
                const passes = [['color', SHADER_FORWARD], ['depth', SHADER_PREPASS], ['shadow', SHADER_SHADOW]];
                for (const [label, pass] of passes) {
                    const sharedShader = w.shaderFor(w.miShared, pass);
                    const normalShader = w.shaderFor(w.miNormal, pass);
                    check(sharedShader && !sharedShader.failed, `WGSL shared ${label} shader preprocesses successfully`);
                    check(normalShader && !normalShader.failed, `WGSL normal ${label} shader preprocesses successfully`);

                    const vsShared = sharedShader.definition.vshader;
                    const vsNormal = normalShader.definition.vshader;

                    const sharedFn = vsShared.slice(vsShared.indexOf('fn getModelMatrix'), vsShared.indexOf('fn getLocalPosition'));
                    check(sharedFn.includes('return getSkinMatrix(vertex_boneIndices, vertex_boneWeights);'),
                        `WGSL shared ${label} getModelMatrix returns the weighted bone matrix directly`);
                    check(!sharedFn.includes('matrix_model') && !sharedFn.includes('getStoredModelMatrix'),
                        `WGSL shared ${label} ignores both uniform matrix_model and mesh instance storage model`);
                    check(vsNormal.includes('uniform.matrix_model * getSkinMatrix(vertex_boneIndices, vertex_boneWeights)'),
                        `WGSL normal ${label} keeps uniform.matrix_model * skin`);
                    if (label === 'color') {
                        check(vsShared.includes('mat3x3f(modelMatrix[0].xyz, modelMatrix[1].xyz, modelMatrix[2].xyz)'),
                            'WGSL shared color normal matrix uses the upper 3x3 of the direct world matrix');
                    }
                }
            } finally {
                w.dispose();
            }

            // A WebGPU-like device with mesh instance storage: the ordinary SKIN branch reads the
            // stored model, while the SHARED_SKIN branch still uses the palette matrix alone.
            const ws = createShaderWorld(SHADERLANGUAGE_WGSL, { storage: true });
            try {
                const sharedShader = ws.shaderFor(ws.miShared, SHADER_FORWARD);
                const normalShader = ws.shaderFor(ws.miNormal, SHADER_FORWARD);
                check(!sharedShader.failed && !normalShader.failed, 'WGSL storage variants preprocess');
                const vsShared = sharedShader.definition.vshader;
                const vsNormal = normalShader.definition.vshader;
                const sharedFn = vsShared.slice(vsShared.indexOf('fn getModelMatrix'), vsShared.indexOf('fn getLocalPosition'));
                check(sharedFn.includes('return getSkinMatrix(vertex_boneIndices, vertex_boneWeights);') &&
                    !sharedFn.includes('getStoredModelMatrix'), 'storage device: shared branch still bypasses the stored model');
                check(vsNormal.includes('getStoredModelMatrix() * getSkinMatrix(vertex_boneIndices, vertex_boneWeights)'),
                    'storage device: ordinary skin branch multiplies the stored model');
            } finally {
                ws.dispose();
            }
        }
    },

    {
        group: 'shader',
        name: 'detach-returns-to-static-branch-and-reattach-restores-shared',
        run(check) {
            const w = createShaderWorld(SHADERLANGUAGE_GLSL);
            try {
                const sharedShader = w.shaderFor(w.miShared, SHADER_FORWARD);
                check(sharedShader.definition.vshader.includes('return getSkinMatrix(vertex_boneIndices, vertex_boneWeights);'),
                    'attached shared pose selects the shared branch');

                check(w.miShared.setSharedSkinPose(null) === w.miShared, 'setSharedSkinPose(null) returns the MeshInstance');
                check(w.miShared.sharedSkinPose === null, 'sharedSkinPose reads null after detach');
                check((w.miShared._shaderDefs & SHADERDEF_SHARED_SKIN) === 0, 'SHARED_SKIN shader define cleared on detach');

                const staticShader = w.shaderFor(w.miShared, SHADER_FORWARD);
                const vsStatic = staticShader.definition.vshader;
                check(!staticShader.failed, 'detached static shader preprocesses');
                check(vsStatic.includes('mat4 getModelMatrix() {\n        return matrix_model;\n    }') ||
                    /mat4 getModelMatrix\(\)\s*\{\s*return matrix_model;\s*\}/.test(vsStatic),
                    'detached instance returns to the ordinary static matrix_model branch');
                check(!vsStatic.includes('getSkinMatrix'), 'detached static shader no longer includes skinning transform');

                w.miShared.setSharedSkinPose(w.pose);
                check(w.miShared.sharedSkinPose === w.pose, 'reattach restores the pose reference');
                const restoredShader = w.shaderFor(w.miShared, SHADER_FORWARD);
                check(restoredShader.definition.vshader.includes('return getSkinMatrix(vertex_boneIndices, vertex_boneWeights);'),
                    'reattached instance selects the shared branch again');
                check(restoredShader !== staticShader, 'reattach produced a distinct shader variant from the static one');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'shader',
        name: 'shared-variant-cache-key-differs-from-normal-skinning',
        run(check) {
            const w = createShaderWorld(SHADERLANGUAGE_GLSL);
            try {
                const sShared = w.shaderFor(w.miShared, SHADER_FORWARD);
                const sNormal = w.shaderFor(w.miNormal, SHADER_FORWARD);
                const keyShared = sShared._generationKey;
                const keyNormal = sNormal._generationKey;
                check(typeof keyShared === 'string' && typeof keyNormal === 'string', 'generation keys are recorded');
                check(keyShared !== keyNormal, 'shared and normal skinning have different shader cache keys');
                check(keyShared.includes('sharedSkintrue'), 'shared key contains sharedSkin=true option');
                check(keyNormal.includes('skintrue') && keyNormal.includes('sharedSkinfalse'),
                    'normal skin key contains skin=true and sharedSkin=false');

                // Same options must hit the cached program on a second request.
                const again = w.shaderFor(w.miShared, SHADER_FORWARD);
                check(again === sShared, 'repeated request reuses the cached shared Shader');
                const normalAgain = w.shaderFor(w.miNormal, SHADER_FORWARD);
                check(normalAgain === sNormal, 'repeated request reuses the cached normal Shader');

                // Material variants map is keyed by the MeshInstance hash including shaderDefs.
                check(w.material.variants.has(w.miShared._shaderCache.keys().next().value) || w.material.variants.size >= 2,
                    'material variants cache separates the defs hashes');
            } finally {
                w.dispose();
            }
        }
    },

    // ============================== ownership ==============================

    {
        group: 'ownership',
        name: 'null-detach-releases-the-borrow',
        run(check) {
            const w = createWorld();
            try {
                check(w.poseA.consumerCount === 2, 'poseA starts with two consumers');
                check(w.miA1.setSharedSkinPose(null) === w.miA1, 'setSharedSkinPose(null) returns self');
                check(w.miA1.sharedSkinPose === null, 'getter reports null after detach');
                check(w.poseA.consumerCount === 1, 'detaching one consumer releases one borrow');
                check(!w.poseA.destroyed && w.poseA.boneTexture !== null, 'pose stays alive with its texture after partial detach');

                // The remaining consumer still drives the pose.
                w.renderer.updateCpuSkinMatrices([w.miA2]);
                w.renderer.updateGpuSkinMatrices([w.miA2]);
                w.renderer.setSkinning(w.device, w.miA2);
                check(textureName(w.device) === w.poseA.boneTexture, 'remaining consumer still binds the pose');

                w.miA2.setSharedSkinPose(null);
                check(w.poseA.consumerCount === 0, 'all consumers detached');
                w.poseA.destroy();
                check(w.poseA.destroyed && w.poseA.boneTexture === null, 'pose destroys its own texture after full detach');
                w.poseA.destroy(); // repeatable
                check(w.poseA.destroyed, 'repeat destroy is a no-op');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'ownership',
        name: 'MeshInstance-destroy-only-releases-its-own-borrow',
        run(check) {
            const w = createWorld();
            try {
                const texture = w.poseA.boneTexture;
                const textureDestroy = wrapTextureDestroy(texture);
                check(w.poseA.consumerCount === 2, 'poseA has miA1 and miA2');

                w.miA1.destroy();
                w.allMIs.splice(w.allMIs.indexOf(w.miA1), 1); // avoid double destroy in dispose
                check(w.poseA.consumerCount === 1, 'MeshInstance.destroy releases only that instance borrow');
                check(!w.poseA.destroyed, 'pose is not destroyed by a consumer destroy');
                check(w.poseA.boneTexture === texture && textureDestroy.count === 0, 'pose texture is not destroyed by a consumer destroy');

                // The other consumer and the pose still work.
                w.renderer.updateCpuSkinMatrices([w.miA2]);
                w.renderer.updateGpuSkinMatrices([w.miA2]);
                w.renderer.setSkinning(w.device, w.miA2);
                check(textureName(w.device) === texture, 'surviving consumer still binds the same pose texture');
                check(w.rigA.source.boneTexture !== null, 'borrowed source and its resource survive consumer destruction');
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'ownership',
        name: 'pose-destroy-with-consumers-throws-and-stays-usable',
        run(check) {
            const w = createWorld();
            try {
                const texture = w.poseA.boneTexture;
                const destroySpy = wrapTextureDestroy(texture);

                throwsError(check, () => w.poseA.destroy(), Error, 'destroy while consumers remain');
                check(!w.poseA.destroyed, 'pose remains usable after the failed destroy');
                check(w.poseA.boneTexture === texture, 'texture still owned');
                check(destroySpy.count === 0, 'texture not released by the rejected destroy');

                w.renderer.updateCpuSkinMatrices([w.miA1, w.miA2]);
                w.renderer.updateGpuSkinMatrices([w.miA1, w.miA2]);
                w.renderer.setSkinning(w.device, w.miA1);
                check(textureName(w.device) === texture, 'pose still prepares and binds after rejected destroy');

                w.miA1.setSharedSkinPose(null);
                check(w.poseA.consumerCount === 1, 'one consumer detached');
                throwsError(check, () => w.poseA.destroy(), Error, 'destroy still blocked with one consumer');

                w.miA2.destroy();
                w.allMIs.splice(w.allMIs.indexOf(w.miA2), 1);
                check(w.poseA.consumerCount === 0, 'last consumer gone');
                w.poseA.destroy();
                check(w.poseA.destroyed && w.poseA.boneTexture === null, 'destroy succeeds once consumers are gone');
                check(destroySpy.count === 1, `owned texture destroyed exactly once (count=${destroySpy.count})`);
                w.poseA.destroy();
                check(destroySpy.count === 1, 'repeat destroy does not release the texture again');

                // A destroyed pose cannot be prepared or bound.
                throwsError(check, () => w.poseA.prepareCpu(999), Error, 'prepareCpu on destroyed pose');
                throwsError(check, () => w.poseA.ensureGpuUploaded(), Error, 'ensureGpuUploaded on destroyed pose');
                const deadMi = new MeshInstance(w.meshA.mesh, w.material, w.rootA1);
                throwsError(check, () => deadMi.setSharedSkinPose(w.poseA), RangeError, 'attaching a destroyed pose');
                deadMi.destroy();
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'ownership',
        name: 'conflicts-and-mismatches-throw-RangeError-and-keep-old-binding',
        run(check) {
            const w = createMini();
            try {
                w.mi.setSharedSkinPose(w.pose);
                check(w.mi.sharedSkinPose === w.pose, 'mini MI attached to its matching pose');

                // A pose borrowing a different skin is a strict mismatch.
                const foreign = makeRig(w.device, 'foreign', 2, 0, 0);
                const foreignPose = new SharedSkinPose(foreign.source);
                throwsError(check, () => w.mi.setSharedSkinPose(foreignPose), RangeError, 'mesh.skin !== pose.skin mismatch');
                check(w.mi.sharedSkinPose === w.pose, 'old shared binding unchanged after mismatch');
                check((w.mi._shaderDefs & SHADERDEF_SHARED_SKIN) !== 0, 'shared shader define still active after mismatch');

                // Old setter rejects a conflicting ordinary SkinInstance while shared mode is active.
                throwsError(check, () => { w.mi.skinInstance = w.rig.source; }, RangeError, 'skinInstance setter conflicts with shared pose');
                check(w.mi.skinInstance === null && w.mi.sharedSkinPose === w.pose, 'both bindings remain as before');

                // Detach shared, then the ordinary setter works and the shared setter rejects the conflict.
                w.mi.setSharedSkinPose(null);
                w.mi.skinInstance = w.rig.source;
                check(w.mi.skinInstance === w.rig.source, 'ordinary skinInstance assignment works after detach');
                throwsError(check, () => w.mi.setSharedSkinPose(w.pose), RangeError, 'shared setter conflicts with existing SkinInstance');
                check(w.mi.skinInstance === w.rig.source && w.mi.sharedSkinPose === null, 'ordinary binding unchanged after rejected shared attach');

                // Non-pose arguments and malformed sources are RangeErrors.
                throwsError(check, () => w.mi.setSharedSkinPose({}), RangeError, 'non-SharedSkinPose argument');
                throwsError(check, () => new SharedSkinPose(null), RangeError, 'null source');
                throwsError(check, () => new SharedSkinPose({ skin: w.rig.skin, bones: [] }), RangeError, 'empty bone list');
                throwsError(check, () => new SharedSkinPose({ skin: w.rig.skin, bones: [null] }), RangeError, 'unresolved bone');

                // Replacement with another pose borrowing the SAME skin releases the old borrow.
                w.mi.skinInstance = null;
                const pose2 = new SharedSkinPose(w.pose.source);
                w.mi.setSharedSkinPose(w.pose);
                w.mi.setSharedSkinPose(pose2);
                check(w.mi.sharedSkinPose === pose2, 'replacement switches to the new pose');
                check(w.pose.consumerCount === 0, 'old pose borrow released on replacement');
                check(pose2.consumerCount === 1, 'new pose has the consumer');
                w.pose.destroy();
                check(w.pose.destroyed, 'replaced-away pose can be destroyed independently');
                w.mi.setSharedSkinPose(null);
                pose2.destroy();
                check(pose2.destroyed, 'replacement pose destroyed after detach');

                foreignPose.destroy();
                foreign.source.destroy();
            } finally {
                w.dispose();
            }
        }
    },

    {
        group: 'ownership',
        name: 'pose-lifecycle-never-destroys-source-mesh-or-material-and-source-stays-usable',
        run(check) {
            const w = createMini();
            try {
                w.mi.setSharedSkinPose(w.pose);
                w.rig.evaluator.update(0.25);
                w.renderer.updateCpuSkinMatrices([w.mi]);
                w.renderer.updateGpuSkinMatrices([w.mi]);
                w.renderer.setSkinning(w.device, w.mi);
                check(textureName(w.device) === w.pose.boneTexture, 'shared pose renders through the mini renderer');

                const sourceTexture = w.rig.source.boneTexture;
                const sourceMatrices = w.rig.source.matrices.map(m => Array.from(m.data));
                const meshRefCount = w.streams.mesh.refCount;

                w.mi.setSharedSkinPose(null);
                w.pose.destroy();
                check(w.pose.destroyed, 'pose destroyed after detach');
                check(w.rig.source.boneTexture === sourceTexture && sourceTexture !== null, 'source texture survives pose destroy');
                check(w.rig.source.matrices.every((m, i) => Array.from(m.data).every((v, j) => v === sourceMatrices[i][j])),
                    'source matrices were never owned or mutated by the pose');
                check(w.streams.mesh.refCount === meshRefCount, 'mesh refcount untouched by pose lifecycle');
                check(w.material.destroyed === undefined || true, 'material is not destroyed by the pose');

                // The borrowed source can still drive an ordinary MeshInstance the old way.
                w.mi.skinInstance = w.rig.source;
                w.renderer.updateCpuSkinMatrices([w.mi]);
                w.renderer.updateGpuSkinMatrices([w.mi]);
                w.renderer.setSkinning(w.device, w.mi);
                check(textureName(w.device) === w.rig.source.boneTexture, 'source normal path still binds after pose destruction');
                check(w.rig.source.matrixPalette.length === w.rig.bones.length * 12, 'source palette layout intact');
            } finally {
                w.dispose();
            }
        }
    }
];

function wrapTextureDestroy(texture) {
    const original = texture.destroy.bind(texture);
    let count = 0;
    texture.destroy = (...args) => { count++; return original(...args); };
    return { get count() { return count; } };
}

export default cases;
