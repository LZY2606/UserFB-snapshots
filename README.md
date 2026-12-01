# DragonBones C++ Runtime
[中文 README](./README-zh_CN.md)
## [DragonBones common library](./DragonBones/)
## Highly suggest use [DragonBones Pro](http://www.dragonbones.com/) to create aniamtion.

## Supported engines
* [Cocos2d-x](http://cocos2d-x.org/) - [How to use DragoBones in Cocos2d-x](./Cocos2DX_3.x/)
* [SFML](https://www.sfml-dev.org/) - [How to use DragoBones in SFML](./SFML/)

## To learn more about
* [DragonBones offical website](http://www.dragonbones.com/)

## Online demos
[![PerformanceTest](https://dragonbones.github.io/demo/demos.jpg)](https://github.com/DragonBones/Demos)

## Layered Deform Blending (FFD)

By default DragonBones keeps the original FFD behavior: when several animation
states drive the same mesh, each `DeformTimelineState` writes the shared
`DeformVertices` array in traversal order, so the last state visited overwrites
the deformation contributed by the others.

An opt-in per-`Armature` feature replaces that overwrite with a real layer and
weight reduction on the normal update chain
(`Animation` -> `AnimationState` -> `DeformTimelineState` ->
`LayeredDeformBlender` -> `DeformVertices` -> `Slot::_updateMesh`):

```cpp
armature->setLayeredDeformBlending(true);          // default is false
if (armature->getLayeredDeformBlending()) { ... }
```

* Only non-additive states that pass the slot's `displayControl` /
  `Slot::displayController` gate and whose slot parent bone passes the state
  bone mask participate.
* A participant weight is `AnimationState::weight * AnimationState::fadeProgress`
  (finite, non-negative). A `resetToPose = true` state without an explicit FFD
  track for the currently displayed mesh joins as a zero-deformation
  participant; other track-less states claim no weight. Additive states keep
  their other channels and do not use this FFD path.
* Layers are processed from high to low with remaining weight `R = 1`. For a
  layer whose summed weight is `S > 0`, the layer contributes
  `R * min(1, S) *` (its samples normalized by weight inside the layer), then
  `R *= 1 - min(1, S)`; an all-zero layer (`S == 0`) is skipped and the
  unallocated weight stays zero deformation. Same-layer creation order does not
  change the result.
* Each track samples into its own independent buffer first; only the final
  reduced vector is submitted to the mesh. Constant tracks, stopped playback,
  `advanceTime(0)`, and weight/fade/display-only changes all resubmit the
  correct result. A display-track switch inside one `advanceTime` resolves the
  final display first and composites only that display's mesh in the same
  call; with no participants the mesh FFD is zeroed instead of keeping the
  previous frame.
* Mesh identity is the pair `(DragonBonesData*, VerticesData::offset)` — a slot
  name or a vertices offset alone never identifies a mesh. Skinned (weighted)
  and unskinned meshes, packed sparse front/middle/back segments and linear
  interpolation are all handled through the same expansion.
* `Slot::_updateMesh` receives the final deformation on its first call of the
  frame; identical results skip the duplicate upload. The blending state is
  owned by the Armature instance and cleared on dispose / object-pool reuse;
  two Armatures sharing one `DragonBonesData` never share blend state.

### Blending and cache boundaries

* The switch changes only this Armature instance. It does not restart an
  animation and does not reset animation time; the new mode takes effect from
  the next `advanceTime` call (including `advanceTime(0)`). Turning it off
  restores the legacy last-writer FFD chain.
* Shared `DragonBonesData`, packed arrays, animation keys and the shared asset
  cache (`Armature::cacheFrameRate` / `AnimationData` frame caches) are never
  modified and the shared cache is never globally disabled. A layered instance
  only bypasses the same-cache-frame update skip for its own bone/slot/FFD
  chain so weight, fade and display changes are recomputed; other instances and
  the shared cached assets keep using the cache.

See `examples/layered_deform.cpp` for a headless two-action mixing example that
writes `LAYERED_FFD` frames to an output file, and
`tests/layered_deform_target.cpp` for the mix / topology / publication cases.
The core reduction lives in
`DragonBones/src/dragonBones/armature/LayeredDeformBlend.h/.cpp`.

Copyright (c) 2012-2018 The DragonBones team and other contributors.
