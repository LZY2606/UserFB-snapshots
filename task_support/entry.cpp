#include "headless.h"
#include "dragonBones/armature/LayeredDeformBlend.h"
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <iostream>
int main() {
    task_support::Factory f;
    std::ifstream in("task_support/rig.json");
    std::string json((std::istreambuf_iterator<char>(in)), {});
    assert(f.parseDragonBonesData(json.c_str()));
    auto* a = f.buildArmature("rig", "fixture");
    assert(a && !a->getLayeredDeformBlending());
    a->setLayeredDeformBlending(true);
    assert(a->getLayeredDeformBlending());
    assert(a->getAnimation()->play("move"));
    a->advanceTime(.25f);
    auto* d = a->getSlot("mesh")->_deformVertices;
    assert(d && std::abs(d->vertices.at(0) - 1.f) < 1e-5f);
    a->setLayeredDeformBlending(false);
    assert(!a->getLayeredDeformBlending());
    a->dispose(); f.runtime.advanceTime(0);
    std::cout << "LAYERED_FFD_API_SINGLE_STATE_OK\n";
}
