/**
 * Layered FFD blending example.
 *
 * Build (via task_support/run.sh target) and run:
 *   .task-build/example <output-file>
 *
 * The example builds a real DragonBones armature from an embedded JSON
 * fixture, enables Armature::setLayeredDeformBlending(true), plays two
 * animation states that both drive the same mesh FFD track, and writes the
 * blended first FFD component at several times.
 *
 * Output text format (checked by task_support/example_check.cpp):
 *   first line : LAYERED_FFD
 *   following  : "<time-seconds> <first-FFD-component>\n", at least two frames.
 *
 * No SFML, window or network access is required: the task_support headless
 * factory provides the minimal Slot/Proxy/Factory wiring and the production
 * update chain (Animation -> AnimationState -> DeformTimelineState ->
 * LayeredDeformBlender -> DeformVertices -> Slot::_updateMesh) runs for real.
 */
#include "task_support/headless.h"
#include "dragonBones/armature/LayeredDeformBlend.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <string>

using namespace dragonBones;

namespace {

// One unskinned triangle mesh ("m0") on slot "mesh" (parent bone "tip").
// Action "a" ramps the first FFD component 0 -> 4 over the first half of
// the 1 second (24 fps, duration 24 frames) loop; action "b" holds a
// constant 8. Both states are on layer 0 with weights 0.5 / 0.5, so the
// layered result is 0.5 * sample(a) + 0.5 * 8.
const char* const LAYERED_FFD_JSON =
    "{"
    "\"version\":\"5.5\",\"compatibleVersion\":\"5.5\",\"name\":\"layered_example\","
    "\"frameRate\":24,"
    "\"armature\":[{"
    "\"name\":\"rig\",\"type\":\"Armature\",\"frameRate\":24,"
    "\"bone\":[{\"name\":\"root\"},{\"name\":\"tip\",\"parent\":\"root\",\"transform\":{\"x\":2}}],"
    "\"slot\":[{\"name\":\"mesh\",\"parent\":\"tip\",\"displayIndex\":0}],"
    "\"skin\":[{\"name\":\"default\",\"slot\":[{\"name\":\"mesh\",\"display\":["
    "{\"name\":\"m0\",\"type\":\"mesh\","
    "\"vertices\":[0,0,2,0,0,2],\"uvs\":[0,0,1,0,0,1],\"triangles\":[0,1,2]}"
    "]}]}],"
    "\"animation\":["
    "{\"name\":\"a\",\"duration\":24,\"playTimes\":0,"
    "\"ffd\":[{\"skin\":\"default\",\"slot\":\"mesh\",\"name\":\"m0\",\"frame\":["
    "{\"duration\":12,\"tweenEasing\":0,\"vertices\":[0,0,0,0,0,0]},"
    "{\"duration\":12,\"tweenEasing\":0,\"vertices\":[4,0,4,0,4,0]}"
    "]}]},"
    "{\"name\":\"b\",\"duration\":24,\"playTimes\":0,"
    "\"ffd\":[{\"skin\":\"default\",\"slot\":\"mesh\",\"name\":\"m0\",\"frame\":["
    "{\"duration\":24,\"vertices\":[8,0,8,0,8,0]}"
    "]}]}"
    "]}]"
    "}";

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: layered_deform <output-file>\n";
        return 1;
    }

    const std::string outputPath = argv[1];

    task_support::Factory factory;
    if (factory.parseDragonBonesData(LAYERED_FFD_JSON) == nullptr)
    {
        std::cerr << "failed to parse layered FFD fixture\n";
        return 2;
    }

    Armature* armature = factory.buildArmature("rig", "layered_example");
    if (armature == nullptr)
    {
        std::cerr << "failed to build armature\n";
        return 3;
    }

    // The feature is opt-in per armature instance and defaults to off.
    if (armature->getLayeredDeformBlending())
    {
        std::cerr << "layered blending must default to off\n";
        armature->dispose();
        factory.runtime.advanceTime(0.0f);
        return 4;
    }
    armature->setLayeredDeformBlending(true);

    Animation* animation = armature->getAnimation();
    AnimationState* stateA = animation->fadeIn(
        "a", 0.0f, -1, 0, "layered_example", AnimationFadeOutMode::None);
    AnimationState* stateB = animation->fadeIn(
        "b", 0.0f, -1, 0, "layered_example", AnimationFadeOutMode::None);
    if (stateA == nullptr || stateB == nullptr)
    {
        std::cerr << "failed to fade in the two FFD actions\n";
        armature->dispose();
        factory.runtime.advanceTime(0.0f);
        return 5;
    }

    stateA->weight = 0.5f;
    stateB->weight = 0.5f;

    Slot* meshSlot = armature->getSlot("mesh");
    if (meshSlot == nullptr || meshSlot->_deformVertices == nullptr ||
        meshSlot->_deformVertices->vertices.empty())
    {
        std::cerr << "mesh FFD data is missing\n";
        armature->dispose();
        factory.runtime.advanceTime(0.0f);
        return 6;
    }

    std::ofstream output(outputPath, std::ios::out | std::ios::trunc);
    if (!output.is_open())
    {
        std::cerr << "failed to open output file: " << outputPath << "\n";
        armature->dispose();
        factory.runtime.advanceTime(0.0f);
        return 7;
    }

    output << "LAYERED_FFD\n";

    // Incremental advances accumulate the animation time. The first sample is
    // at t=0.1s (inside the linear ramp of action "a"); later samples move
    // through the ramp while action "b" stays constant.
    const float steps[] = { 0.1f, 0.15f, 0.2f, 0.2f };
    float currentTime = 0.0f;
    int framesWritten = 0;

    for (float step : steps)
    {
        armature->advanceTime(step);
        currentTime += step;

        const float firstDeformComponent = meshSlot->_deformVertices->vertices.at(0);
        if (!std::isfinite(firstDeformComponent))
        {
            std::cerr << "non-finite FFD component at t=" << currentTime << "\n";
            output.close();
            armature->dispose();
            factory.runtime.advanceTime(0.0f);
            return 8;
        }

        output << currentTime << ' ' << firstDeformComponent << '\n';
        ++framesWritten;
    }

    output.close();

    std::cout << "LAYERED_DEFORM_EXAMPLE_OK frames=" << framesWritten
              << " t_end=" << currentTime
              << " first_ffd=" << meshSlot->_deformVertices->vertices.at(0) << '\n';

    armature->dispose();
    factory.runtime.advanceTime(0.0f);

    return framesWritten >= 2 ? 0 : 9;
}
