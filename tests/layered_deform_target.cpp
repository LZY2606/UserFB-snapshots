// Layered FFD blending target tests.
//
// This file is linked with task_support/driver.c (which owns main and the
// task_cases runner). It exports task_cases / task_case_count and defines no
// main. The three groups (mix, topology, publication) build real DragonBones
// armatures through task_support/headless.h, drive the production update
// chain, and independently recompute the layer/weight reduction.
#include "task_support/check.h"
#include "task_support/headless.h"
#include "dragonBones/armature/LayeredDeformBlend.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace dragonBones;

namespace {

constexpr float kEps = 1.0e-4f;

bool nearFloat(float actual, float expected, float eps = kEps)
{
    return std::isfinite(actual) && std::fabs(actual - expected) <= eps;
}

std::string readFile(const char* path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        return std::string();
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------------------
// Recording slot / factory: the production Slot::_updateMesh callback captures
// the FINAL deform array the chain hands to the renderer. It does not replace
// sampling or blending; it only observes the real production callback.
// ---------------------------------------------------------------------------
struct RecordingSlot : task_support::Slot
{
    BIND_CLASS_TYPE_A(RecordingSlot);

public:
    std::vector<std::vector<float>> captures;

    void _updateMesh() override
    {
        task_support::Slot::_updateMesh();
        if (_deformVertices != nullptr)
        {
            captures.push_back(_deformVertices->vertices);
        }
    }

protected:
    void _onClear() override
    {
        task_support::Slot::_onClear();
        captures.clear();
    }
};

struct RecordingFactory : task_support::Factory
{
    dragonBones::Slot* _buildSlot(
        const BuildArmaturePackage& /*dataPackage*/,
        const SlotData* slotData,
        Armature* armature
    ) const override
    {
        auto* slot = BaseObject::borrowObject<RecordingSlot>();
        slot->init(slotData, armature, slot, slot);
        return slot;
    }
};

struct BuiltArmature
{
    RecordingFactory* factory = nullptr;
    Armature* armature = nullptr;
    RecordingSlot* slot = nullptr;
};

BuiltArmature buildRecordingArmature(RecordingFactory& factory, const char* json, const char* dataName)
{
    if (factory.getDragonBonesData(dataName) == nullptr)
    {
        factory.parseDragonBonesData(json, dataName);
    }

    Armature* armature = factory.buildArmature("rig", dataName);
    RecordingSlot* slot = nullptr;
    if (armature != nullptr)
    {
        slot = static_cast<RecordingSlot*>(armature->getSlot("mesh"));
        armature->setLayeredDeformBlending(true);
    }
    return { &factory, armature, slot };
}

void disposeBuilt(BuiltArmature& built)
{
    if (built.armature != nullptr && built.factory != nullptr)
    {
        built.armature->dispose();
        built.factory->runtime.advanceTime(0.0f);
    }
    built.armature = nullptr;
    built.slot = nullptr;
}

const std::vector<float>& finalVertices(const BuiltArmature& built)
{
    return built.slot->_deformVertices->vertices;
}

// ---------------------------------------------------------------------------
// Fixtures.
// ---------------------------------------------------------------------------

// One unskinned triangle mesh "m0" (6 deform components) on slot "mesh".
// a=2, b=6, top=20, hi=10, lo=4 constants; "ramp" interpolates 0 -> 8;
// "boneOnly" has only a bone track and triggers the resetToPose zero path.
const char* const MIX_JSON = R"JSON(
{"version":"5.5","compatibleVersion":"5.5","name":"layerfix","frameRate":24,
"armature":[{"name":"rig","type":"Armature","frameRate":24,
"bone":[{"name":"root"},{"name":"tip","parent":"root","transform":{"x":2}}],
"slot":[{"name":"mesh","parent":"tip","displayIndex":0}],
"skin":[{"name":"default","slot":[{"name":"mesh","display":[
{"name":"m0","type":"mesh","vertices":[0,0,2,0,0,2],"uvs":[0,0,1,0,0,1],"triangles":[0,1,2]}
]}]}],
"animation":[
{"name":"a","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[
{"duration":12,"tweenEasing":0,"vertices":[2,0,2,0,2,0]},
{"duration":12,"tweenEasing":0,"vertices":[2,0,2,0,2,0]}]}]},
{"name":"b","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[
{"duration":12,"tweenEasing":0,"vertices":[6,0,6,0,6,0]},
{"duration":12,"tweenEasing":0,"vertices":[6,0,6,0,6,0]}]}]},
{"name":"top","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[20,0,20,0,20,0]}]}]},
{"name":"hi","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[10,0,10,0,10,0]}]}]},
{"name":"lo","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[4,0,4,0,4,0]}]}]},
{"name":"ramp","duration":24,"playTimes":0,"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[
{"duration":12,"tweenEasing":0,"vertices":[0,0,0,0,0,0]},
{"duration":12,"tweenEasing":0,"vertices":[8,0,8,0,8,0]}]}]},
{"name":"boneOnly","duration":24,"playTimes":0,"bone":[{"name":"root","translateFrame":[
{"duration":12,"tweenEasing":0,"x":0,"y":0},
{"duration":12,"tweenEasing":0,"x":10,"y":0}]}]}
]}]}
)JSON";

// Two mesh displays in one slot with distinct vertices offsets and FFD tracks
// for both, plus a displayFrame track switching index 0 -> 1 at t=0.5s.
const char* const SWITCH_JSON = R"JSON(
{"version":"5.5","compatibleVersion":"5.5","name":"switchfix","frameRate":24,
"armature":[{"name":"rig","type":"Armature","frameRate":24,
"bone":[{"name":"root"},{"name":"tip","parent":"root","transform":{"x":2}}],
"slot":[{"name":"mesh","parent":"tip","displayIndex":0}],
"skin":[{"name":"default","slot":[{"name":"mesh","display":[
{"name":"m0","type":"mesh","vertices":[0,0,2,0,0,2],"uvs":[0,0,1,0,0,1],"triangles":[0,1,2]},
{"name":"m1","type":"mesh","vertices":[10,0,12,0,10,2],"uvs":[0,0,1,0,0,1],"triangles":[0,1,2]}
]}]}],
"animation":[
{"name":"switch","duration":24,"playTimes":0,
"slot":[{"name":"mesh","displayFrame":[
{"duration":12,"value":0},
{"duration":12,"value":1}]}],
"ffd":[
{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[10,0,10,0,10,0]}]},
{"skin":"default","slot":"mesh","name":"m1","frame":[{"duration":24,"vertices":[20,0,20,0,20,0]}]}
]}
]}]}
)JSON";

// Two independent DragonBonesData documents that both place their first mesh
// at vertices offset 0 but carry different constant FFD values.
const char* const IDENTITY_JSON_A = R"JSON(
{"version":"5.5","compatibleVersion":"5.5","name":"idfixA","frameRate":24,
"armature":[{"name":"rig","type":"Armature","frameRate":24,
"bone":[{"name":"root"},{"name":"tip","parent":"root"}],
"slot":[{"name":"mesh","parent":"tip","displayIndex":0}],
"skin":[{"name":"default","slot":[{"name":"mesh","display":[
{"name":"m0","type":"mesh","vertices":[0,0,2,0,0,2],"uvs":[0,0,1,0,0,1],"triangles":[0,1,2]}
]}]}],
"animation":[{"name":"a","duration":24,"playTimes":0,
"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[2,0,2,0,2,0]}]}]}
]}]}
)JSON";

const char* const IDENTITY_JSON_B = R"JSON(
{"version":"5.5","compatibleVersion":"5.5","name":"idfixB","frameRate":24,
"armature":[{"name":"rig","type":"Armature","frameRate":24,
"bone":[{"name":"root"},{"name":"tip","parent":"root"}],
"slot":[{"name":"mesh","parent":"tip","displayIndex":0}],
"skin":[{"name":"default","slot":[{"name":"mesh","display":[
{"name":"m0","type":"mesh","vertices":[0,0,2,0,0,2],"uvs":[0,0,1,0,0,1],"triangles":[0,1,2]}
]}]}],
"animation":[{"name":"a","duration":24,"playTimes":0,
"ffd":[{"skin":"default","slot":"mesh","name":"m0","frame":[{"duration":24,"vertices":[9,0,9,0,9,0]}]}]}
]}]}
)JSON";

// ---------------------------------------------------------------------------
// Independent reference implementation of the specified layer rule.
// ---------------------------------------------------------------------------
struct RefContribution
{
    unsigned layer;
    float weight;
    std::vector<float> sample;
};

std::vector<float> referenceLayeredBlend(std::vector<RefContribution> contributions, std::size_t vertexCount)
{
    std::stable_sort(
        contributions.begin(),
        contributions.end(),
        [](const RefContribution& a, const RefContribution& b) { return a.layer > b.layer; }
    );

    std::vector<float> result(vertexCount, 0.0f);
    float remaining = 1.0f;

    for (std::size_t begin = 0; begin < contributions.size();)
    {
        std::size_t end = begin + 1;
        float sum = contributions[begin].weight;
        while (end < contributions.size() && contributions[end].layer == contributions[begin].layer)
        {
            sum += contributions[end].weight;
            ++end;
        }

        if (std::isfinite(sum) && sum > 0.0f)
        {
            const float coverage = std::min(1.0f, sum);
            const float gain = remaining * coverage;
            const float invSum = 1.0f / sum;
            for (std::size_t i = begin; i < end; ++i)
            {
                const float coefficient = gain * (contributions[i].weight * invSum);
                for (std::size_t v = 0; v < vertexCount; ++v)
                {
                    result[v] += coefficient * contributions[i].sample[v];
                }
            }
            remaining *= (1.0f - coverage);
        }

        begin = end;
    }

    return result;
}

std::vector<float> constantSample(float x, std::size_t components = 6)
{
    std::vector<float> sample(components, 0.0f);
    for (std::size_t i = 0; i < components; i += 2)
    {
        sample[i] = x;
    }
    return sample;
}

bool checkVectorNear(const std::vector<float>& actual, const std::vector<float>& expected, const char* label)
{
    bool ok = actual.size() == expected.size();
    if (!ok)
    {
        std::fprintf(stderr, "vector size mismatch at %s: actual=%zu expected=%zu\n",
                     label, actual.size(), expected.size());
        return false;
    }

    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        if (!nearFloat(actual[i], expected[i]))
        {
            std::fprintf(stderr, "vector mismatch at %s[%zu]: actual=%f expected=%f\n",
                         label, i, actual[i], expected[i]);
            ok = false;
        }
    }
    return ok;
}

// ===========================================================================
// mix group
// ===========================================================================

int case_mix_two_state_weights()
{
    RecordingFactory factory;
    BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
    TASK_CHECK(built.armature != nullptr);

    Animation* animation = built.armature->getAnimation();
    AnimationState* stateA = animation->fadeIn(
        "a", 0.0f, -1, 0, "mix-a", AnimationFadeOutMode::None);
    AnimationState* stateB = animation->fadeIn(
        "b", 0.0f, -1, 0, "mix-b", AnimationFadeOutMode::None);
    TASK_CHECK(stateA != nullptr && stateB != nullptr);

    stateA->weight = 0.25f;
    stateB->weight = 0.75f;

    // Independent layer arithmetic: same layer 0, S = 1, R = 1.
    const float fadeA = stateA->getFadeProgress();
    const float fadeB = stateB->getFadeProgress();
    TASK_CHECK(nearFloat(fadeA, 1.0f) && nearFloat(fadeB, 1.0f));

    std::vector<RefContribution> ref;
    ref.push_back({ 0u, stateA->weight * fadeA, constantSample(2.0f) });
    ref.push_back({ 0u, stateB->weight * fadeB, constantSample(6.0f) });
    const std::vector<float> expected = referenceLayeredBlend(ref, 6);
    TASK_CHECK(checkVectorNear(expected, constantSample(5.0f), "reference"));

    built.slot->captures.clear();
    built.armature->advanceTime(0.25f);

    const std::vector<float>& actual = finalVertices(built);
    TASK_CHECK(checkVectorNear(actual, expected, "runtime"));

    // The production Slot::_updateMesh callback must already receive the final
    // deformation on its first (and only) call of this advance.
    TASK_CHECK(built.slot->captures.size() == 1);
    TASK_CHECK(checkVectorNear(built.slot->captures.front(), expected, "updateMesh callback"));
    TASK_CHECK(nearFloat(built.slot->captures.front()[0], 5.0f));

    disposeBuilt(built);
    return 0;
}

int case_mix_layer_rules_excess_zero_and_order()
{
    // (a) Different layers: high layer with full weight consumes all R.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        // Low layer created first, high layer second; the player keeps layer
        // order independent of creation traversal.
        AnimationState* low = animation->fadeIn("lo", 0.0f, -1, 0, "low", AnimationFadeOutMode::None);
        AnimationState* high = animation->fadeIn("hi", 0.0f, -1, 1, "high", AnimationFadeOutMode::None);
        TASK_CHECK(low != nullptr && high != nullptr);
        low->weight = 1.0f;
        high->weight = 1.0f;

        std::vector<RefContribution> ref;
        ref.push_back({ 0u, 1.0f, constantSample(4.0f) });
        ref.push_back({ 1u, 1.0f, constantSample(10.0f) });
        const std::vector<float> expected = referenceLayeredBlend(ref, 6);
        TASK_CHECK(checkVectorNear(expected, constantSample(10.0f), "layer-priority-ref"));

        built.armature->advanceTime(0.25f);
        TASK_CHECK(checkVectorNear(finalVertices(built), expected, "layer-priority-runtime"));
        disposeBuilt(built);
    }

    // (b) Excess same-layer weight (S = 2 > 1): the layer normalizes its two
    // contributions and starves the lower layer; creation order must not matter.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* top = animation->fadeIn("top", 0.0f, -1, 1, "top", AnimationFadeOutMode::None);
        AnimationState* hi = animation->fadeIn("hi", 0.0f, -1, 1, "hi", AnimationFadeOutMode::None);
        AnimationState* low = animation->fadeIn("lo", 0.0f, -1, 0, "low", AnimationFadeOutMode::None);
        TASK_CHECK(top != nullptr && hi != nullptr && low != nullptr);
        top->weight = 1.0f;
        hi->weight = 1.0f;
        low->weight = 1.0f;

        // Layer 1: (20 + 10) / 2 = 15, coverage 1 -> R becomes 0. Layer 0
        // cannot contribute.
        built.armature->advanceTime(0.25f);
        TASK_CHECK(checkVectorNear(finalVertices(built), constantSample(15.0f), "excess-layer"));
        disposeBuilt(built);
    }

    // (c) Zero weights and partial layer coverage; an all-zero layer is skipped
    // and leaves zero deformation.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* zero = animation->fadeIn("a", 0.0f, -1, 0, "zero", AnimationFadeOutMode::None);
        AnimationState* half = animation->fadeIn("b", 0.0f, -1, 0, "half", AnimationFadeOutMode::None);
        TASK_CHECK(zero != nullptr && half != nullptr);
        zero->weight = 0.0f;
        half->weight = 0.5f;

        // S = 0.5 -> coverage 0.5; normalized b has weight 1 -> 0.5 * 6 = 3.
        built.armature->advanceTime(0.25f);
        TASK_CHECK(checkVectorNear(finalVertices(built), constantSample(3.0f), "partial-layer"));

        zero->weight = 0.0f;
        half->weight = 0.0f;
        built.armature->advanceTime(0.0f);
        TASK_CHECK(checkVectorNear(finalVertices(built), constantSample(0.0f), "zero-layer-skip"));
        disposeBuilt(built);
    }

    // (d) Same-layer creation order swap produces the same result with unequal
    // weights (0.25 * 2 + 0.75 * 6 = 5 either way).
    {
        RecordingFactory factory1;
        BuiltArmature first = buildRecordingArmature(factory1, MIX_JSON, "layerfix");
        AnimationState* a1 = first.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        AnimationState* b1 = first.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        a1->weight = 0.25f;
        b1->weight = 0.75f;
        first.armature->advanceTime(0.25f);
        const std::vector<float> orderFirst = finalVertices(first);

        RecordingFactory factory2;
        BuiltArmature second = buildRecordingArmature(factory2, MIX_JSON, "layerfix");
        AnimationState* b2 = second.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        AnimationState* a2 = second.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        b2->weight = 0.75f;
        a2->weight = 0.25f;
        second.armature->advanceTime(0.25f);
        const std::vector<float> orderSwapped = finalVertices(second);

        TASK_CHECK(orderFirst.size() == orderSwapped.size());
        for (std::size_t i = 0; i < orderFirst.size(); ++i)
        {
            TASK_CHECK(nearFloat(orderFirst[i], orderSwapped[i], 1.0e-6f));
        }
        TASK_CHECK(checkVectorNear(orderSwapped, constantSample(5.0f), "order-swap"));

        disposeBuilt(first);
        disposeBuilt(second);
    }

    return 0;
}

int case_mix_fade_interpolation_stop_weight_resubmit()
{
    // (a) fadeProgress scales the participant weight: fadeInTime = 1s.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        AnimationState* fading = built.armature->getAnimation()->fadeIn(
            "a", 1.0f, -1, 0, "fade", AnimationFadeOutMode::None);
        TASK_CHECK(fading != nullptr);
        TASK_CHECK(nearFloat(fading->getFadeProgress(), 0.0f, 1.0e-6f));

        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(fading->getFadeProgress(), 0.25f, 1.0e-5f));
        // Single participant V=2, w = 1 * 0.25, S = 0.25 -> result = 2 * 0.25.
        TASK_CHECK(nearFloat(finalVertices(built)[0], 0.5f));

        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(fading->getFadeProgress(), 0.5f, 1.0e-5f));
        TASK_CHECK(nearFloat(finalVertices(built)[0], 1.0f));

        built.armature->advanceTime(1.0f);
        TASK_CHECK(nearFloat(fading->getFadeProgress(), 1.0f, 1.0e-5f));
        TASK_CHECK(nearFloat(finalVertices(built)[0], 2.0f));
        disposeBuilt(built);
    }

    // (b) Linear interpolation of a two-key FFD track is preserved. At t=0.25
    // the first component of "ramp" is 0 + (8 - 0) * 0.5 = 4.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        AnimationState* ramp = built.armature->getAnimation()->play("ramp");
        TASK_CHECK(ramp != nullptr);
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 4.0f));
        TASK_CHECK(nearFloat(finalVertices(built)[2], 4.0f));
        disposeBuilt(built);
    }

    // (c) Stopped playback + weight-only change + advanceTime(0) must resubmit
    // the correct result; an unchanged advanceTime(0) skips the upload.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        AnimationState* stateA = built.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        AnimationState* stateB = built.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        stateA->weight = 0.25f;
        stateB->weight = 0.75f;
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 5.0f));

        stateB->stop();
        TASK_CHECK(!stateB->isPlaying());

        stateA->weight = 1.0f;
        stateB->weight = 0.0f;
        built.slot->captures.clear();
        built.armature->advanceTime(0.0f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 2.0f));
        TASK_CHECK(built.slot->captures.size() == 1);
        TASK_CHECK(nearFloat(built.slot->captures.front()[0], 2.0f));

        const unsigned updatesAfterChange = built.slot->meshUpdates;
        built.armature->advanceTime(0.0f); // Nothing changed.
        TASK_CHECK(built.slot->meshUpdates == updatesAfterChange);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 2.0f));

        stateA->weight = 0.0f;
        stateB->weight = 1.0f;
        built.slot->captures.clear();
        built.armature->advanceTime(0.0f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));
        TASK_CHECK(built.slot->captures.size() == 1);
        TASK_CHECK(nearFloat(built.slot->captures.front()[0], 6.0f));

        disposeBuilt(built);
    }

    return 0;
}

// ===========================================================================
// topology group
// ===========================================================================

int case_topology_participant_gates()
{
    // Bone mask: a state whose slot parent ("tip") is not in the mask is not a
    // participant; clearing the mask brings it back.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* masked = animation->fadeIn(
            "a", 0.0f, -1, 0, "masked", AnimationFadeOutMode::None);
        AnimationState* open = animation->fadeIn(
            "b", 0.0f, -1, 0, "open", AnimationFadeOutMode::None);
        TASK_CHECK(masked != nullptr && open != nullptr);
        masked->weight = 1.0f;
        open->weight = 1.0f;

        // Mask only "root"; the mesh slot's parent bone is "tip".
        masked->addBoneMask("root", false);
        built.slot->captures.clear();
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));
        TASK_CHECK(built.slot->captures.size() == 1);
        TASK_CHECK(nearFloat(built.slot->captures.front()[0], 6.0f));

        masked->removeAllBoneMask();
        built.armature->advanceTime(0.0f);
        // Both states now participate on layer 0 with equal weights: (2+6)/2=4.
        TASK_CHECK(nearFloat(finalVertices(built)[0], 4.0f));
        disposeBuilt(built);
    }

    // displayControl = false excludes the state even if it has an FFD track.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* controlled = animation->fadeIn(
            "hi", 0.0f, -1, 0, "controlled", AnimationFadeOutMode::None);
        AnimationState* uncontrolled = animation->fadeIn(
            "b", 0.0f, -1, 0, "uncontrolled", AnimationFadeOutMode::None);
        TASK_CHECK(controlled != nullptr && uncontrolled != nullptr);
        controlled->weight = 1.0f;
        uncontrolled->weight = 1.0f;
        controlled->displayControl = false;

        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));
        disposeBuilt(built);
    }

    // Slot displayController gates by state name and by group; an unmatched
    // controller means no participants -> zero FFD (no residue).
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* stateA = animation->fadeIn(
            "a", 0.0f, -1, 0, "name-a", AnimationFadeOutMode::None);
        AnimationState* stateB = animation->fadeIn(
            "b", 0.0f, -1, 0, "name-b", AnimationFadeOutMode::None);
        TASK_CHECK(stateA != nullptr && stateB != nullptr);
        stateA->weight = 1.0f;
        stateB->weight = 1.0f;
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 4.0f)); // default controller "" allows all.

        built.slot->displayController = "someone-else";
        built.slot->captures.clear();
        built.armature->advanceTime(0.0f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 0.0f));
        TASK_CHECK(built.slot->captures.size() == 1);
        TASK_CHECK(nearFloat(built.slot->captures.front()[0], 0.0f));

        built.slot->displayController = stateB->name;
        built.armature->advanceTime(0.0f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));

        built.slot->displayController = "group-g1";
        AnimationState* groupState = animation->fadeIn(
            "hi", 0.0f, -1, 0, "group-g1", AnimationFadeOutMode::None);
        TASK_CHECK(groupState != nullptr);
        groupState->weight = 1.0f;
        built.armature->advanceTime(0.0f);
        // Controller matches the group of the newly faded state; the earlier
        // states do not match "group-g1" (their groups are their names).
        TASK_CHECK(nearFloat(finalVertices(built)[0], 10.0f));
        disposeBuilt(built);
    }

    // Additive states do not enter the layered FFD path.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* normal = animation->fadeIn(
            "b", 0.0f, -1, 0, "normal", AnimationFadeOutMode::None);
        TASK_CHECK(normal != nullptr);
        normal->weight = 1.0f;

        AnimationConfig* config = animation->getAnimationConfig();
        config->clear();
        config->animation = "a";
        config->fadeInTime = 0.0f;
        config->playTimes = -1;
        config->weight = 1.0f;
        config->fadeOutMode = AnimationFadeOutMode::None;
        config->additiveBlending = true;
        AnimationState* additive = animation->playConfig(config);
        TASK_CHECK(additive != nullptr);
        TASK_CHECK(additive->additiveBlending);

        built.armature->advanceTime(0.25f);
        // Only the non-additive b (6) is reduced; the additive a is excluded.
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));
        disposeBuilt(built);
    }

    return 0;
}

int case_topology_two_displays_same_frame_switch()
{
    RecordingFactory factory;
    BuiltArmature built = buildRecordingArmature(factory, SWITCH_JSON, "switchfix");
    TASK_CHECK(built.armature != nullptr);

    AnimationState* state = built.armature->getAnimation()->play("switch");
    TASK_CHECK(state != nullptr);
    TASK_CHECK(built.slot->getDisplayIndex() == 0);

    const unsigned offset0 = built.slot->_deformVertices->verticesData->offset;
    TASK_CHECK(built.slot->_deformVertices->verticesData->data != nullptr);

    // The play() call already ran an advanceTime(0) nested update; settle the
    // first mesh result and clear the callback log before the switching frame.
    built.armature->advanceTime(0.1f);
    TASK_CHECK(nearFloat(finalVertices(built)[0], 10.0f));
    TASK_CHECK(built.slot->getDisplayIndex() == 0);

    built.slot->captures.clear();

    // One advance crosses the displayFrame key at t = 12/24 = 0.5s and the
    // FFD tracks for both meshes were sampled independently. The same call
    // must composite the NEW mesh (m1, constant 20) and hand that final
    // vector to the first _updateMesh callback.
    built.armature->advanceTime(0.4f); // cumulative t = 0.5s
    TASK_CHECK(built.slot->getDisplayIndex() == 1);

    const unsigned offset1 = built.slot->_deformVertices->verticesData->offset;
    TASK_CHECK(offset1 != offset0);
    TASK_CHECK(built.slot->_deformVertices->verticesData->data ==
               built.armature->_armatureData->parent);

    const std::vector<float>& finalDeform = finalVertices(built);
    TASK_CHECK(finalDeform.size() == 6);
    TASK_CHECK(nearFloat(finalDeform[0], 20.0f));
    TASK_CHECK(nearFloat(finalDeform[1], 0.0f));

    TASK_CHECK(built.slot->captures.size() == 1);
    const std::vector<float>& firstCallback = built.slot->captures.front();
    TASK_CHECK(firstCallback.size() == 6);
    TASK_CHECK(nearFloat(firstCallback[0], 20.0f));
    TASK_CHECK(nearFloat(firstCallback[2], 20.0f));
    TASK_CHECK(built.slot->captures.back() == finalDeform);

    // A following advanceTime(0) with no change must not re-upload.
    const unsigned updates = built.slot->meshUpdates;
    built.armature->advanceTime(0.0f);
    TASK_CHECK(built.slot->meshUpdates == updates);

    disposeBuilt(built);
    return 0;
}

int case_topology_mesh_identity_shared_instances_and_sparse()
{
    // (a) Sparse packed front/middle/back expansion uses the same indexing as
    // the production track apply. Synthetic segment: valueOffset=2,
    // valueCount=2, deformCount=6; packed indices 0..3 feed the front and
    // back fixed segments.
    {
        const float interpolated[2] = { 7.0f, 8.0f };
        const float packed[6] = { 100.0f, 101.0f, 102.0f, 103.0f, 104.0f, 105.0f };
        std::vector<float> expanded;
        LayeredDeformBlender::expandTrackSample(
            interpolated, 2, packed, 0,
            /*valueOffset=*/2, /*valueCount=*/2, /*deformCount=*/6, expanded);

        const std::vector<float> expected = { 100.0f, 101.0f, 7.0f, 8.0f, 102.0f, 103.0f };
        TASK_CHECK(checkVectorNear(expanded, expected, "sparse-expansion"));
    }

    // (b) Two distinct DragonBonesData documents both use vertices offset 0;
    // identity is (data, offset), so their results must not cross.
    {
        RecordingFactory factoryA;
        BuiltArmature armA = buildRecordingArmature(factoryA, IDENTITY_JSON_A, "idfixA");
        AnimationState* stateA = armA.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        TASK_CHECK(stateA != nullptr);
        armA.armature->advanceTime(0.25f);

        RecordingFactory factoryB;
        BuiltArmature armB = buildRecordingArmature(factoryB, IDENTITY_JSON_B, "idfixB");
        AnimationState* stateB = armB.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        TASK_CHECK(stateB != nullptr);
        armB.armature->advanceTime(0.25f);

        const auto* dataA = armA.slot->_deformVertices->verticesData->data;
        const auto* dataB = armB.slot->_deformVertices->verticesData->data;
        TASK_CHECK(dataA != nullptr && dataB != nullptr);
        TASK_CHECK(dataA != dataB);
        TASK_CHECK(armA.slot->_deformVertices->verticesData->offset == 0);
        TASK_CHECK(armB.slot->_deformVertices->verticesData->offset == 0);
        TASK_CHECK(nearFloat(finalVertices(armA)[0], 2.0f));
        TASK_CHECK(nearFloat(finalVertices(armB)[0], 9.0f));

        disposeBuilt(armA);
        disposeBuilt(armB);
    }

    // (c) Two Armatures sharing the same DragonBonesData/ArmatureData keep
    // independent instance deform ownership and independent weights.
    {
        RecordingFactory factory;
        BuiltArmature first = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        BuiltArmature second = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        TASK_CHECK(first.armature->_armatureData == second.armature->_armatureData);
        TASK_CHECK(first.slot->_deformVertices != second.slot->_deformVertices);
        TASK_CHECK(first.slot->_deformVertices->verticesData ==
                   second.slot->_deformVertices->verticesData);

        AnimationState* a1 = first.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        AnimationState* b1 = first.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        a1->weight = 0.25f;
        b1->weight = 0.75f;

        AnimationState* a2 = second.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        AnimationState* b2 = second.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        a2->weight = 0.75f;
        b2->weight = 0.25f;

        first.armature->advanceTime(0.25f);
        second.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(first)[0], 5.0f));  // .25*2 + .75*6
        TASK_CHECK(nearFloat(finalVertices(second)[0], 3.0f)); // .75*2 + .25*6

        // Mutating only the first instance must not touch the second.
        a1->weight = 1.0f;
        b1->weight = 0.0f;
        first.armature->advanceTime(0.0f);
        TASK_CHECK(nearFloat(finalVertices(first)[0], 2.0f));
        TASK_CHECK(nearFloat(finalVertices(second)[0], 3.0f));

        disposeBuilt(first);
        disposeBuilt(second);
    }

    return 0;
}

int case_topology_cache_switch_boundary()
{
    RecordingFactory factory;
    BuiltArmature built = buildRecordingArmature(factory, SWITCH_JSON, "switchfix");
    TASK_CHECK(built.armature != nullptr);

    // Enabling the frame cache mutates the SHARED ArmatureData/AnimationData
    // cache configuration; it must remain enabled for other instances and
    // must not be globally switched off by the layered instance.
    built.armature->setCacheFrameRate(24);
    TASK_CHECK(built.armature->getCacheFrameRate() == 24);

    Armature* sharedPeer = factory.buildArmature("rig", "switchfix");
    TASK_CHECK(sharedPeer != nullptr);
    TASK_CHECK(sharedPeer->getCacheFrameRate() == 24);
    sharedPeer->setLayeredDeformBlending(true);

    AnimationState* state = built.armature->getAnimation()->play("switch");
    TASK_CHECK(state != nullptr);

    built.armature->advanceTime(0.1f);
    TASK_CHECK(built.slot->getDisplayIndex() == 0);
    TASK_CHECK(nearFloat(finalVertices(built)[0], 10.0f));

    // Cross the display switch into mesh m1 while the cache is active.
    built.slot->captures.clear();
    built.armature->advanceTime(0.4f); // cumulative 0.5s, cache frame 12
    TASK_CHECK(built.slot->getDisplayIndex() == 1);
    TASK_CHECK(nearFloat(finalVertices(built)[0], 20.0f));
    TASK_CHECK(built.slot->captures.size() == 1);
    TASK_CHECK(nearFloat(built.slot->captures.front()[0], 20.0f));

    // Same cached frame (advanceTime(0)) with only the weight changed: the
    // layered instance bypasses the cache skip for its own update chain and
    // resubmits the recomputed result.
    state->weight = 0.5f;
    built.slot->captures.clear();
    built.armature->advanceTime(0.0f);
    TASK_CHECK(nearFloat(finalVertices(built)[0], 10.0f));
    TASK_CHECK(built.slot->captures.size() == 1);
    TASK_CHECK(nearFloat(built.slot->captures.front()[0], 10.0f));

    // The shared asset cache is still configured on the peer instance.
    TASK_CHECK(sharedPeer->getCacheFrameRate() == 24);

    sharedPeer->dispose();
    factory.runtime.advanceTime(0.0f);
    disposeBuilt(built);
    return 0;
}

int case_topology_mode_toggle_pool_and_dual_to_single()
{
    // (a) Toggle does not restart the animation or reset time; off mode keeps
    // the legacy last-traversed-wins FFD behavior.
    RecordingFactory factory;
    BuiltArmature armA = buildRecordingArmature(factory, MIX_JSON, "layerfix");
    AnimationState* a = armA.armature->getAnimation()->fadeIn(
        "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
    AnimationState* b = armA.armature->getAnimation()->fadeIn(
        "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
    a->weight = 0.25f;
    b->weight = 0.75f;
    armA.armature->advanceTime(0.25f);
    TASK_CHECK(nearFloat(finalVertices(armA)[0], 5.0f));
    const float timeAfterMix = a->getCurrentTime();
    TASK_CHECK(nearFloat(timeAfterMix, 0.25f, 1.0e-4f));

    armA.armature->setLayeredDeformBlending(false);
    TASK_CHECK(!armA.armature->getLayeredDeformBlending());
    armA.armature->advanceTime(0.25f); // cumulative 0.5s in legacy mode.
    // Legacy chain: state b is traversed last and writes its constant 6.
    TASK_CHECK(nearFloat(finalVertices(armA)[0], 6.0f));
    TASK_CHECK(nearFloat(a->getCurrentTime(), 0.5f, 1.0e-4f));

    armA.armature->setLayeredDeformBlending(true);
    TASK_CHECK(armA.armature->getLayeredDeformBlending());
    armA.armature->advanceTime(0.0f); // Takes effect from advanceTime(0).
    TASK_CHECK(nearFloat(finalVertices(armA)[0], 5.0f));
    TASK_CHECK(nearFloat(a->getCurrentTime(), 0.5f, 1.0e-4f)); // Time not reset.
    disposeBuilt(armA);

    // (b) Two states fade one out and the player compacts to a single state;
    // the remaining state's FFD is the only contribution and no removed
    // state residue remains.
    BuiltArmature armB = buildRecordingArmature(factory, MIX_JSON, "layerfix");
    AnimationState* fading = armB.armature->getAnimation()->fadeIn(
        "a", 0.0f, -1, 0, "group", AnimationFadeOutMode::None);
    AnimationState* kept = armB.armature->getAnimation()->fadeIn(
        "b", 0.0f, -1, 0, "group", AnimationFadeOutMode::None);
    TASK_CHECK(fading != nullptr && kept != nullptr);
    fading->fadeOut(0.0f);
    armB.armature->advanceTime(0.1f); // Complete the fade.
    armB.armature->advanceTime(0.1f); // Removal/compaction pass.
    TASK_CHECK(armB.armature->getAnimation()->getStates().size() == 1);
    TASK_CHECK(armB.armature->getAnimation()->getState("a") == nullptr);
    TASK_CHECK(armB.armature->getAnimation()->getState("b") == kept);
    TASK_CHECK(nearFloat(finalVertices(armB)[0], 6.0f));
    disposeBuilt(armB);

    // Flush pooled objects so the Armature/Slot pools are exercised on reuse.
    factory.runtime.advanceTime(0.0f);

    // (c) Object-pool reuse: a recycled Armature starts with mode off and a
    // fresh blender; a new single-state mix shows no previous residue.
    Armature* reused = factory.buildArmature("rig", "layerfix");
    TASK_CHECK(reused != nullptr);
    TASK_CHECK(!reused->getLayeredDeformBlending());
    auto* reusedSlot = static_cast<RecordingSlot*>(reused->getSlot("mesh"));
    TASK_CHECK(reusedSlot != nullptr);
    reused->setLayeredDeformBlending(true);
    AnimationState* only = reused->getAnimation()->play("a");
    TASK_CHECK(only != nullptr);
    reused->advanceTime(0.25f);
    TASK_CHECK(nearFloat(reusedSlot->_deformVertices->vertices[0], 2.0f));
    TASK_CHECK(reusedSlot->captures.empty() || nearFloat(reusedSlot->captures.back()[0], 2.0f));

    reused->dispose();
    factory.runtime.advanceTime(0.0f);
    return 0;
}

// ===========================================================================
// publication group
// ===========================================================================

int case_topology_reset_pose_and_trackless()
{
    // A resetToPose=true state without an explicit FFD track for the current
    // mesh joins as a zero-deformation participant and still occupies layer
    // weight, so it normalizes the real contributor inside the same layer.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationState* zeroPose = animation->fadeIn(
            "boneOnly", 0.0f, -1, 0, "pose-zero", AnimationFadeOutMode::None);
        AnimationState* real = animation->fadeIn(
            "b", 0.0f, -1, 0, "real-b", AnimationFadeOutMode::None);
        TASK_CHECK(zeroPose != nullptr && real != nullptr);
        TASK_CHECK(zeroPose->resetToPose);
        zeroPose->weight = 1.0f;
        real->weight = 1.0f;

        built.armature->advanceTime(0.25f);
        // Same layer S = 2: the zero state takes half the normalized share
        // but contributes nothing; b's 6 is scaled by 1 * (1/2) * min(1,2).
        TASK_CHECK(nearFloat(finalVertices(built)[0], 3.0f));
        disposeBuilt(built);
    }

    // A resetToPose=false state without any FFD track does not claim weight.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        Animation* animation = built.armature->getAnimation();
        AnimationConfig* config = animation->getAnimationConfig();
        config->clear();
        config->animation = "boneOnly";
        config->fadeInTime = 0.0f;
        config->playTimes = -1;
        config->weight = 1.0f;
        config->resetToPose = false;
        config->fadeOutMode = AnimationFadeOutMode::None;
        AnimationState* trackless = animation->playConfig(config);
        TASK_CHECK(trackless != nullptr);
        TASK_CHECK(!trackless->resetToPose);

        AnimationState* real = animation->fadeIn(
            "b", 0.0f, -1, 0, "real-b", AnimationFadeOutMode::None);
        TASK_CHECK(real != nullptr);
        real->weight = 1.0f;

        built.armature->advanceTime(0.25f);
        // Only b participates: S = 1 -> its constant 6 is the final result.
        TASK_CHECK(nearFloat(finalVertices(built)[0], 6.0f));
        disposeBuilt(built);
    }

    // A lone resetToPose track-less state drives the mesh to zero and the
    // production _updateMesh callback observes that final zero deformation.
    {
        RecordingFactory factory;
        BuiltArmature built = buildRecordingArmature(factory, MIX_JSON, "layerfix");
        AnimationState* zeroPose = built.armature->getAnimation()->play("boneOnly");
        TASK_CHECK(zeroPose != nullptr);
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 0.0f));
        TASK_CHECK(!built.slot->captures.empty());
        TASK_CHECK(nearFloat(built.slot->captures.back()[0], 0.0f));
        disposeBuilt(built);
    }

    return 0;
}

int case_publication_api_and_shipped_fixtures()
{
    // The exact scaffold fixture task_support/rig.json (skinned weighted mesh
    // + move FFD + bone animation) must keep producing the baseline sample
    // under the new mode with a single state.
    {
        RecordingFactory factory;
        const std::string rigJson = readFile("task_support/rig.json");
        TASK_CHECK(!rigJson.empty());
        BuiltArmature built = buildRecordingArmature(factory, rigJson.c_str(), "fixture");
        TASK_CHECK(built.armature != nullptr);
        TASK_CHECK(built.armature->getLayeredDeformBlending()); // helper enabled it
        built.armature->setLayeredDeformBlending(false);
        TASK_CHECK(!built.armature->getLayeredDeformBlending());
        built.armature->setLayeredDeformBlending(true);

        AnimationState* move = built.armature->getAnimation()->play("move");
        TASK_CHECK(move != nullptr);
        built.armature->advanceTime(0.25f);

        DeformVertices* deform = built.slot->_deformVertices;
        TASK_CHECK(deform != nullptr && deform->verticesData != nullptr);
        TASK_CHECK(deform->verticesData->weight != nullptr); // skinned mesh
        TASK_CHECK(deform->vertices.size() == 12);
        TASK_CHECK(nearFloat(deform->vertices[0], 1.0f, 1.0e-5f));
        TASK_CHECK(nearFloat(deform->vertices[1], 0.0f, 1.0e-5f));
        TASK_CHECK(built.armature->getBone("tip") != nullptr);
        disposeBuilt(built);
    }

    // The provided task_support/mix.json reproduces the original overwrite
    // observation (last state b = 6); with layered blending on and the
    // requested weights the independent layer result is 5.
    {
        RecordingFactory factory;
        const std::string mixJson = readFile("task_support/mix.json");
        TASK_CHECK(!mixJson.empty());
        BuiltArmature built = buildRecordingArmature(factory, mixJson.c_str(), "fixture");
        TASK_CHECK(built.armature != nullptr);
        AnimationState* first = built.armature->getAnimation()->fadeIn(
            "a", 0.0f, -1, 0, "a", AnimationFadeOutMode::None);
        AnimationState* second = built.armature->getAnimation()->fadeIn(
            "b", 0.0f, -1, 0, "b", AnimationFadeOutMode::None);
        TASK_CHECK(first != nullptr && second != nullptr);
        first->weight = 0.25f;
        second->weight = 0.75f;
        built.armature->advanceTime(0.25f);
        TASK_CHECK(nearFloat(finalVertices(built)[0], 5.0f, 1.0e-4f));
        disposeBuilt(built);
    }

    // Default-off API contract on a freshly built armature.
    {
        task_support::Factory factory;
        const std::string json = readFile("task_support/rig.json");
        TASK_CHECK(!json.empty());
        TASK_CHECK(factory.parseDragonBonesData(json.c_str()) != nullptr);
        Armature* armature = factory.buildArmature("rig", "fixture");
        TASK_CHECK(armature != nullptr);
        TASK_CHECK(!armature->getLayeredDeformBlending());
        armature->setLayeredDeformBlending(true);
        TASK_CHECK(armature->getLayeredDeformBlending());
        armature->setLayeredDeformBlending(false);
        TASK_CHECK(!armature->getLayeredDeformBlending());
        armature->dispose();
        factory.runtime.advanceTime(0.0f);
    }

    return 0;
}

int case_publication_readme_and_example_deliverables()
{
    const std::string readme = readFile("README.md");
    TASK_CHECK(!readme.empty());
    TASK_CHECK(readme.find("Layered Deform Blending") != std::string::npos);
    TASK_CHECK(readme.find("cache") != std::string::npos);

    const std::string readmeZh = readFile("README-zh_CN.md");
    TASK_CHECK(!readmeZh.empty());
    TASK_CHECK(readmeZh.find("分层 FFD") != std::string::npos);

    const std::string example = readFile("examples/layered_deform.cpp");
    TASK_CHECK(!example.empty());
    TASK_CHECK(example.find("LAYERED_FFD") != std::string::npos);
    TASK_CHECK(example.find("setLayeredDeformBlending(true)") != std::string::npos);
    TASK_CHECK(example.find("fadeIn") != std::string::npos);

    const std::string header = readFile(
        "DragonBones/src/dragonBones/armature/LayeredDeformBlend.h");
    TASK_CHECK(!header.empty());
    TASK_CHECK(header.find("class LayeredDeformBlender") != std::string::npos);

    const std::string source = readFile(
        "DragonBones/src/dragonBones/armature/LayeredDeformBlend.cpp");
    TASK_CHECK(!source.empty());
    TASK_CHECK(source.find("referenceLayeredBlend") == std::string::npos); // not in runtime
    TASK_CHECK(source.find("remainingWeight") != std::string::npos);

    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    { "mix",        "two_state_weighted_mix",                &case_mix_two_state_weights },
    { "mix",        "layer_excess_zero_and_order",           &case_mix_layer_rules_excess_zero_and_order },
    { "mix",        "fade_interpolation_stop_resubmit",      &case_mix_fade_interpolation_stop_weight_resubmit },
    { "topology",   "participant_gates",                     &case_topology_participant_gates },
    { "topology",   "two_displays_same_frame_switch",        &case_topology_two_displays_same_frame_switch },
    { "topology",   "mesh_identity_shared_and_sparse",      &case_topology_mesh_identity_shared_instances_and_sparse },
    { "topology",   "cache_frame_switch_boundary",           &case_topology_cache_switch_boundary },
    { "topology",   "mode_toggle_pool_and_dual_to_single",   &case_topology_mode_toggle_pool_and_dual_to_single },
    { "topology",   "reset_pose_zero_and_trackless_weight",  &case_topology_reset_pose_and_trackless },
    { "publication","api_and_shipped_fixtures",              &case_publication_api_and_shipped_fixtures },
    { "publication","readme_and_example_deliverables",       &case_publication_readme_and_example_deliverables },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
