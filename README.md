This workspace contains the glTF loader, scene, animation, mesh and renderer source closure from ClayGL. Source modules are loaded directly by Node using task_support/loader.mjs; no build or npm installation is required.

Run `bash task_support/run.sh baseline` for the original loader/TRS and real skin palette upload entry. This headless check does not create a WebGL context or verify pixels.

Run `bash task_support/run.sh target` after adding the requested feature, test and example. Baseline describes the original missing feature and is a starting-state diagnostic, not a target requirement.

## Morph targets

The glTF loader now plays morph-target (blend-shape) animations. POSITION,
NORMAL and TANGENT primitives are supported; target values are deltas relative
to the base shape, missing attributes count as zero, and dense or sparse
accessors (including a zero-base accessor without a bufferView, with 8/16/32
bit sparse indices) are accepted.

Each node that references a morphable mesh owns an independent weight array
and a private writable geometry. The shared base shape, target deltas, indices
and glTF input buffers are never mutated. All primitives under one node share
that node's weights; a second node referencing the same mesh keeps its own.

```js
const result = new clay.loader.GLTF().parse(json, buffers);
const node = result.nodes[0];

// Replace the whole weight set (finite numbers; negatives and >1 allowed).
// Throws RangeError on a wrong length or a non-finite value, keeping the
// previous weights untouched.
node.setMorphWeights([0.4, 0]);
node.getMorphWeights();          // -> new array, a copy
result.scene.update();           // draw attributes are now ready for render
```

After `setMorphWeights`, the next `scene.update()` recomputes the bind-space
draw attributes (position = base + sum(weight * delta), normalized normals,
Gram-Schmidt tangents that keep the base `w`), updates the instance bounding
box and marks the existing geometry buffers dirty for re-upload — no new
`Geometry` is created. Positions are morphed before the existing skinning and
`offsetMatrix` path, so world-space positions are never skinned twice.

Animation channels with `target.path = "weights"` drive the same API. Sampler
times are glTF seconds while `clip.setTime` keeps using milliseconds; STEP,
LINEAR and CUBICSPLINE are all supported, with cubic tangents scaled by the
adjacent key span in seconds. TRS channels behave as before.

See `example/morph-target.mjs` for a runnable headless demo and
`test/morph-target.mjs` for the loader, sampling and skinning coverage.
