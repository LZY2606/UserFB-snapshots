import { Vec2 } from '../../core/math/vec2.js';
import { Vec4 } from '../../core/math/vec4.js';

import { PIXELFORMAT_SRGBA8, RENDERTARGET_ORIGIN_BOTTOM } from '../../platform/graphics/constants.js';
import { RenderTarget } from '../../platform/graphics/render-target.js';
import { Texture } from '../../platform/graphics/texture.js';

import { LIGHTTYPE_OMNI, LIGHTTYPE_SPOT, SHADOW_PCF3_32F, shadowTypeInfo } from '../constants.js';
import { ShadowMap } from '../renderer/shadow-map.js';
import { ShadowFaceAtlas, SHADOW_FACE_ATLAS_MIN_SIZE } from './shadow-face-atlas.js';

const _tempArray = [];
const _tempArray2 = [];
const _viewport = new Vec4();
const _scissor = new Vec4();

class Slot {
    constructor(rect) {
        this.size = Math.floor(rect.w * 1024);  // size normalized to 1024 atlas
        this.used = false;
        this.lightId = -1;  // id of the light using the slot
        this.rect = rect;
    }
}

// A class handling runtime allocation of slots in a texture. It is used to allocate slots in the shadow and cookie atlas.
class LightTextureAtlas {
    constructor(device) {

        this.device = device;
        this.version = 1;   // incremented each time slot configuration changes

        this.shadowAtlasResolution = 2048;
        this.shadowAtlas = null;

        // per-face quadtree allocator used when LightingParams.shadowFaceAtlas is enabled;
        // null on the legacy 3x3 slot path
        this.shadowFaceAtlasPool = null;

        // whether the most recent update used the per-face allocation path (consumed by the
        // local shadow renderer to pick the matching omni face camera fov math)
        this.faceAtlasEnabled = false;

        // number of additional pixels to render past the required shadow camera angle (90deg for omni, outer for spot) of the shadow camera for clustered lights.
        // This needs to be a pixel more than a shadow filter needs to access.
        this.shadowEdgePixels = 3;

        this.cookieAtlasResolution = 4;
        this.cookieAtlas = Texture.createDataTexture2D(this.device, 'CookieAtlas', this.cookieAtlasResolution, this.cookieAtlasResolution, PIXELFORMAT_SRGBA8);

        // atlas slot allocation math expects viewport rects to address identical texel rows on
        // all graphics APIs, matching the WebGL layout
        this.cookieRenderTarget = new RenderTarget({
            colorBuffer: this.cookieAtlas,
            depth: false,
            origin: RENDERTARGET_ORIGIN_BOTTOM
        });

        // available slots (of type Slot)
        this.slots = [];

        // current subdivision strategy - matches format of LightingParams.atlasSplit
        this.atlasSplit = [];

        // offsets to individual faces of a cubemap inside 3x3 grid in an atlas slot
        this.cubeSlotsOffsets = [
            new Vec2(0, 0),
            new Vec2(0, 1),
            new Vec2(1, 0),
            new Vec2(1, 1),
            new Vec2(2, 0),
            new Vec2(2, 1)
        ];

        // handles gap between slots
        this.scissorVec = new Vec4();

        this.allocateShadowAtlas(1);  // placeholder as shader requires it
        this.allocateCookieAtlas(1);  // placeholder as shader requires it
        this.allocateUniforms();
    }

    destroy() {
        this.destroyShadowAtlas();
        this.destroyCookieAtlas();
    }

    destroyShadowAtlas() {
        this.shadowAtlas?.destroy();
        this.shadowAtlas = null;
    }

    destroyCookieAtlas() {
        this.cookieAtlas?.destroy();
        this.cookieAtlas = null;

        this.cookieRenderTarget?.destroy();
        this.cookieRenderTarget = null;
    }

    allocateShadowAtlas(resolution, shadowType = SHADOW_PCF3_32F) {

        const existingFormat = this.shadowAtlas?.texture.format;
        const requiredFormat = shadowTypeInfo.get(shadowType).format;
        if (!this.shadowAtlas || this.shadowAtlas.texture.width !== resolution || existingFormat !== requiredFormat) {

            // content of atlas is lost, force re-render of static shadows
            this.version++;

            this.destroyShadowAtlas();
            this.shadowAtlas = ShadowMap.createAtlas(this.device, resolution, shadowType);

            // avoid it being destroyed by lights
            this.shadowAtlas.cached = true;

            // leave gap between individual tiles to avoid shadow / cookie sampling other tiles (enough for PCF5)
            // note that this only fades / removes shadows on the edges, which is still not correct - a shader clipping is needed?
            const scissorOffset = 4 / this.shadowAtlasResolution;
            this.scissorVec.set(scissorOffset, scissorOffset, -2 * scissorOffset, -2 * scissorOffset);
        }
    }

    allocateCookieAtlas(resolution) {

        // resize atlas
        if (this.cookieAtlas.width !== resolution) {

            this.cookieRenderTarget.resize(resolution, resolution);

            // content of atlas is lost, force re-render of static cookies
            this.version++;
        }
    }

    allocateUniforms() {
        this._shadowAtlasTextureId = this.device.scope.resolve('shadowAtlasTexture');
        this._shadowAtlasParamsId = this.device.scope.resolve('shadowAtlasParams');
        this._shadowAtlasParams = new Float32Array(2);

        this._cookieAtlasTextureId = this.device.scope.resolve('cookieAtlasTexture');
    }

    updateUniforms() {

        // shadow atlas texture
        const rt = this.shadowAtlas.renderTargets[0];
        const shadowBuffer = rt.depthBuffer;
        this._shadowAtlasTextureId.setValue(shadowBuffer);

        // shadow atlas params
        this._shadowAtlasParams[0] = this.shadowAtlasResolution;
        this._shadowAtlasParams[1] = this.shadowEdgePixels;
        this._shadowAtlasParamsId.setValue(this._shadowAtlasParams);

        // cookie atlas textures
        this._cookieAtlasTextureId.setValue(this.cookieAtlas);
    }

    subdivide(numLights, lightingParams) {

        let atlasSplit = lightingParams.atlasSplit;

        // if no user specified subdivision
        if (!atlasSplit) {

            // split to equal number of squares
            const gridSize = Math.ceil(Math.sqrt(numLights));
            atlasSplit = _tempArray2;
            atlasSplit[0] = gridSize;
            atlasSplit.length = 1;
        }

        // compare two arrays
        const arraysEqual = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);

        // if the split has changed, regenerate slots
        if (!arraysEqual(atlasSplit, this.atlasSplit)) {

            this.version++;
            this.slots.length = 0;

            // store current settings
            this.atlasSplit.length = 0;
            this.atlasSplit.push(...atlasSplit);

            // generate top level split
            const splitCount = this.atlasSplit[0];
            if (splitCount > 1) {
                const invSize = 1 / splitCount;
                for (let i = 0; i < splitCount; i++) {
                    for (let j = 0; j < splitCount; j++) {
                        const rect = new Vec4(i * invSize, j * invSize, invSize, invSize);
                        const nextLevelSplit = this.atlasSplit[1 + i * splitCount + j];

                        // if need to split again
                        if (nextLevelSplit > 1) {
                            for (let x = 0; x < nextLevelSplit; x++) {
                                for (let y = 0; y < nextLevelSplit; y++) {
                                    const invSizeNext = invSize / nextLevelSplit;
                                    const rectNext = new Vec4(rect.x + x * invSizeNext, rect.y + y * invSizeNext, invSizeNext, invSizeNext);
                                    this.slots.push(new Slot(rectNext));
                                }
                            }
                        } else {
                            this.slots.push(new Slot(rect));
                        }
                    }
                }
            } else {
                // single slot
                this.slots.push(new Slot(new Vec4(0, 0, 1, 1)));
            }

            // sort slots descending
            this.slots.sort((a, b) => {
                return b.size - a.size;
            });
        }
    }

    collectLights(localLights, lightingParams) {

        const cookiesEnabled = lightingParams.cookiesEnabled;
        const shadowsEnabled = lightingParams.shadowsEnabled;

        // get all lights that need shadows or cookies, if those are enabled
        let needsShadowAtlas = false;
        let needsCookieAtlas = false;
        const lights = _tempArray;
        lights.length = 0;

        const processLights = (list) => {
            for (let i = 0; i < list.length; i++) {
                const light = list[i];
                if (light.visibleThisFrame) {
                    const lightShadow = shadowsEnabled && light.castShadows;
                    const lightCookie = cookiesEnabled && !!light.cookie;

                    needsShadowAtlas ||= lightShadow;
                    needsCookieAtlas ||= lightCookie;

                    if (lightShadow || lightCookie) {
                        lights.push(light);
                    }
                }
            }
        };

        if (cookiesEnabled || shadowsEnabled) {
            processLights(localLights);
        }

        // sort lights by maxScreenSize - to have them ordered by atlas slot size
        lights.sort((a, b) => {
            return b.maxScreenSize - a.maxScreenSize;
        });

        if (needsShadowAtlas) {
            this.allocateShadowAtlas(this.shadowAtlasResolution, lightingParams.shadowType);
        }

        if (needsCookieAtlas) {
            this.allocateCookieAtlas(this.cookieAtlasResolution);
        }

        if (needsShadowAtlas || needsCookieAtlas) {
            this.subdivide(lights.length, lightingParams);
        }

        return lights;
    }

    // configure light to use assigned slot
    setupSlot(light, rect) {

        light.atlasViewport.copy(rect);

        const faceCount = light.numShadowFaces;
        for (let face = 0; face < faceCount; face++) {

            // setup slot for shadow and cookie
            if (light.castShadows || light._cookie) {

                _viewport.copy(rect);
                _scissor.copy(rect);

                // for spot lights in the atlas, make viewport slightly smaller to avoid sampling past the edges
                if (light._type === LIGHTTYPE_SPOT) {
                    _viewport.add(this.scissorVec);
                }

                // for cube map, allocate part of the slot
                if (light._type === LIGHTTYPE_OMNI) {

                    const smallSize = _viewport.z / 3;
                    const offset = this.cubeSlotsOffsets[face];
                    _viewport.x += smallSize * offset.x;
                    _viewport.y += smallSize * offset.y;
                    _viewport.z = smallSize;
                    _viewport.w = smallSize;

                    _scissor.copy(_viewport);
                }

                if (light.castShadows) {
                    const lightRenderData = light.getRenderData(null, face);
                    lightRenderData.shadowViewport.copy(_viewport);
                    lightRenderData.shadowScissor.copy(_scissor);
                }
            }
        }
    }

    // update texture atlas for a list of lights
    update(localLights, lightingParams) {

        // update texture resolutions
        this.shadowAtlasResolution = lightingParams.shadowAtlasResolution;
        this.cookieAtlasResolution = lightingParams.cookieAtlasResolution;

        this.faceAtlasEnabled = !!lightingParams.shadowFaceAtlas;

        if (this.faceAtlasEnabled) {
            this.updateFaceAtlas(localLights, lightingParams);
        } else {
            // the legacy path does not use per-face rectangles; drop any rects left by a
            // previous face-atlas session so no stale state can be read
            for (let i = 0; i < localLights.length; i++) {
                localLights[i]._shadowFaceRects = null;
            }
            this.updateLegacyAtlas(localLights, lightingParams);
        }

        this.updateUniforms();
    }

    // Validate the combination required by the per-face allocation path. Throws RangeError
    // before the atlas texture or any light state is modified.
    _validateFaceAtlasParams(lightingParams) {

        if (lightingParams.cookiesEnabled) {
            throw new RangeError('LightingParams.shadowFaceAtlas requires cookiesEnabled to be false');
        }

        const shadowKind = shadowTypeInfo.get(lightingParams.shadowType)?.kind;
        if (shadowKind !== 'PCF1' && shadowKind !== 'PCF3') {
            throw new RangeError(`LightingParams.shadowFaceAtlas only supports PCF1/PCF3 shadows, got shadowType ${lightingParams.shadowType}`);
        }
    }

    // Per-face allocation path: the quadtree buddy pool assigns an independent pixel
    // rectangle to every shadow face of spot/omni lights, driving the per-face viewport,
    // scissor and static-shadow redraw flags. Lights the pool rejects get no viewport and
    // therefore neither render nor sample old shadows, while their color still participates
    // in clustered lighting through LightsBuffer.
    updateFaceAtlas(localLights, lightingParams) {

        // reject unsupported combinations and invalid request inputs before any mutation
        this._validateFaceAtlasParams(lightingParams);

        const resolution = this.shadowAtlasResolution;

        // collect the visible lights that request shadow faces
        const lights = [];
        for (let i = 0; i < localLights.length; i++) {
            const light = localLights[i];
            if (light.visibleThisFrame && lightingParams.shadowsEnabled && light.castShadows) {
                lights.push(light);
            }
        }

        // request mapping per the task contract: stable light id, type from the light,
        // face size from the light's shadow resolution, priority from screen size
        const requests = new Array(lights.length);
        for (let i = 0; i < lights.length; i++) {
            const light = lights[i];
            requests[i] = {
                id: light.id,
                type: light._type === LIGHTTYPE_SPOT ? 'spot' : 'omni',
                faceSize: light.shadowResolution,
                priority: light.maxScreenSize
            };
        }

        // a resolution change rebuilds the pool; the fresh pool reports every winner as
        // moved, which forces a full static shadow redraw
        const resolutionChanged = !this.shadowFaceAtlasPool || this.shadowFaceAtlasPool.resolution !== resolution;
        let pool = this.shadowFaceAtlasPool;
        if (resolutionChanged) {
            pool = new ShadowFaceAtlas(resolution, SHADOW_FACE_ATLAS_MIN_SIZE);
        }

        // the allocator validates the whole batch atomically and only then mutates its
        // pool; a RangeError here leaves all light/atlas state untouched
        const result = pool.update(requests);
        this.shadowFaceAtlasPool = pool;

        // (re)create the atlas texture at the requested resolution and shadow format;
        // this increments `version` when the texture is actually recreated
        this.allocateShadowAtlas(resolution, lightingParams.shadowType);

        const lightsById = new Map();
        for (let i = 0; i < localLights.length; i++) {
            lightsById.set(localLights[i].id, localLights[i]);
        }

        // clear per-frame allocation state for every local light first, so rejected and
        // absent lights cannot keep rendering or sampling their previous rectangles
        for (let i = 0; i < localLights.length; i++) {
            const light = localLights[i];
            light.atlasViewportAllocated = false;
            light._shadowFaceRects = null;
        }

        const movedIds = new Set(result.moved);

        for (let i = 0; i < result.allocations.length; i++) {
            const allocation = result.allocations[i];
            const light = lightsById.get(allocation.id);
            if (!light) {
                continue;
            }

            light.atlasViewportAllocated = true;
            light._shadowMap = this.shadowAtlas;

            // owned pixel rectangles in the engine's fixed face order
            const rects = allocation.faces.map(face => [face[0], face[1], face[2]]);
            light._shadowFaceRects = rects;

            // drive every face's shadow viewport and scissor from its own rectangle
            const faceCount = light.numShadowFaces;
            const edgePixels = this.shadowEdgePixels;
            for (let face = 0; face < faceCount; face++) {
                const rect = rects[face];
                let vx = rect[0];
                let vy = rect[1];
                let vs = rect[2];

                if (light._type === LIGHTTYPE_SPOT) {
                    // Spot keeps the actual shadowMatrix path (no axis face remap). Its
                    // cone edge maps to the rectangle border, so inset the viewport by the
                    // edge margin (mirroring the legacy slot guard) to keep PCF taps inside
                    // this block and away from neighboring allocations. The scissor stays
                    // on the full allocated rectangle.
                    if (vs > 2 * edgePixels + 2) {
                        vx += edgePixels;
                        vy += edgePixels;
                        vs -= 2 * edgePixels;
                    }
                }

                const lightRenderData = light.getRenderData(null, face);
                lightRenderData.shadowViewport.set(vx / resolution, vy / resolution, vs / resolution, vs / resolution);
                lightRenderData.shadowScissor.set(rect[0] / resolution, rect[1] / resolution, rect[2] / resolution, rect[2] / resolution);
            }

            // static shadow redraw decision: new/moved/resized allocation or atlas resize.
            // Unchanged keepers are not flagged even if the request array order differs.
            if (resolutionChanged || movedIds.has(allocation.id)) {
                light.atlasSlotUpdated = true;
                light.atlasVersion = this.version;
            } else {
                light.atlasSlotUpdated = false;
            }
        }

        // rejected lights stay unallocated (the clear above already removed their rects)
        for (let i = 0; i < result.rejected.length; i++) {
            const light = lightsById.get(result.rejected[i]);
            if (light) {
                light.atlasViewportAllocated = false;
                light._shadowFaceRects = null;
                light.atlasSlotUpdated = false;
            }
        }
    }

    // assign a slot to the light
    assignSlot(light, slotIndex, slotReassigned) {

        light.atlasViewportAllocated = true;

        const slot = this.slots[slotIndex];
        slot.lightId = light.id;
        slot.used = true;

        // slot is reassigned (content needs to be updated)
        if (slotReassigned) {
            light.atlasSlotUpdated = true;
            light.atlasVersion = this.version;
            light.atlasSlotIndex = slotIndex;
        }
    }

    // legacy fixed 3x3 slot subdivision path, used when LightingParams.shadowFaceAtlas
    // is false and for all non-clustered-adjacent original behavior
    updateLegacyAtlas(localLights, lightingParams) {

        // update texture resolutions
        this.shadowAtlasResolution = lightingParams.shadowAtlasResolution;
        this.cookieAtlasResolution = lightingParams.cookieAtlasResolution;

        // collect lights requiring atlas
        const lights = this.collectLights(localLights, lightingParams);
        if (lights.length > 0) {

            // mark all slots as unused
            const slots = this.slots;
            for (let i = 0; i < slots.length; i++) {
                slots[i].used = false;
            }

            // assign slots to lights
            // The slot to light assignment logic:
            // - internally the atlas slots are sorted in the descending order (done when atlas split changes)
            // - every frame all visible lights are sorted by their screen space size (this handles all cameras where lights
            //   are visible using max value)
            // - all lights in this order get a slot size from the slot list in the same order. Care is taken to not reassign
            //   slot if the size of it is the same and only index changes - this is done using two pass assignment
            const assignCount = Math.min(lights.length, slots.length);

            // first pass - preserve allocated slots for lights requiring slot of the same size
            for (let i = 0; i < assignCount; i++) {
                const light = lights[i];

                if (light.castShadows) {
                    light._shadowMap = this.shadowAtlas;
                }

                // if currently assigned slot is the same size as what is needed, and was last used by this light, reuse it
                const previousSlot = slots[light.atlasSlotIndex];
                if (light.atlasVersion === this.version && light.id === previousSlot?.lightId) {
                    const previousSlot = slots[light.atlasSlotIndex];
                    if (previousSlot.size === slots[i].size && !previousSlot.used) {
                        this.assignSlot(light, light.atlasSlotIndex, false);
                    }
                }
            }

            // second pass - assign slots to unhandled lights
            let usedCount = 0;
            for (let i = 0; i < assignCount; i++) {

                // skip already used slots
                while (usedCount < slots.length && slots[usedCount].used) {
                    usedCount++;
                }

                const light = lights[i];
                if (!light.atlasViewportAllocated) {
                    this.assignSlot(light, usedCount, true);
                }

                // set up all slots
                const slot = slots[light.atlasSlotIndex];
                this.setupSlot(light, slot.rect);
            }
        }

        this.updateUniforms();
    }
}

export { LightTextureAtlas };
