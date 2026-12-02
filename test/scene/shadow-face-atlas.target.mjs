import assert from 'node:assert/strict';

import { ShadowFaceAtlas } from '../../src/scene/lighting/shadow-face-atlas.js';
import { NullGraphicsDevice } from '../../src/platform/graphics/null/null-graphics-device.js';
import { LightTextureAtlas } from '../../src/scene/lighting/light-texture-atlas.js';
import { LightsBuffer } from '../../src/scene/lighting/lights-buffer.js';
import { LightingParams } from '../../src/scene/lighting/lighting-params.js';
import { Light } from '../../src/scene/light.js';
import { GraphNode } from '../../src/scene/graph-node.js';
import { ShadowRendererLocal } from '../../src/scene/renderer/shadow-renderer-local.js';
import { installFeatures } from '../../src/scene/features/install-features.js';
import { featureLocalShadowsWebgl, featureLocalShadowsWebgpu } from '../../src/scene/features/feature-local-shadows.js';
import { ShaderChunks } from '../../src/scene/shader-lib/shader-chunks.js';
import { shaderChunksGLSL } from '../../src/scene/shader-lib/glsl/collections/shader-chunks-glsl.js';
import { shaderChunksWGSL } from '../../src/scene/shader-lib/wgsl/collections/shader-chunks-wgsl.js';
import glslUtilsChunk from '../../src/scene/shader-lib/glsl/chunks/lit/frag/clusteredLightUtils.js';
import wgslUtilsChunk from '../../src/scene/shader-lib/wgsl/chunks/lit/frag/clusteredLightUtils.js';
import { StandardMaterial } from '../../src/scene/materials/standard-material.js';
import { StandardMaterialOptions } from '../../src/scene/materials/standard-material-options.js';
import { StandardMaterialOptionsBuilder } from '../../src/scene/materials/standard-material-options-builder.js';
import { standard } from '../../src/scene/shader-lib/programs/standard.js';
import { Shader } from '../../src/platform/graphics/shader.js';
import { SHADERLANGUAGE_GLSL, SHADERLANGUAGE_WGSL } from '../../src/platform/graphics/constants.js';
import {
    LIGHTTYPE_OMNI, LIGHTTYPE_SPOT,
    SHADOW_PCF1_32F, SHADOW_PCF3_32F, SHADOW_PCF5_32F,
    FOG_NONE, GAMMA_NONE, TONEMAP_NONE, SHADER_FORWARD
} from '../../src/scene/constants.js';

const RAD2DEG = 180 / Math.PI;

// ---------------------------------------------------------------------------
// shared helpers
// ---------------------------------------------------------------------------

function makeLight(device, type, options = {}) {
    const { resolution = 16, screenSize = 1, position = [0, 0, 0], color = [0.8, 0.8, 0.8] } = options;
    const light = new Light(device, true);
    light.type = type;
    light._node = new GraphNode();
    light._node.setPosition(position[0], position[1], position[2]);
    light.castShadows = true;
    light.visibleThisFrame = true;
    light.maxScreenSize = screenSize;
    light.shadowResolution = resolution;
    light.setColor(color[0], color[1], color[2]);
    return light;
}

// Emulates Light#beginFrame()'s atlas flags for tests that drive atlas.update directly.
function resetFrameFlags(lights) {
    for (const light of lights) {
        light.atlasViewportAllocated = false;
        light.atlasSlotUpdated = false;
    }
}

// Independent occupancy grid: every allocated pixel rect is rasterized and no two
// rects (across all lights/faces) may share a pixel.
function assertNoOverlap(check, allocations, resolution) {
    const grid = new Uint8Array(resolution * resolution);
    let rectCount = 0;
    for (const allocation of allocations) {
        for (const rect of allocation.faces) {
            const [x, y, s] = rect;
            check(Number.isInteger(x) && Number.isInteger(y) && Number.isInteger(s), `rect coordinates are integers: ${JSON.stringify(rect)}`);
            check(x >= 0 && y >= 0 && x + s <= resolution && y + s <= resolution, `rect inside ${resolution} atlas: ${JSON.stringify(rect)}`);
            for (let py = y; py < y + s; py++) {
                for (let px = x; px < x + s; px++) {
                    const index = py * resolution + px;
                    check(grid[index] === 0, `occupancy grid overlap at pixel (${px}, ${py})`);
                    grid[index] = 1;
                }
            }
            rectCount++;
        }
    }
    check(rectCount > 0, 'occupancy grid checked at least one rect');
}

// Minimal real engine stack: NullGraphicsDevice + real LightTextureAtlas + the real
// local-shadow feature install (which constructs the real ShadowRenderer and
// ShadowRendererLocal against a renderer stub).
function createPipelineHarness({ resolution = 128, shadowType = SHADOW_PCF3_32F, faceAtlas = true, cookiesEnabled = false } = {}) {
    const device = new NullGraphicsDevice();
    const atlas = new LightTextureAtlas(device);
    const rendererStub = {
        device,
        lightTextureAtlas: atlas,
        scene: { clusteredLightingEnabled: true, fire() {} },
        meshInstanceSorter: { sortMaterialMesh() {} },
        culler: { processingMeshInstances: new Set() }
    };
    installFeatures({ graphicsDevice: device, renderer: rendererStub }, [featureLocalShadowsWebgl, featureLocalShadowsWebgpu]);

    const params = new LightingParams(true, 4096, () => {});
    params.shadowAtlasResolution = resolution;
    params.cookiesEnabled = cookiesEnabled;
    params.shadowType = shadowType;
    params.shadowFaceAtlas = faceAtlas;

    return {
        device, atlas, params, rendererStub,
        localShadow: rendererStub._shadowRendererLocal,
        lightsBuffer: () => {
            const buffer = new LightsBuffer(device);
            buffer.shadowsEnabled = true;
            buffer.faceAtlasEnabled = faceAtlas;
            return buffer;
        },
        cleanup() {
            atlas.destroy();
            device.destroy();
        }
    };
}

// JS reference port of the GLSL/WGSL getFaceAtlasCoordinates math.
function referenceFaceMapping(rects, resolution, edgePixels, dir) {
    const [dx, dy, dz] = dir;
    const ax = Math.abs(dx);
    const ay = Math.abs(dy);
    const az = Math.abs(dz);
    let faceIndex;
    let uv;
    if (az >= ax && az >= ay) {
        faceIndex = dz < 0 ? 5 : 4;
        const ma = 0.5 / az;
        uv = [(dz < 0 ? -dx : dx) * ma + 0.5, -dy * ma + 0.5];
    } else if (ay >= ax) {
        faceIndex = dy < 0 ? 3 : 2;
        const ma = 0.5 / ay;
        uv = [dx * ma + 0.5, (dy < 0 ? -dz : dz) * ma + 0.5];
    } else {
        faceIndex = dx < 0 ? 1 : 0;
        const ma = 0.5 / ax;
        uv = [(dx < 0 ? dz : -dz) * ma + 0.5, -dy * ma + 0.5];
    }

    const [rx, ry, s] = rects[faceIndex];
    const inset = uv.map(u => edgePixels / s + (1 - 2 * edgePixels / s) * u);
    return {
        faceIndex,
        uv: [
            rx + inset[0] * s,
            ry + inset[1] * s
        ] // pixel coordinates in the atlas
    };
}

// Generate a real StandardMaterial clustered variant through the engine's material
// options builder, lit shader generator and the shared preprocessor (via the Shader
// constructor, exactly as the engine does for a NullGraphicsDevice).
function generateClusteredVariant(language, shadowType, faceAtlas) {
    const device = new NullGraphicsDevice();
    if (language === SHADERLANGUAGE_WGSL) {
        device.shaderLanguage = SHADERLANGUAGE_WGSL;
    }
    ShaderChunks.get(device, SHADERLANGUAGE_GLSL).add(shaderChunksGLSL);
    ShaderChunks.get(device, SHADERLANGUAGE_WGSL).add(shaderChunksWGSL);

    const atlas = new LightTextureAtlas(device);
    const rendererStub = {
        device,
        lightTextureAtlas: atlas,
        scene: { clusteredLightingEnabled: true, fire() {} },
        meshInstanceSorter: { sortMaterialMesh() {} },
        culler: { processingMeshInstances: new Set() }
    };
    installFeatures({ graphicsDevice: device, renderer: rendererStub }, [featureLocalShadowsWebgl, featureLocalShadowsWebgpu]);
    const lightsBuffer = new LightsBuffer(device); // registers lightBufferDefinesPS

    const params = new LightingParams(true, 4096, () => {});
    params.cookiesEnabled = false;
    params.shadowsEnabled = true;
    params.shadowType = shadowType;
    params.shadowFaceAtlas = faceAtlas;

    const scene = {
        clusteredLightingEnabled: true,
        lighting: params,
        envAtlas: null,
        skybox: null,
        _skyboxRotationShaderInclude: false
    };
    const cameraShaderParams = {
        fog: FOG_NONE,
        shaderOutputGamma: GAMMA_NONE,
        toneMapping: TONEMAP_NONE,
        sceneTextures: []
    };

    const material = new StandardMaterial();
    const options = new StandardMaterialOptions();
    options.defines = new Map();
    new StandardMaterialOptionsBuilder().updateRef(
        options, scene, cameraShaderParams, material, 0, SHADER_FORWARD, undefined, undefined
    );

    const definition = standard.createShaderDefinition(device, options);
    const shader = new Shader(device, definition);
    const source = shader.definition.fshader;

    return {
        source, shader,
        cleanup() {
            shader.destroy();
            lightsBuffer.destroy();
            atlas.destroy();
            device.destroy();
        }
    };
}

// ---------------------------------------------------------------------------
// allocator group
// ---------------------------------------------------------------------------

const allocatorCases = [
    {
        group: 'allocator',
        name: 'constructor and update validate all input with RangeError and preserve old state',
        run(check) {
            // constructor contract
            check(new ShadowFaceAtlas(16, 16) !== null, 'resolution=min=16 is valid');
            check(new ShadowFaceAtlas(32, 16).resolution === 32, '32/16 valid');
            check(new ShadowFaceAtlas(64, 32).minFaceSize === 32, '64/32 valid');
            for (const args of [[0, 16], [32, 8], [32, 0], [33, 16], [16, 32], [1024, 12], [2048, 17]]) {
                assert.throws(() => new ShadowFaceAtlas(args[0], args[1]), RangeError, `constructor ${JSON.stringify(args)}`);
                check(true, `constructor rejects ${JSON.stringify(args)} with RangeError`);
            }

            const pool = new ShadowFaceAtlas(64, 16);
            const good = [{ id: 1, type: 'spot', faceSize: 16, priority: 1 }];
            const first = pool.update(good);
            assert.deepEqual(first.allocations[0].faces, [[0, 0, 16]]);
            const stateBefore = pool.get(1);

            const badBatches = [
                null,
                'not-an-array',
                {},
                [null],
                [{ id: -1, type: 'spot', faceSize: 16, priority: 1 }],
                [{ id: 1.5, type: 'spot', faceSize: 16, priority: 1 }],
                [{ id: Number.MAX_SAFE_INTEGER + 1, type: 'spot', faceSize: 16, priority: 1 }],
                [{ id: '1', type: 'spot', faceSize: 16, priority: 1 }],
                [{ id: 1, type: 'cube', faceSize: 16, priority: 1 }],
                [{ id: 1, type: undefined, faceSize: 16, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 15, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 12, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 8, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 128, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 32.5, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 0, priority: 1 }],
                [{ id: 1, type: 'spot', faceSize: 16, priority: NaN }],
                [{ id: 1, type: 'spot', faceSize: 16, priority: Infinity }],
                [{ id: 1, type: 'spot', faceSize: 16, priority: -Infinity }],
                [{ id: 1, type: 'spot', faceSize: 16, priority: 'high' }],
                [
                    { id: 2, type: 'spot', faceSize: 16, priority: 1 },
                    { id: 2, type: 'omni', faceSize: 16, priority: 1 }
                ]
            ];

            for (const batch of badBatches) {
                assert.throws(() => pool.update(batch), RangeError, `batch ${JSON.stringify(batch)?.slice?.(0, 80)}`);
                check(true, `invalid batch throws RangeError: ${JSON.stringify(batch)?.slice?.(0, 60)}`);
            }

            // all failed updates preserved the committed state exactly
            assert.deepEqual(pool.get(1), stateBefore);
            const again = pool.update(good);
            assert.deepEqual(again.allocations[0].faces, [[0, 0, 16]]);
            assert.deepEqual(again.moved, []); // keeper, no movement
            check(true, 'state fully preserved after invalid batches');
        }
    },

    {
        group: 'allocator',
        name: 'snapshot contract, priority/id ordering, y-x tie break and owned copies',
        run(check) {
            // fixed API consumer contract
            const pool = new ShadowFaceAtlas(32, 16);
            const request = { id: 7, type: 'spot', faceSize: 16, priority: 1 };
            const first = pool.update([request]);
            assert.equal(first.allocations.length, 1);
            assert.deepEqual(first.rejected, []);
            assert.deepEqual(first.moved, [7]);
            assert.deepEqual(first.allocations[0].faces[0], [0, 0, 16]);
            check(true, 'first spot in 32/16 pool lands at [0,0,16] and moved=[7]');

            const fetched = pool.get(7);
            assert.deepEqual(fetched.faces[0], [0, 0, 16]);
            fetched.faces[0][0] = 999;
            first.allocations[0].faces[0][1] = 999;
            assert.deepEqual(pool.get(7).faces[0], [0, 0, 16]);
            check(true, 'returned snapshots and get() results are owned copies');

            const second = pool.update([request]);
            assert.deepEqual(second.moved, []);
            assert.deepEqual(second.allocations[0].faces[0], [0, 0, 16]);
            check(true, 'unchanged request is retained with moved=[]');
            assert.equal(pool.get(999), null);
            check(true, 'get() of unknown id returns null');

            // ordering: priority desc wins over id; equal priority sorts id asc;
            // same-size free blocks choose y then x; splits keep that order.
            const orderPool = new ShadowFaceAtlas(64, 16);
            const result = orderPool.update([
                { id: 10, type: 'spot', faceSize: 16, priority: 1 },
                { id: 2, type: 'spot', faceSize: 16, priority: 1 },
                { id: 5, type: 'spot', faceSize: 16, priority: 9 }
            ]);
            const byId = new Map(result.allocations.map(a => [a.id, a.faces[0]]));
            assert.deepEqual(byId.get(5), [0, 0, 16]);   // highest priority takes origin
            assert.deepEqual(byId.get(2), [16, 0, 16]);  // equal priority, lower id first, y=0
            assert.deepEqual(byId.get(10), [0, 16, 16]); // next picks y=16,x=0 before (16,16)
            assert.deepEqual(result.moved, [2, 5, 10]);
            assert.deepEqual(result.allocations.map(a => a.id), [2, 5, 10]);
            check(true, 'allocation order is priority desc then id asc; tie break is y then x');

            // input array order must not change the result
            const reversed = orderPool.update([
                { id: 10, type: 'spot', faceSize: 16, priority: 1 },
                { id: 5, type: 'spot', faceSize: 16, priority: 9 },
                { id: 2, type: 'spot', faceSize: 16, priority: 1 }
            ]);
            assert.deepEqual(reversed.allocations.map(a => [a.id, a.faces[0]]), result.allocations.map(a => [a.id, a.faces[0]]));
            assert.deepEqual(reversed.moved, []);
            check(true, 'request array permutation produces identical allocation and no moved');
        }
    },

    {
        group: 'allocator',
        name: 'omni six-face commit, transactional rollback and rejection ordering',
        run(check) {
            // 64/16 omni fits six faces; exact deterministic quadtree placement
            const pool = new ShadowFaceAtlas(64, 16);
            const result = pool.update([{ id: 1, type: 'omni', faceSize: 16, priority: 10 }]);
            assert.deepEqual(result.rejected, []);
            assert.deepEqual(result.moved, [1]);
            assert.equal(result.allocations[0].faces.length, 6);
            const expected = [
                [0, 0, 16], [16, 0, 16], [0, 16, 16],
                [16, 16, 16], [32, 0, 16], [48, 0, 16]
            ];
            assert.deepEqual(result.allocations[0].faces, expected);
            assert.deepEqual(pool.get(1).faces, expected);
            assertNoOverlap(check, result.allocations, 64);
            check(true, 'omni six faces committed in engine order with buddy-quadtree placement');

            // 32/16 pool holds only four 16px blocks: an omni fails after placing four,
            // the temporary occupation is rolled back and the light is rejected whole.
            const tight = new ShadowFaceAtlas(32, 16);
            const fail = tight.update([{ id: 1, type: 'omni', faceSize: 16, priority: 10 }]);
            assert.deepEqual(fail.allocations, []);
            assert.deepEqual(fail.rejected, [1]);
            assert.deepEqual(fail.moved, []);
            assert.equal(tight.get(1), null);
            check(true, 'oversized omni is rejected as a whole');

            // rollback restored the pool: a following spot gets the origin block
            const afterRollback = tight.update([{ id: 2, type: 'spot', faceSize: 16, priority: 1 }]);
            assert.deepEqual(afterRollback.allocations[0].faces[0], [0, 0, 16]);
            assert.deepEqual(afterRollback.rejected, []);
            check(true, 'rolled-back temporary blocks are fully returned to the pool');

            // a high-priority failing omni rolls back before a lower-priority spot in
            // the SAME batch; the spot still allocates cleanly
            const batch = tight.update([
                { id: 9, type: 'omni', faceSize: 16, priority: 10 },
                { id: 3, type: 'spot', faceSize: 16, priority: 1 }
            ]);
            assert.deepEqual(batch.rejected, [9]);
            assert.deepEqual(batch.allocations.map(a => a.id), [3]);
            assert.deepEqual(batch.allocations[0].faces[0], [0, 0, 16]);
            check(true, 'per-light rollback isolates later lights in one batch');

            // multiple rejected ids are sorted; allocations sorted by id too
            const multi = new ShadowFaceAtlas(32, 16);
            const multiResult = multi.update([
                { id: 9, type: 'omni', faceSize: 16, priority: 1 },
                { id: 3, type: 'omni', faceSize: 16, priority: 1 }
            ]);
            assert.deepEqual(multiResult.rejected, [3, 9]);
            assert.deepEqual(multiResult.allocations, []);
            check(true, 'rejected ids are returned sorted');
        }
    },

    {
        group: 'allocator',
        name: 'keepers survive, recycling merges buddies and moved tracks changes across frames',
        run(check) {
            const pool = new ShadowFaceAtlas(64, 16);

            const f1 = pool.update([{ id: 1, type: 'omni', faceSize: 16, priority: 10 }]);
            const rects1 = f1.allocations[0].faces.map(r => [...r]);
            assert.deepEqual(f1.moved, [1]);

            const f2 = pool.update([
                { id: 1, type: 'omni', faceSize: 16, priority: 10 },
                { id: 2, type: 'omni', faceSize: 16, priority: 5 }
            ]);
            const rects2Id2 = f2.allocations.find(a => a.id === 2).faces.map(r => [...r]);
            assert.deepEqual(f2.moved, [2]);
            assert.deepEqual(f2.allocations.find(a => a.id === 1).faces, rects1);
            check(true, 'second frame adds id2 while id1 is retained in place');

            // request permutation with identical set: no movement
            const f3 = pool.update([
                { id: 2, type: 'omni', faceSize: 16, priority: 5 },
                { id: 1, type: 'omni', faceSize: 16, priority: 10 }
            ]);
            assert.deepEqual(f3.allocations.map(a => a.faces), f2.allocations.map(a => a.faces));
            assert.deepEqual(f3.moved, []);
            check(true, 'stable set under reordered requests produces no moved');

            // priority change alone keeps the keeper
            const f3b = pool.update([
                { id: 1, type: 'omni', faceSize: 16, priority: 99 },
                { id: 2, type: 'omni', faceSize: 16, priority: 5 }
            ]);
            assert.deepEqual(f3b.moved, []);
            assert.deepEqual(f3b.allocations.find(a => a.id === 1).faces, rects1);
            check(true, 'priority change does not evict or move a keeper');

            // remove id2: its blocks are recycled and free siblings merge; id1 stays
            const f4 = pool.update([{ id: 1, type: 'omni', faceSize: 16, priority: 10 }]);
            assert.deepEqual(f4.allocations.map(a => a.id), [1]);
            assert.equal(pool.get(2), null);
            assert.deepEqual(f4.moved, []);
            assert.deepEqual(f4.allocations[0].faces, rects1);
            check(true, 'disappeared light is recycled; keepers untouched');

            // a new 32px spot takes the buddy-merged block freed from id2's quadrant
            const f5 = pool.update([
                { id: 1, type: 'omni', faceSize: 16, priority: 10 },
                { id: 3, type: 'spot', faceSize: 32, priority: 1 }
            ]);
            assert.deepEqual(f5.moved, [3]);
            const spotRect = f5.allocations.find(a => a.id === 3).faces[0];
            assert.deepEqual(spotRect, [0, 32, 32]); // merged C quadrant at (0,32)
            assertNoOverlap(check, f5.allocations, 64);
            check(true, 'recycled sibling blocks merge and are reused by the new spot');

            // size change recycles the old block and re-allocates; id is moved
            const f6 = pool.update([
                { id: 1, type: 'omni', faceSize: 16, priority: 10 },
                { id: 3, type: 'spot', faceSize: 16, priority: 1 }
            ]);
            assert.deepEqual(f6.moved, [3]);
            const newSpotRect = f6.allocations.find(a => a.id === 3).faces[0];
            assert.notDeepEqual(newSpotRect, spotRect);
            assert.equal(newSpotRect[2], 16);
            assertNoOverlap(check, f6.allocations, 64);
            check(true, 'changed face size recycles and reallocates and reports moved');
        }
    }
];

// ---------------------------------------------------------------------------
// pipeline group (real Light / GraphNode / NullGraphicsDevice / atlas / buffer / local shadow)
// ---------------------------------------------------------------------------

const pipelineCases = [
    {
        group: 'pipeline',
        name: 'atlas pool drives six-face viewports, scissor, LightsBuffer rects, occupancy and cull cameras',
        run(check) {
            const harness = createPipelineHarness({ resolution: 128 });
            try {
                const { device, atlas, params, localShadow } = harness;
                check(localShadow instanceof ShadowRendererLocal, 'culling uses the real ShadowRendererLocal');
                atlas.shadowEdgePixels = 3;
                const omni = makeLight(device, LIGHTTYPE_OMNI, { resolution: 16, screenSize: 1, position: [1, 2, 3] });
                const spot = makeLight(device, LIGHTTYPE_SPOT, { resolution: 16, screenSize: 2 });
                const lights = [omni, spot];

                atlas.update(lights, params);

                // allocation commit
                check(omni.atlasViewportAllocated === true, 'omni allocated');
                check(spot.atlasViewportAllocated === true, 'spot allocated');
                check(omni._shadowFaceRects.length === 6, 'omni has six pixel rects');
                check(spot._shadowFaceRects.length === 1, 'spot has one pixel rect');
                check(atlas.shadowFaceAtlasPool !== null, 'atlas owns the production pool');
                check(atlas.faceAtlasEnabled === true, 'atlas reports face-atlas mode');
                check(omni._shadowMap === atlas.shadowAtlas, 'omni renders into the shared atlas shadow map');
                check(spot._shadowMap === atlas.shadowAtlas, 'spot renders into the shared atlas shadow map');

                const poolAllocations = [
                    atlas.shadowFaceAtlasPool.get(omni.id),
                    atlas.shadowFaceAtlasPool.get(spot.id)
                ];
                assert.deepEqual(poolAllocations[0].faces, omni._shadowFaceRects);
                assert.deepEqual(poolAllocations[1].faces, spot._shadowFaceRects);

                // independent occupancy grid across the committed frame
                assertNoOverlap(check, poolAllocations, 128);

                // every per-face shadowViewport / shadowScissor is the normalized rect
                for (let face = 0; face < 6; face++) {
                    const [x, y, s] = omni._shadowFaceRects[face];
                    const vp = omni.getRenderData(null, face).shadowViewport;
                    const sc = omni.getRenderData(null, face).shadowScissor;
                    check(Math.abs(vp.x - x / 128) < 1e-9 && Math.abs(vp.y - y / 128) < 1e-9 &&
                          Math.abs(vp.z - s / 128) < 1e-9 && Math.abs(vp.w - s / 128) < 1e-9,
                        `omni face ${face} shadowViewport matches rect`);
                    check(Math.abs(sc.x - x / 128) < 1e-9 && Math.abs(sc.y - y / 128) < 1e-9 &&
                          Math.abs(sc.z - s / 128) < 1e-9 && Math.abs(sc.w - s / 128) < 1e-9,
                        `omni face ${face} shadowScissor matches rect`);
                }
                const spotRect = spot._shadowFaceRects[0];
                const spotVp = spot.getRenderData(null, 0).shadowViewport;
                const spotSc = spot.getRenderData(null, 0).shadowScissor;
                // spot viewport is inset by the e=3 PCF guard margin; scissor keeps the full rect
                check(Math.abs(spotVp.x - (spotRect[0] + 3) / 128) < 1e-9 &&
                      Math.abs(spotVp.y - (spotRect[1] + 3) / 128) < 1e-9 &&
                      Math.abs(spotVp.z - (spotRect[2] - 6) / 128) < 1e-9 &&
                      Math.abs(spotVp.w - (spotRect[2] - 6) / 128) < 1e-9,
                    'spot shadowViewport is the allocated rect inset by shadowEdgePixels');
                check(Math.abs(spotSc.x - spotRect[0] / 128) < 1e-9 &&
                      Math.abs(spotSc.y - spotRect[1] / 128) < 1e-9 &&
                      Math.abs(spotSc.z - spotRect[2] / 128) < 1e-9 &&
                      Math.abs(spotSc.w - spotRect[2] / 128) < 1e-9,
                    'spot shadowScissor covers the full allocated rect');

                // static redraw flags on first commit
                check(omni.atlasSlotUpdated === true, 'first omni commit flags static redraw');
                check(spot.atlasSlotUpdated === true, 'first spot commit flags static redraw');

                // ShadowRendererLocal culling cameras use the exact s/(s-2e) half-angle tan
                localShadow.cull(omni, {}, []);
                const s = 16;
                const expectedOmniFov = 2 * Math.atan(s / (s - 2 * atlas.shadowEdgePixels)) * RAD2DEG;
                for (let face = 0; face < 6; face++) {
                    const cam = omni.getRenderData(null, face).shadowCamera;
                    check(Math.abs(cam.fov - expectedOmniFov) < 1e-9,
                        `omni cull camera face ${face} fov ${cam.fov} ~= ${expectedOmniFov}`);
                }
                localShadow.cull(spot, {}, []);
                const spotCam = spot.getRenderData(null, 0).shadowCamera;
                check(Math.abs(spotCam.fov - spot._outerConeAngle * 2) < 1e-9, 'spot cull camera keeps its cone fov');

                // LightsBuffer uploads six independently addressable rect columns
                const buffer = harness.lightsBuffer();
                buffer.addLightData(omni, 1);
                buffer.addLightData(spot, 2);
                check(buffer.lightsTexture.width === 15, 'lights texture has the six FACE_RECT columns (width 15)');
                const readRect = (lightIndex, column) => {
                    const start = lightIndex * buffer.lightsTexture.width * 4 + 4 * column;
                    return [buffer.lightsFloat[start], buffer.lightsFloat[start + 1], buffer.lightsFloat[start + 2]];
                };
                for (let face = 0; face < 6; face++) {
                    assert.deepEqual(readRect(1, 9 + face), omni._shadowFaceRects[face], `FACE_RECT_${face} upload`);
                    check(true, `LightsBuffer FACE_RECT_${face} equals allocator rect`);
                }
                assert.deepEqual(readRect(2, 9), spot._shadowFaceRects[0]);
                check(true, 'spot FACE_RECT_0 upload equals allocator rect');

                // encoded clustered flags carry full shadow intensity for allocated lights
                const omniFlags = buffer.lightsUint[1 * buffer.lightsTexture.width * 4 + 4 * 1 + 3];
                const spotFlags = buffer.lightsUint[2 * buffer.lightsTexture.width * 4 + 4 * 1 + 3];
                check((omniFlags & 0xff) === 255, 'allocated omni flags enable shadows');
                check((spotFlags & 0xff) === 255, 'allocated spot flags enable shadows');

                buffer.destroy();
                for (const light of lights) light.destroy();
            } finally {
                harness.cleanup();
            }
        }
    },

    {
        group: 'pipeline',
        name: 'rejected light gets no viewport and no shadow sampling while its color still uploads',
        run(check) {
            const harness = createPipelineHarness({ resolution: 64 });
            try {
                const { device, atlas, params } = harness;
                // a 64px omni needs six 64px blocks in a 64 atlas: impossible, whole light rejected
                const rejected = makeLight(device, LIGHTTYPE_OMNI, { resolution: 64, screenSize: 1, position: [7, 8, 9] });

                atlas.update([rejected], params);
                check(rejected.atlasViewportAllocated === false, 'rejected light has no allocated viewport');
                check(rejected._shadowFaceRects === null, 'rejected light has no face rects');
                check(atlas.shadowFaceAtlasPool.get(rejected.id) === null, 'pool has no allocation for rejected id');
                check(rejected.atlasSlotUpdated === false, 'rejected light is not flagged for shadow redraw');

                const buffer = harness.lightsBuffer();
                buffer.addLightData(rejected, 1);

                // shadow flag byte is zero -> clustered shader decodes shadowIntensity 0 and skips sampling
                const flags = buffer.lightsUint[1 * buffer.lightsTexture.width * 4 + 4 * 1 + 3];
                check((flags & 0xff) === 0, 'rejected light encoded shadow intensity is zero (no shadow sampling)');

                // all six rect columns are zero
                for (let face = 0; face < 6; face++) {
                    const start = 1 * buffer.lightsTexture.width * 4 + 4 * (9 + face);
                    const rect = [buffer.lightsFloat[start], buffer.lightsFloat[start + 1], buffer.lightsFloat[start + 2]];
                    assert.deepEqual(rect, [0, 0, 0]);
                    check(true, `rejected FACE_RECT_${face} is zero`);
                }

                // the light's color/position still participate in clustered lighting
                const posStart = 1 * buffer.lightsTexture.width * 4 + 4 * 0;
                check(Math.abs(buffer.lightsFloat[posStart + 0] - 7) < 1e-9, 'rejected light position.x uploaded');
                check(Math.abs(buffer.lightsFloat[posStart + 1] - 8) < 1e-9, 'rejected light position.y uploaded');
                check(Math.abs(buffer.lightsFloat[posStart + 2] - 9) < 1e-9, 'rejected light position.z uploaded');
                check(buffer.lightsFloat[posStart + 3] === rejected.attenuationEnd, 'rejected light range uploaded');
                const colorWord = buffer.lightsUint[1 * buffer.lightsTexture.width * 4 + 4 * 2 + 0];
                check(colorWord !== 0, 'rejected light color data still uploaded');

                buffer.destroy();
                rejected.destroy();
            } finally {
                harness.cleanup();
            }
        }
    },

    {
        group: 'pipeline',
        name: 'cross-frame release merges buddies, keepers stay stable and request order never redraws',
        run(check) {
            const harness = createPipelineHarness({ resolution: 64 });
            try {
                const { device, atlas, params } = harness;
                const omni = makeLight(device, LIGHTTYPE_OMNI, { resolution: 16, screenSize: 10 });
                const spot = makeLight(device, LIGHTTYPE_SPOT, { resolution: 16, screenSize: 1 });

                // frame 1: high-priority omni gets the canonical six blocks; the lower-priority
                // spot then takes the y-then-x first free 16 block under the (32,0) quadrant
                atlas.update([omni, spot], params);
                const omniR1 = omni._shadowFaceRects.map(r => [...r]);
                const spotR1 = spot._shadowFaceRects.map(r => [...r]);
                assert.deepEqual(omniR1, [[0, 0, 16], [16, 0, 16], [0, 16, 16], [16, 16, 16], [32, 0, 16], [48, 0, 16]]);
                assert.deepEqual(spotR1, [[32, 16, 16]]);
                check(omni.atlasSlotUpdated && spot.atlasSlotUpdated, 'frame 1 flags both for redraw');

                // frame 2: reversed order after per-frame flag reset -> identical slots, no redraw
                resetFrameFlags([omni, spot]);
                atlas.update([spot, omni], params);
                assert.deepEqual(omni._shadowFaceRects, omniR1);
                assert.deepEqual(spot._shadowFaceRects, spotR1);
                check(omni.atlasSlotUpdated === false, 'keeper omni not redrawn on reordered frame');
                check(spot.atlasSlotUpdated === false, 'keeper spot not redrawn on reordered frame');

                // frame 3: remove the omni; its origin 32-quadrant four blocks merge back
                resetFrameFlags([omni, spot]);
                atlas.update([spot], params);
                check(omni.atlasViewportAllocated === false, 'removed omni loses allocation');
                check(atlas.shadowFaceAtlasPool.get(omni.id) === null, 'removed omni leaves pool');
                assert.deepEqual(spot._shadowFaceRects, spotR1);
                check(spot.atlasSlotUpdated === false, 'remaining keeper stays put');

                // frame 4: a new 32px spot takes the merged (0,0,32) buddy block
                const newSpot = makeLight(device, LIGHTTYPE_SPOT, { resolution: 32, screenSize: 2 });
                resetFrameFlags([spot, newSpot]);
                atlas.update([spot, newSpot], params);
                assert.deepEqual(newSpot._shadowFaceRects, [[0, 0, 32]]);
                check(newSpot.atlasSlotUpdated === true, 'new spot flagged for first redraw');
                check(spot.atlasSlotUpdated === false, 'existing keeper not flagged');
                assertNoOverlap(check, [
                    atlas.shadowFaceAtlasPool.get(spot.id),
                    atlas.shadowFaceAtlasPool.get(newSpot.id)
                ], 64);

                spot.destroy();
                newSpot.destroy();
                omni.destroy();
            } finally {
                harness.cleanup();
            }
        }
    },

    {
        group: 'pipeline',
        name: 'atlas resize rebuilds pool and redraws winners; unsupported combos and bad inputs reject atomically',
        run(check) {
            const harness = createPipelineHarness({ resolution: 128 });
            try {
                const { device, atlas, params } = harness;
                const omni = makeLight(device, LIGHTTYPE_OMNI, { resolution: 16, screenSize: 1 });
                const spot = makeLight(device, LIGHTTYPE_SPOT, { resolution: 16, screenSize: 2 });

                atlas.update([omni, spot], params);
                check(atlas.shadowAtlas.texture.width === 128, 'atlas texture starts at 128');

                // resize: new pool + recreated texture + every winner flagged
                params.shadowAtlasResolution = 256;
                resetFrameFlags([omni, spot]);
                atlas.update([omni, spot], params);
                check(atlas.shadowFaceAtlasPool.resolution === 256, 'pool rebuilt at 256');
                check(atlas.shadowAtlas.texture.width === 256, 'shadow atlas texture resized to 256');
                check(omni.atlasSlotUpdated === true, 'resize redraws omni');
                check(spot.atlasSlotUpdated === true, 'resize redraws spot');
                const omni256 = omni._shadowFaceRects.map(r => [...r]);
                const spot256 = spot._shadowFaceRects.map(r => [...r]);

                // stable frame at 256 with reversed order: same rects, no redraw
                resetFrameFlags([omni, spot]);
                atlas.update([spot, omni], params);
                assert.deepEqual(omni._shadowFaceRects, omni256);
                assert.deepEqual(spot._shadowFaceRects, spot256);
                check(omni.atlasSlotUpdated === false && spot.atlasSlotUpdated === false, 'stable 256 frame does not redraw');

                // unsupported cookie combination throws before mutation
                params.cookiesEnabled = true;
                assert.throws(() => atlas.update([omni, spot], params), RangeError);
                check(true, 'cookiesEnabled + faceAtlas throws RangeError');
                assert.deepEqual(omni._shadowFaceRects, omni256, 'lights untouched after rejected combo');
                check(omni.atlasViewportAllocated === true, 'previous allocation state survives rejected combo');
                params.cookiesEnabled = false;

                // unsupported shadow type throws
                params.shadowType = SHADOW_PCF5_32F;
                assert.throws(() => atlas.update([omni, spot], params), RangeError);
                check(true, 'PCF5 + faceAtlas throws RangeError');
                assert.deepEqual(spot._shadowFaceRects, spot256, 'lights untouched after rejected shadow type');
                params.shadowType = SHADOW_PCF3_32F;

                // request input violating the allocator contract (faceSize 8 < min 16)
                const bad = makeLight(device, LIGHTTYPE_SPOT, { resolution: 8, screenSize: 1 });
                assert.throws(() => atlas.update([omni, spot, bad], params), RangeError);
                check(true, 'invalid light.shadowResolution request throws RangeError');
                assert.deepEqual(omni._shadowFaceRects, omni256, 'good light rects unchanged after bad batch');
                assert.deepEqual(spot._shadowFaceRects, spot256, 'good light rects unchanged after bad batch');
                check(omni.atlasViewportAllocated === true && spot.atlasViewportAllocated === true, 'no partial update after bad batch');

                bad.destroy();
                omni.destroy();
                spot.destroy();
            } finally {
                harness.cleanup();
            }
        }
    },

    {
        group: 'pipeline',
        name: 'legacy 3x3 atlas path and non-clustered omni culling keep original behavior',
        run(check) {
            // legacy clustered path with the switch explicitly off
            const harness = createPipelineHarness({ resolution: 128, faceAtlas: false });
            try {
                const { device, atlas, params } = harness;
                check(params.shadowFaceAtlas === false, 'switch defaults/off in legacy harness');
                const omni = makeLight(device, LIGHTTYPE_OMNI, { resolution: 1024, screenSize: 1 });
                const spot = makeLight(device, LIGHTTYPE_SPOT, { resolution: 1024, screenSize: 2 });
                const lights = [omni, spot];

                atlas.update(lights, params);
                check(atlas.faceAtlasEnabled === false, 'atlas stays in legacy mode');
                check(atlas.shadowFaceAtlasPool === null, 'no face pool created on legacy path');
                check(omni.atlasViewportAllocated && spot.atlasViewportAllocated, 'legacy slots allocated');

                const slot = omni.atlasViewport;
                const small = slot.z / 3;
                const offsets = [[0, 0], [0, 1], [1, 0], [1, 1], [2, 0], [2, 1]];
                for (let face = 0; face < 6; face++) {
                    const vp = omni.getRenderData(null, face).shadowViewport;
                    const [ox, oy] = offsets[face];
                    check(Math.abs(vp.z - small) < 1e-9 && Math.abs(vp.w - small) < 1e-9, `legacy omni face ${face} tile size = slot/3`);
                    check(Math.abs(vp.x - (slot.x + small * ox)) < 1e-9 && Math.abs(vp.y - (slot.y + small * oy)) < 1e-9,
                        `legacy omni face ${face} keeps 3x3 offset ${JSON.stringify(offsets[face])}`);
                    check(vp.x >= 0 && vp.y >= 0 && vp.x + vp.z <= 1.000001 && vp.y + vp.w <= 1.000001, 'legacy viewport inside atlas');
                }
                const oldIndices = lights.map(l => l.atlasSlotIndex);
                resetFrameFlags(lights);
                atlas.update([...lights].reverse(), params);
                assert.deepEqual(lights.map(l => l.atlasSlotIndex), oldIndices);
                check(lights.every(l => !l.atlasSlotUpdated), 'legacy stable slots survive reordered update without redraw');

                omni.destroy();
                spot.destroy();
            } finally {
                harness.cleanup();
            }

            // non-clustered culling: omni shadow cameras stay at the classic 90 fov and
            // a per-light cubemap shadow map is allocated
            const device = new NullGraphicsDevice();
            const atlas = new LightTextureAtlas(device);
            const rendererStub = {
                device,
                lightTextureAtlas: atlas,
                scene: { clusteredLightingEnabled: false, fire() {} },
                meshInstanceSorter: { sortMaterialMesh() {} },
                culler: { processingMeshInstances: new Set() }
            };
            installFeatures({ graphicsDevice: device, renderer: rendererStub }, [featureLocalShadowsWebgl, featureLocalShadowsWebgpu]);
            const localShadow = rendererStub._shadowRendererLocal;
            check(localShadow instanceof ShadowRendererLocal, 'non-clustered culling uses the real ShadowRendererLocal');
            const omni = makeLight(device, LIGHTTYPE_OMNI, { resolution: 16 });
            try {
                localShadow.cull(omni, {}, []);
                for (let face = 0; face < 6; face++) {
                    const cam = omni.getRenderData(null, face).shadowCamera;
                    check(Math.abs(cam.fov - 90) < 1e-9, `non-clustered omni face ${face} fov stays 90`);
                }
                check(omni._shadowMap !== null, 'non-clustered omni gets its own cubemap shadow map');
                omni.destroy();
                atlas.destroy();
                device.destroy();
            } catch (error) {
                omni.destroy();
                atlas.destroy();
                device.destroy();
                throw error;
            }
        }
    }
];

// ---------------------------------------------------------------------------
// shader group: real StandardMaterial generation + preprocessing in both languages
// ---------------------------------------------------------------------------

const shaderCases = [
    {
        group: 'shader',
        name: 'GLSL clustered PCF1/PCF3 variants use the uploaded rects and stay isolated from the old 3x3 variant',
        run(check) {
            for (const shadowType of [SHADOW_PCF1_32F, SHADOW_PCF3_32F]) {
                const kind = shadowType === SHADOW_PCF1_32F ? 'PCF1' : 'PCF3';

                // legacy variant (switch off)
                const oldVariant = generateClusteredVariant(SHADERLANGUAGE_GLSL, shadowType, false);
                try {
                    check(oldVariant.shader.failed === false && typeof oldVariant.source === 'string' && oldVariant.source.length > 10000,
                        `GLSL ${kind} legacy variant generated and preprocessed`);
                    check(!oldVariant.source.includes('FaceAtlas') && !oldVariant.source.includes('faceAtlasRects'),
                        `GLSL ${kind} legacy variant has no face-atlas code`);
                    check(oldVariant.source.includes(`float getShadowOmniClustered${kind}(SHADOWMAP_ACCEPT(shadowMap), vec4 shadowParams, vec3 omniAtlasViewport, float shadowEdgePixels, vec3 lightDir)`),
                        `GLSL ${kind} legacy keeps the 3x3 omni function`);
                    check(oldVariant.source.includes(`getShadowOmniClustered${kind}(SHADOWMAP_PASS(shadowAtlasTexture), shadowParams, omniAtlasViewport, shadowEdgePixels, dir)`),
                        `GLSL ${kind} legacy call site uses the 3x3 viewport`);
                    check(oldVariant.source.includes('uv += tileOffset * atlasFaceSize;'), 'GLSL legacy retains the 3x3 tile offset math');
                } finally {
                    oldVariant.cleanup();
                }

                // new per-face variant (switch on)
                const newVariant = generateClusteredVariant(SHADERLANGUAGE_GLSL, shadowType, true);
                try {
                    check(newVariant.shader.failed === false && newVariant.source.length > 10000,
                        `GLSL ${kind} face-atlas variant generated and preprocessed`);
                    check(newVariant.source.includes(`float getShadowOmniFaceAtlas${kind}(SHADOWMAP_ACCEPT(shadowMap), vec4 shadowParams, vec4 faceRects[6], float shadowEdgePixels, vec3 lightDir)`),
                        `GLSL ${kind} new function takes the six rects`);
                    check(newVariant.source.includes('vec2 getFaceAtlasCoordinates(vec4 faceRects[6], float shadowEdgePixels, float shadowTextureResolution, const vec3 dir)'),
                        'GLSL new coordinate helper addresses the selected rect');
                    check(newVariant.source.includes('vec4 faceRect = faceRects[faceIndex];'),
                        'GLSL selects the rect by the dominant-axis face index');
                    check(newVariant.source.includes('edge / faceSize + (1.0 - 2.0 * edge / faceSize) * uv'),
                        'GLSL implements the e/s + (1-2e/s)*uv inset');
                    check(newVariant.source.includes('sampleLightTextureF(light.lightIndex, 9 + faceRectIndex)'),
                        'GLSL address source is CLUSTER_TEXTURE_FACE_RECT_0 + face (columns 9..14)');
                    check(newVariant.source.includes(`getShadowOmniFaceAtlas${kind}(SHADOWMAP_PASS(shadowAtlasTexture), shadowParams, faceAtlasRects, shadowEdgePixels, dir)`),
                        `GLSL ${kind} new call site passes the decoded rect array`);
                    check(!newVariant.source.includes(`getShadowOmniClustered${kind}(SHADOWMAP_PASS(shadowAtlasTexture), shadowParams, omniAtlasViewport, shadowEdgePixels, dir)`),
                        `GLSL ${kind} new variant drops the legacy 3x3 call branch`);
                    if (kind === 'PCF1') {
                        check(newVariant.source.includes('return textureShadow(shadowMap, vec3(uv, shadowZ));'), 'GLSL PCF1 uses a single shadow comparison');
                    } else {
                        check(newVariant.source.includes('return getShadowPCF3x3(SHADOWMAP_PASS(shadowMap), shadowCoord, shadowParams);'),
                            'GLSL PCF3 runs the real 3x3 PCF filter');
                    }
                } finally {
                    newVariant.cleanup();
                }
            }
        }
    },

    {
        group: 'shader',
        name: 'WGSL clustered PCF1/PCF3 variants use the uploaded rects and stay isolated from the old 3x3 variant',
        run(check) {
            for (const shadowType of [SHADOW_PCF1_32F, SHADOW_PCF3_32F]) {
                const kind = shadowType === SHADOW_PCF1_32F ? 'PCF1' : 'PCF3';

                const oldVariant = generateClusteredVariant(SHADERLANGUAGE_WGSL, shadowType, false);
                try {
                    check(oldVariant.shader.failed === false && typeof oldVariant.source === 'string' && oldVariant.source.length > 10000,
                        `WGSL ${kind} legacy variant generated and preprocessed`);
                    check(!oldVariant.source.includes('FaceAtlas') && !oldVariant.source.includes('faceAtlasRects'),
                        `WGSL ${kind} legacy variant has no face-atlas code`);
                    check(oldVariant.source.includes(`fn getShadowOmniClustered${kind}(shadowMap: texture_depth_2d, shadowMapSampler: sampler_comparison, shadowParams: vec4f, omniAtlasViewport: vec3f, shadowEdgePixels: f32, lightDir: vec3f) -> f32 {`),
                        `WGSL ${kind} legacy keeps the 3x3 omni function`);
                    check(oldVariant.source.includes(`getShadowOmniClustered${kind}(shadowAtlasTexture, shadowAtlasTextureSampler, shadowParams, omniAtlasViewport, shadowEdgePixels, dir)`),
                        `WGSL ${kind} legacy call site uses the 3x3 viewport`);
                    check(oldVariant.source.includes('uv = uv + tileOffset * atlasFaceSize;'), 'WGSL legacy retains the 3x3 tile offset math');
                } finally {
                    oldVariant.cleanup();
                }

                const newVariant = generateClusteredVariant(SHADERLANGUAGE_WGSL, shadowType, true);
                try {
                    check(newVariant.shader.failed === false && newVariant.source.length > 10000,
                        `WGSL ${kind} face-atlas variant generated and preprocessed`);
                    check(newVariant.source.includes(`fn getShadowOmniFaceAtlas${kind}(shadowMap: texture_depth_2d, shadowMapSampler: sampler_comparison, shadowParams: vec4f, faceRects: array<vec4f, 6>, shadowEdgePixels: f32, lightDir: vec3f) -> f32 {`),
                        `WGSL ${kind} new function takes array<vec4f,6> rects`);
                    check(newVariant.source.includes('fn getFaceAtlasCoordinates(faceRects: array<vec4f, 6>, shadowEdgePixels: f32, shadowTextureResolution: f32, dir: vec3f) -> vec2f {'),
                        'WGSL new coordinate helper addresses the selected rect');
                    check(newVariant.source.includes('let faceRect: vec4f = faceRects[faceIndex];'),
                        'WGSL selects the rect by the dominant-axis face index');
                    check(newVariant.source.includes('edge / faceSize + (1.0 - 2.0 * edge / faceSize) * uv'),
                        'WGSL implements the e/s + (1-2e/s)*uv inset');
                    check(newVariant.source.includes('sampleLightTextureF(light.lightIndex, 9 + faceRectIndex)'),
                        'WGSL address source is CLUSTER_TEXTURE_FACE_RECT_0 + face (columns 9..14)');
                    check(newVariant.source.includes(`getShadowOmniFaceAtlas${kind}(shadowAtlasTexture, shadowAtlasTextureSampler, shadowParams, faceAtlasRects, shadowEdgePixels, dir)`),
                        `WGSL ${kind} new call site passes the decoded rect array`);
                    check(!newVariant.source.includes(`getShadowOmniClustered${kind}(shadowAtlasTexture, shadowAtlasTextureSampler, shadowParams, omniAtlasViewport, shadowEdgePixels, dir)`),
                        `WGSL ${kind} new variant drops the legacy 3x3 call branch`);
                    if (kind === 'PCF1') {
                        check(newVariant.source.includes('return textureSampleCompareLevel(shadowMap, shadowMapSampler, uv, shadowZ);'), 'WGSL PCF1 uses a single comparison');
                    } else {
                        check(newVariant.source.includes('return getShadowPCF3x3(shadowMap, shadowMapSampler, shadowCoord, shadowParams);'),
                            'WGSL PCF3 runs the real 3x3 PCF filter');
                    }
                } finally {
                    newVariant.cleanup();
                }
            }
        }
    },

    {
        group: 'shader',
        name: 'face coordinate math matches allocator rects, the e-margin keeps PCF taps inside blocks and both languages implement it',
        run(check) {
            const resolution = 128;
            const edgePixels = 3;
            const pool = new ShadowFaceAtlas(resolution, 16);
            const result = pool.update([
                { id: 1, type: 'omni', faceSize: 32, priority: 1 },
                { id: 2, type: 'spot', faceSize: 16, priority: 2 }
            ]);
            const omniRects = result.allocations.find(a => a.id === 1).faces;
            check(omniRects.length === 6, 'reference omni has six rects');

            // one center direction per face maps to the rect center
            const axes = [
                [1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]
            ];
            for (let face = 0; face < 6; face++) {
                const mapped = referenceFaceMapping(omniRects, resolution, edgePixels, axes[face]);
                check(mapped.faceIndex === face, `axis direction selects engine face ${face}`);
                const [rx, ry, s] = omniRects[face];
                check(Math.abs(mapped.uv[0] - (rx + s / 2)) < 1e-9 && Math.abs(mapped.uv[1] - (ry + s / 2)) < 1e-9,
                    `face ${face} center maps to rect center`);
            }

            // nominal face edges/corners map inside the e-inset for every selected face
            const cornerDirections = [
                [1, 0, 1], [-1, 0, 1], [1, 0, -1], [-1, 0, -1],
                [0, 1, 1], [0, -1, 1], [0, 1, -1], [0, -1, -1],
                [1, 1, 0], [1, -1, 0], [-1, 1, 0], [-1, -1, 0],
                [1, 1, 1], [-1, 1, 1], [1, -1, 1], [1, 1, -1]
            ];
            for (const dir of cornerDirections) {
                const mapped = referenceFaceMapping(omniRects, resolution, edgePixels, dir);
                const [rx, ry, s] = omniRects[mapped.faceIndex];
                check(mapped.uv[0] >= rx + edgePixels - 1e-9 && mapped.uv[0] <= rx + s - edgePixels + 1e-9,
                    `mapped x stays inside the e-inset of face ${mapped.faceIndex} for ${JSON.stringify(dir)}`);
                check(mapped.uv[1] >= ry + edgePixels - 1e-9 && mapped.uv[1] <= ry + s - edgePixels + 1e-9,
                    `mapped y stays inside the e-inset of face ${mapped.faceIndex} for ${JSON.stringify(dir)}`);
            }
            // the PCF3 kernel footprint is about one texel; with e=3 the taps cannot cross a block
            check(edgePixels >= 2, 'edge margin exceeds the PCF tap footprint');

            // camera half-angle formula used by ShadowRendererLocal is the inverse of the inset
            for (const s of [16, 32, 64]) {
                const halfTan = s / (s - 2 * edgePixels);
                const fov = 2 * Math.atan(halfTan) * RAD2DEG;
                check(fov > 90, `widened omni fov for s=${s} is above 90 (${fov.toFixed(2)})`);
                // consistency: a nominal edge direction t=1 projects to rendered pixel s-e
                const renderedEdgePixel = s / 2 * (1 + 1 / halfTan);
                check(Math.abs(renderedEdgePixel - (s - edgePixels)) < 1e-9, `camera formula places nominal edge at s-e for s=${s}`);
            }

            // both language chunks implement the same formula and per-face rect indexing
            check(glslUtilsChunk.includes('edge / faceSize + (1.0 - 2.0 * edge / faceSize) * uv') &&
                  glslUtilsChunk.includes('faceRects[faceIndex]'), 'GLSL chunk source implements the rect mapping');
            check(wgslUtilsChunk.includes('edge / faceSize + (1.0 - 2.0 * edge / faceSize) * uv') &&
                  wgslUtilsChunk.includes('faceRects[faceIndex]'), 'WGSL chunk source implements the rect mapping');
        }
    }
];

export default [...allocatorCases, ...pipelineCases, ...shaderCases];
