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
#include "LayeredDeformBlend.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "../animation/Animation.h"
#include "../animation/AnimationState.h"
#include "../animation/TimelineState.h"
#include "../model/DragonBonesData.h"
#include "../model/DisplayData.h"
#include "Armature.h"
#include "Bone.h"
#include "DeformVertices.h"
#include "Slot.h"

DRAGONBONES_NAMESPACE_BEGIN

LayeredDeformBlender::LayeredDeformBlender()
{
}

LayeredDeformBlender::~LayeredDeformBlender()
{
    clear();
}

void LayeredDeformBlender::clear()
{
    _participants.clear();
    _result.clear();
    _sample.clear();
}

void LayeredDeformBlender::expandTrackSample(
    const float* interpolated,
    std::size_t interpolatedCount,
    const float* packedFrames,
    std::size_t frameFloatOffset,
    std::size_t valueOffset,
    std::size_t valueCount,
    std::size_t deformCount,
    std::vector<float>& out
)
{
    out.assign(deformCount, 0.0f);

    for (std::size_t i = 0; i < deformCount; ++i)
    {
        if (i < valueOffset)
        {
            // Fixed front segment.
            out[i] = packedFrames != nullptr ? packedFrames[frameFloatOffset + i] : 0.0f;
        }
        else if (i < valueOffset + valueCount)
        {
            // Interpolated segment owned by this track.
            const std::size_t valueIndex = i - valueOffset;
            out[i] = (interpolated != nullptr && valueIndex < interpolatedCount)
                ? interpolated[valueIndex]
                : 0.0f;
        }
        else
        {
            // Fixed back segment. The offset math is identical to the legacy
            // DeformTimelineState direct-apply expansion.
            out[i] = packedFrames != nullptr ? packedFrames[frameFloatOffset + i - valueCount] : 0.0f;
        }
    }
}

void LayeredDeformBlender::apply(Armature* armature)
{
    if (armature == nullptr || !armature->getLayeredDeformBlending())
    {
        return;
    }

    Animation* animation = armature->getAnimation();
    if (animation == nullptr)
    {
        return;
    }

    const std::vector<AnimationState*>& states = animation->getStates();

    for (Slot* slot : armature->getSlots())
    {
        if (slot == nullptr)
        {
            continue;
        }

        DeformVertices* deformVertices = slot->_deformVertices;
        if (deformVertices == nullptr || deformVertices->verticesData == nullptr)
        {
            continue;
        }

        // Mesh identity: the shared DragonBonesData plus the mesh vertices
        // offset. The slot name and offset alone are not enough.
        const VerticesData* verticesData = deformVertices->verticesData;
        DragonBonesData* meshData = verticesData->data;
        const unsigned meshOffset = verticesData->offset;
        const std::size_t vertexCount = deformVertices->vertices.size();
        if (vertexCount == 0)
        {
            continue;
        }

        _participants.clear();

        for (AnimationState* state : states)
        {
            if (state == nullptr)
            {
                continue;
            }

            // Additive states keep their other channels and do not join the
            // layered FFD reduction.
            if (state->additiveBlending)
            {
                continue;
            }

            // The state must control slot display properties.
            if (!state->displayControl)
            {
                continue;
            }

            // The slot's parent bone must pass the state bone mask.
            Bone* parentBone = slot->getParent();
            if (parentBone == nullptr || !state->containsBoneMask(parentBone->getName()))
            {
                continue;
            }

            // The slot display controller must allow this state (same rule as
            // the slot timeline update loop in AnimationState).
            const std::string& displayController = slot->displayController;
            if (
                !displayController.empty() &&
                displayController != state->name &&
                displayController != state->group
            )
            {
                continue;
            }

            // Participant weight is weight * fadeProgress. Only finite,
            // non-negative weights are supported; invalid values contribute 0.
            float participantWeight = state->weight * state->getFadeProgress();
            if (!std::isfinite(participantWeight) || participantWeight < 0.0f)
            {
                participantWeight = 0.0f;
            }

            // Find the independent sample of this state's FFD track that targets
            // exactly the mesh currently displayed by the slot.
            DeformTimelineState* matchingTrack = nullptr;
            const std::vector<SlotTimelineState*>& slotTimelines = state->getSlotTimelineStates();
            for (SlotTimelineState* timeline : slotTimelines)
            {
                if (timeline == nullptr || timeline->slot != slot)
                {
                    continue;
                }

                if (!timeline->isDeformTimelineState())
                {
                    continue;
                }

                DeformTimelineState* deformTrack = static_cast<DeformTimelineState*>(timeline);
                if (deformTrack->matchesLayeredMesh(meshData, meshOffset))
                {
                    matchingTrack = deformTrack;
                    break;
                }
            }

            if (matchingTrack != nullptr)
            {
                // Each track samples into its own buffer first; reduction only
                // happens after every track has been sampled.
                matchingTrack->copyLayeredSample(_sample, vertexCount);
            }
            else if (state->resetToPose)
            {
                // A resetToPose state without an explicit FFD track for the
                // current mesh joins as a zero-deformation participant so its
                // weight still occupies layer allocation.
                _sample.assign(vertexCount, 0.0f);
            }
            else
            {
                // States without an FFD track do not claim any blending weight.
                continue;
            }

            _participants.emplace_back();
            Participant& participant = _participants.back();
            participant.layer = state->layer;
            participant.weight = participantWeight;
            participant.sample.swap(_sample);
        }

        // High layers first. The state vector is already layer ordered with
        // creation order inside a layer, but a stable sort makes the reduction
        // independent of any reordering of state creation.
        std::stable_sort(
            _participants.begin(),
            _participants.end(),
            [](const Participant& a, const Participant& b) {
                return a.layer > b.layer;
            }
        );

        _result.assign(vertexCount, 0.0f);

        float remainingWeight = 1.0f; // R
        for (std::size_t layerBegin = 0; layerBegin < _participants.size(); )
        {
            std::size_t layerEnd = layerBegin + 1;
            float layerWeightSum = _participants[layerBegin].weight; // S

            while (
                layerEnd < _participants.size() &&
                _participants[layerEnd].layer == _participants[layerBegin].layer
            )
            {
                layerWeightSum += _participants[layerEnd].weight;
                ++layerEnd;
            }

            // A layer with total weight 0 is skipped entirely.
            if (std::isfinite(layerWeightSum) && layerWeightSum > 0.0f)
            {
                const float layerCoverage = std::min(1.0f, layerWeightSum); // min(1, S)
                const float layerGain = remainingWeight * layerCoverage;    // R * min(1, S)
                const float inverseSum = 1.0f / layerWeightSum;

                for (std::size_t i = layerBegin; i < layerEnd; ++i)
                {
                    const Participant& participant = _participants[i];
                    const float normalizedWeight = participant.weight * inverseSum; // w / S
                    const float contributionWeight = layerGain * normalizedWeight;

                    for (std::size_t vertex = 0; vertex < vertexCount; ++vertex)
                    {
                        _result[vertex] += contributionWeight * participant.sample[vertex];
                    }
                }

                remainingWeight *= (1.0f - layerCoverage); // R *= 1 - min(1, S)
            }

            layerBegin = layerEnd;
        }

        // No participants leaves _result all zero, which clears any residue of
        // the previous frame. Submission reports whether the mesh changed so
        // Slot can skip a duplicate upload when the result is identical.
        deformVertices->submitLayeredDeform(_result);
    }
}

DRAGONBONES_NAMESPACE_END
