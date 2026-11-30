#include "headless.h"
#include <cmath>
#include <fstream>
#include <iterator>
#include <iostream>
#include <cassert>
int main() {
    task_support::Factory f;
    std::ifstream in("task_support/mix.json");
    std::string json((std::istreambuf_iterator<char>(in)), {});
    assert(f.parseDragonBonesData(json.c_str()));
    auto* a = f.buildArmature("rig", "fixture"); assert(a);
    auto* first = a->getAnimation()->fadeIn("a", 0, -1, 0, "a", dragonBones::AnimationFadeOutMode::None);
    auto* second = a->getAnimation()->fadeIn("b", 0, -1, 0, "b", dragonBones::AnimationFadeOutMode::None);
    assert(first && second);
    first->weight = .25f; second->weight = .75f;
    a->advanceTime(.25f);
    const float actual = a->getSlot("mesh")->_deformVertices->vertices.at(0);
    assert(std::isfinite(actual));
    // This is a starting-capability observation, never a target assertion.
    std::cout << "STARTING_FFD actual=" << actual << " requested_layer_mix=5 states=2\n";
    a->dispose(); f.runtime.advanceTime(0);
}
