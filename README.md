# PlayCanvas Engine — Per-Face Shadow Atlas Allocation

This task environment adds an optional **per-face allocation path** for the clustered
lighting shadow atlas, alongside the original fixed 3×3 slot layout.

## Switch

`LightingParams.shadowFaceAtlas` (boolean, default `false`).

```js
const lighting = new LightingParams(true, device.maxTextureSize, () => {});
lighting.shadowAtlasResolution = 256;   // square atlas side in pixels (power of two)
lighting.cookiesEnabled = false;         // required by the per-face path
lighting.shadowType = SHADOW_PCF3_32F;   // PCF1 / PCF3 only
lighting.shadowFaceAtlas = true;         // opt in
```

* `false` (default): the legacy `LightTextureAtlas` slot subdivision and the original
  GLSL/WGSL 3×3 cube-tile addressing are used, unchanged.
* `true`: `LightTextureAtlas.update()` drives a `ShadowFaceAtlas` quadtree buddy pool
  that assigns an independent pixel rectangle to every shadow face of each spot/omni
  light.

The opt-in path is only supported with `cookiesEnabled === false` and PCF1/PCF3 shadow
types (`SHADOW_PCF1_32F`, `SHADOW_PCF3_32F`, `SHADOW_PCF1_16F`, `SHADOW_PCF3_16F`).
Any other combination makes `LightTextureAtlas.update()` throw a `RangeError` **before**
the atlas texture or any light state is modified. Requests that do not satisfy the
allocator contract (bad `id`, non-power-of-two or out-of-range `faceSize`, non-finite
`priority`, duplicate ids, …) also throw `RangeError` and leave all previous state intact.

Non-clustered rendering never calls the atlas update and keeps its per-light shadow
maps and original behavior.

## Allocator: `src/scene/lighting/shadow-face-atlas.js`

```js
import { ShadowFaceAtlas } from './src/scene/lighting/shadow-face-atlas.js';

const pool = new ShadowFaceAtlas(resolution, minFaceSize); // both positive powers of two;
                                                           // minFaceSize >= 16, resolution >= minFaceSize
const snapshot = pool.update([
    { id: 1, type: 'spot', faceSize: 16, priority: 1.0 },
    { id: 2, type: 'omni', faceSize: 32, priority: 2.0 }
]);
// snapshot = { allocations, rejected, moved }
// allocation = { id, faces: [[x, y, size], ...] }  // pixel rects, engine face order
pool.get(id); // owned copy of one allocation, or null
```

Rules implemented by the pool:

* The pool is a square **quadtree buddy block pool** rooted at `resolution × resolution`;
  the smallest allocatable block is `minFaceSize` (the pipeline uses 16).
* `type: 'spot'` owns **one** face; `type: 'omni'` owns **six** faces in the engine's
  fixed face order (`0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z`).
* Lights still present with an unchanged `faceSize` (and type) are **preserved whole**
  first — keepers are never evicted and never auto-downgraded.
* Lights that disappeared or changed size are recycled first; freed leaves are merged
  with free buddy siblings up the quadtree.
* The remaining lights are allocated in **`priority` descending, then `id` ascending**
  order.
* Each face takes the **smallest free block that fits** its `faceSize`; blocks of the
  same size are chosen by **`y` then `x`**; splitting a larger block descends through
  the same y-then-x child order.
* An omni's six faces are one transaction: if all six cannot be placed, the temporary
  occupation of that light is rolled back and the whole light is recorded in
  `rejected`. A rejected light gets no viewport and therefore neither renders into nor
  samples old shadow data; its color still participates in clustered lighting.
* `moved` lists, sorted by id, the ids that are newly successful relative to the last
  committed result or whose face rectangles changed (including atlas resolution
  rebuilds). `allocations` and `rejected` are sorted by id as well.
* Returned snapshots (and `get()` results) are owned deep copies: mutating them never
  affects later results. Invalid input throws `RangeError` and preserves all old state.

### Pipeline wiring

For every visible shadow-casting local light the atlas builds a request with
`id = light.id`, `type` mapped from the light type, `faceSize = light.shadowResolution`,
`priority = light.maxScreenSize`, and the pool minimum face size fixed at 16. The result
drives, per face:

* `LightRenderData.shadowViewport` / `shadowScissor` (normalized `[x/R, y/R, s/R, s/R]`),
* the static-shadow redraw flag `light.atlasSlotUpdated` (set only for moved/new/resized
  allocations or atlas resolution changes — a different request array order alone never
  redraws a stable allocation),
* `ShadowRendererLocal`'s omni culling camera field of view,
* the six independently addressable rectangle columns uploaded by `LightsBuffer`
  (`CLUSTER_TEXTURE_FACE_RECT_0..5`, each `vec4(x, y, size, 0)` in atlas pixels).

When `shadowAtlasResolution` changes the pool is rebuilt and every successful light is
flagged for a full static shadow redraw; the atlas texture is recreated as usual.

## Face coordinates and shader addressing

For a face rectangle of pixel side `s` and `shadowEdgePixels = e` (the atlas uniform
`shadowAtlasParams.y`, default 3):

* The shadow capture camera uses the widened half-angle whose tangent is
  `tan(halfFov) = s / (s - 2e)`, i.e.
  `fov = 2 · atan(s / (s - 2e))` degrees for the square omni faces.
* The nominal cubemap face coordinate `uv ∈ [0, 1]` produced by dominant-axis face
  selection is inset into the captured area:

  ```
  uv' = e / s + (1 - 2e / s) · uv
  ```

* `uv'` is then placed into the selected face's own rectangle:

  ```
  atlasUV = rect.originUV + uv' · rect.sizeUV
  rect.originUV = (x / R, y / R),  rect.sizeUV = (s / R, s / R)
  ```

The `e`-pixel inset keeps PCF1/PCF3 taps (which span roughly one atlas texel around the
coordinate) inside the face rectangle, so they can never read a neighboring block.
The GLSL and WGSL clustered shadow variants implement this under the
`CLUSTER_SHADOW_FACE_ATLAS` define (`getFaceAtlasCoordinates` /
`getShadowOmniFaceAtlasPCF1|PCF3`); the legacy `getCubemapAtlasCoordinates` 3×3 path
and the old cookie/shader conventions are untouched when the switch is off. Spot lights
continue to use their real `shadowMatrix` and cone cull camera; their `shadowScissor`
covers the allocated rectangle while their `shadowViewport` is inset by `e` pixels (the
same PCF guard the legacy slot path used) so cone-edge PCF taps stay inside the block.

## Tests and example

* `test/scene/shadow-face-atlas.target.mjs` — target suite exporting
  `{ group, name, run(check) }` cases for the `allocator`, `pipeline` and `shader`
  groups. It exercises the real `Light`, `GraphNode`, `NullGraphicsDevice`,
  `LightTextureAtlas`, `LightsBuffer` and `ShadowRendererLocal`, and generates the real
  GLSL/WGSL StandardMaterial clustered PCF1/PCF3 variants through the engine shader
  pipeline and preprocessor.
* `examples/shadow-face-atlas.mjs <output-dir>` — runs four production-allocator frames
  (including one rejection and one recycle) and writes `atlas.json`.
* `node task_support/run.mjs target` runs the fixed API consumer, the three target
  groups, the example and the original atlas baseline.
