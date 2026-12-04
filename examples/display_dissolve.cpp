// Headless adapter example for the DragonBones C++ display-dissolve extension.
//
// It builds a small real Armature from JSON with a skinned mesh (two bones,
// non-unit bind poses, FFD), an unskinned mesh with a different topology and
// an image whose TextureData carries a trimmed frame. It then drives
// Armature::advanceTime exactly like a windowless adapter would and prints the
// branch weights and the evaluated armature-space triangle vertices that
// getRenderBranches hands to the renderer.
//
// Build (via task_support/run.sh target) or manually:
//   c++ -std=c++17 -O0 -w -I. -I3rdParty \
//       examples/display_dissolve.cpp .task-build/libruntime.a \
//       -o .task-build/dissolve-example

#include "task_support/headless.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dragonBones;

namespace
{

const char* const kExampleJson = R"JSON(
{
  "version": "5.5", "name": "dissolve-example", "frameRate": 24,
  "armature": [
    {
      "name": "rig", "type": "Armature", "frameRate": 24,
      "bone": [
        { "name": "root" },
        { "name": "arm", "parent": "root", "transform": { "x": 2, "y": 0 } }
      ],
      "slot": [
        { "name": "coat", "parent": "arm", "displayIndex": 0 }
      ],
      "skin": [
        {
          "name": "default",
          "slot": [
            {
              "name": "coat",
              "display": [
                {
                  "type": "mesh", "name": "skin-cloth",
                  "vertices": [0, 0, 4, 0, 4, 3, 0, 3],
                  "uvs": [0, 0, 1, 0, 1, 1, 0, 1],
                  "triangles": [0, 1, 2, 0, 2, 3],
                  "weights": [
                    2, 0, 0.5, 1, 0.5,
                    2, 0, 0.5, 1, 0.5,
                    2, 0, 0.5, 1, 0.5,
                    2, 0, 0.5, 1, 0.5
                  ],
                  "slotPose": [1, 0, 0, 1, 1, -1],
                  "bonePose": [
                    0, 1, 0, 0, 1, 3, 0,
                    1, 1, 0, 0, 1, 2, 1
                  ]
                },
                {
                  "type": "mesh", "name": "plain-cloth",
                  "vertices": [0, 0, 2, 0, 2, 2, 0, 2, 1, 3],
                  "uvs": [0, 0, 1, 0, 1, 1, 0, 1, 0.5, 1],
                  "triangles": [0, 1, 2, 0, 2, 3, 3, 2, 4]
                },
                {
                  "type": "image", "name": "image-cloth",
                  "pivot": { "x": 0.25, "y": 0.5 }
                }
              ]
            }
          ]
        }
      ],
      "animation": [
        {
          "name": "move", "duration": 24, "playTimes": 0,
          "bone": [
            {
              "name": "root",
              "translateFrame": [
                { "duration": 12, "x": 0, "y": 0 },
                { "duration": 12, "x": 6, "y": 0 }
              ]
            }
          ],
          "ffd": [
            {
              "skin": "default", "slot": "coat", "name": "skin-cloth",
              "frame": [ { "duration": 24, "vertices": [1, 0, 0, 1, 1, 1, 0, 0] } ]
            },
            {
              "skin": "default", "slot": "coat", "name": "plain-cloth",
              "frame": [ { "duration": 24, "vertices": [0.5, 0, -0.5, 0.5, 0.5, 0.5, 0, 0, -0.25, 0.25] } ]
            }
          ]
        }
      ]
    }
  ]
}
)JSON";

void attachImageTexture(Armature* armature)
{
    SkinData* skin = armature->getArmatureData()->defaultSkin;
    std::vector<DisplayData*>* displays = skin->getDisplays("coat");
    ImageDisplayData* image = static_cast<ImageDisplayData*>((*displays)[2]);

    MemoryAtlas* atlas = BaseObject::borrowObject<MemoryAtlas>();
    atlas->scale = 1.0f;

    MemoryTexture* texture = BaseObject::borrowObject<MemoryTexture>();
    texture->name = "image-cloth";
    texture->region.x = 0.0f;
    texture->region.y = 0.0f;
    texture->region.width = 40.0f;
    texture->region.height = 20.0f;

    // A trimmed frame: the branch quad uses frame width/height (20x10) and
    // the existing pivot convention adds frame offset (2,3).
    Rectangle* frame = TextureData::createRectangle();
    frame->x = 2.0f;
    frame->y = 3.0f;
    frame->width = 20.0f;
    frame->height = 10.0f;
    texture->frame = frame;
    texture->parent = atlas;

    image->texture = texture;
}

void dumpBranches(Slot* slot, const char* tag)
{
    std::vector<SlotRenderBranch> branches;

    if (!slot->getRenderBranches(branches))
    {
        std::printf("[%s] getRenderBranches failed\n", tag);
        return;
    }

    std::printf("\n=== %s | displayIndex=%d branches=%zu ===\n",
                tag, slot->getDisplayIndex(), branches.size());

    for (std::size_t bi = 0; bi < branches.size(); ++bi)
    {
        const SlotRenderBranch& branch = branches[bi];
        const char* name = branch.displayData != nullptr ? branch.displayData->name.c_str() : "<null>";
        const char* typeName = branch.displayType == DisplayType::Image ? "image"
                              : branch.displayType == DisplayType::Mesh  ? "mesh"
                                                                          : "other";

        std::printf("  BRANCH[%zu] name=%-12s identity=%p alpha=%.3f type=%s vertices=%zu triangles=%zu\n",
                    bi, name, static_cast<const void*>(branch.displayData), branch.alpha, typeName,
                    branch.vertices.size() / 2, branch.triangles.size() / 3);

        for (std::size_t ti = 0; ti + 3 <= branch.triangles.size(); ti += 3)
        {
            const int i0 = branch.triangles[ti + 0];
            const int i1 = branch.triangles[ti + 1];
            const int i2 = branch.triangles[ti + 2];

            std::printf("    TRIANGLE %zu indices=(%d,%d,%d)\n", ti / 3, i0, i1, i2);
            std::printf("      v%d=(%9.4f,%9.4f)  v%d=(%9.4f,%9.4f)  v%d=(%9.4f,%9.4f)\n",
                        i0, branch.vertices[2 * i0], branch.vertices[2 * i0 + 1],
                        i1, branch.vertices[2 * i1], branch.vertices[2 * i1 + 1],
                        i2, branch.vertices[2 * i2], branch.vertices[2 * i2 + 1]);
        }
    }
}

} // namespace

int main()
{
    HeadlessFactory factory;

    if (factory.parseDragonBonesData(kExampleJson) == nullptr)
    {
        std::fprintf(stderr, "failed to parse example JSON\n");
        return 1;
    }

    Armature* armature = factory.buildArmature("rig");

    if (armature == nullptr)
    {
        std::fprintf(stderr, "failed to build armature\n");
        return 1;
    }

    Slot* coat = armature->getSlot("coat");

    if (coat == nullptr)
    {
        std::fprintf(stderr, "coat slot missing\n");
        return 1;
    }

    attachImageTexture(armature);

    if (armature->getAnimation()->play("move") == nullptr)
    {
        std::fprintf(stderr, "failed to play move\n");
        return 1;
    }

    // Start at t=0.25s (root step frame 0, root translation x=0).
    armature->advanceTime(0.25f);
    dumpBranches(coat, "initial skin-cloth active @t=0.25");

    // A -> B over 1s; half step. The leaving skin branch freezes its local
    // FFD deform but is re-skinned against the moving bones (t=0.75 root x=6).
    if (!coat->transitionToDisplay(1, 1.0f))
    {
        std::fprintf(stderr, "transition skin->plain failed\n");
        return 1;
    }

    armature->advanceTime(0.5f);
    dumpBranches(coat, "skin->plain half (skin=0.5 plain=0.5) @t=0.75");

    // Re-call to the image from the visible half weights: instant weights are
    // skin=0.5 plain=0.5 pic=0; half of the new ramp gives 0.25/0.25/0.5.
    if (!coat->transitionToDisplay(2, 1.0f))
    {
        std::fprintf(stderr, "transition plain->image failed\n");
        return 1;
    }

    armature->advanceTime(0.5f); // animation loops back to t=0.25 pose (root x=0)
    dumpBranches(coat, "restart to image half (skin=0.25 plain=0.25 pic=0.5) @t=1.25");

    armature->advanceTime(0.5f);
    dumpBranches(coat, "image settled (only pic=1) @t=1.75");

    // Transparent target fades the image out; no draw item remains at the end.
    if (!coat->transitionToDisplay(-1, 0.5f))
    {
        std::fprintf(stderr, "transition to transparent failed\n");
        return 1;
    }

    armature->advanceTime(0.25f);
    dumpBranches(coat, "fade to transparent half (pic=0.5) @t=2.0");

    armature->advanceTime(0.25f);
    dumpBranches(coat, "transparent complete (no branches) @t=2.25");

    armature->dispose();
    factory.runtime.advanceTime(0.0f);

    std::printf("\nEXAMPLE_COMPLETE\n");
    return 0;
}
