/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2012-2018 DragonBones team and other contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef DRAGONBONES_ARMATURE_LAYERED_DEFORM_BLEND_H
#define DRAGONBONES_ARMATURE_LAYERED_DEFORM_BLEND_H

#include "../core/DragonBones.h"

#include <cstddef>
#include <vector>

DRAGONBONES_NAMESPACE_BEGIN

class Armature;

/**
 * @internal
 * - Per-instance layered FFD blending for an {@link Armature}.
 *
 * When `Armature::setLayeredDeformBlending(true)` is enabled, the FFD tracks of
 * several animation states that drive the same mesh are reduced together instead
 * of the last traversed track overwriting the shared `DeformVertices` array.
 *
 * The reduction is performed on the real update chain: each
 * `DeformTimelineState` keeps its own independently sampled values, this
 * blender gathers the eligible states for the mesh that is displayed after the
 * normal display rules have run, applies the layer/weight allocation rule and
 * submits the final vector to `DeformVertices`, which `Slot::_updateMesh`
 * consumes on its first call of the frame.
 *
 * Mesh identity is the pair `(DragonBonesData*, VerticesData::offset)`; a slot
 * name or a vertices offset alone is never treated as the same mesh.
 *
 * The layer rule (layers are processed from high to low, initial remaining
 * weight `R = 1`):
 *
 * ```
 * S = sum(weight * fadeProgress) of the eligible states in this layer
 * if S > 0:
 *     result += R * min(1, S) * normalize(layer samples by their weights)
 *     R *= 1 - min(1, S)
 * ```
 *
 * Layers whose weight sum is `0` are skipped. The weight mass that is not
 * allocated to any contributor stays zero deformation. Additive states never
 * enter this path.
 *
 * The blender owns only per-armature scratch storage; it never modifies shared
 * `DragonBonesData`, packed arrays or animation key data.
 *
 * @version DragonBones 5.6 (task extension)
 * @language en_US
 */
class LayeredDeformBlender
{
public:
    LayeredDeformBlender();
    ~LayeredDeformBlender();

    /**
     * - Release all scratch state. Called when the owning Armature is cleared,
     *   disposed or returned to the object pool.
     */
    void clear();

    /**
     * - Run one complete layered FFD reduction for every mesh slot of the
     *   armature. Invoked from `Animation::advanceTime` after every animation
     *   state has sampled the current advance.
     */
    void apply(Armature* armature);

    /**
     * - Expand one packed deform track sample into a full mesh deform buffer.
     *
     * The packed track layout is the same one used by
     * `DeformTimelineState` (sparse front/middle/back segments):
     * ```
     * [0, valueOffset)                        fixed front values
     * [valueOffset, valueOffset + valueCount)  interpolated track result
     * [valueOffset + valueCount, deformCount) fixed back values
     * ```
     * The indexing intentionally mirrors the legacy direct-apply code so
     * packed sparse segments, constant tracks and full JSON segments all reduce
     * through the same expansion.
     */
    static void expandTrackSample(
        const float* interpolated,
        std::size_t interpolatedCount,
        const float* packedFrames,
        std::size_t frameFloatOffset,
        std::size_t valueOffset,
        std::size_t valueCount,
        std::size_t deformCount,
        std::vector<float>& out
    );

private:
    struct Participant
    {
        unsigned layer;
        float weight;
        std::vector<float> sample;
    };

    std::vector<Participant> _participants;
    std::vector<float> _result;
    std::vector<float> _sample;
};

DRAGONBONES_NAMESPACE_END

#endif // DRAGONBONES_ARMATURE_LAYERED_DEFORM_BLEND_H
