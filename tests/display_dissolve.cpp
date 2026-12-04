// Task tests for the explicit display-dissolve runtime extension.
//
// This file is linked together with task_support/driver.c (which provides main
// and task_check). It must not define main. Cases are registered in task_cases
// and grouped into Geometry / Redirect / Lifetime exactly as the driver expects.

#include "task_support/check.h"
#include "task_support/headless.h"

#include <rapidjson/document.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace dragonBones;

namespace
{

constexpr float kTol = 2.0e-4f;

bool nearly(float a, float b, float tol = kTol)
{
    return std::fabs(a - b) <= tol;
}

bool nearlyV(const std::vector<float>& actual, const std::vector<float>& expected, float tol = kTol)
{
    if (actual.size() != expected.size())
    {
        return false;
    }

    for (std::size_t i = 0; i < actual.size(); ++i)
    {
        if (!nearly(actual[i], expected[i], tol))
        {
            return false;
        }
    }

    return true;
}

const SlotRenderBranch* findBranch(const std::vector<SlotRenderBranch>& branches, const char* name)
{
    for (const auto& branch : branches)
    {
        if (branch.displayData != nullptr && branch.displayData->name == name)
        {
            return &branch;
        }
    }

    return nullptr;
}

std::map<std::string, float> weightMap(const std::vector<SlotRenderBranch>& branches)
{
    std::map<std::string, float> result;

    for (const auto& branch : branches)
    {
        if (branch.displayData != nullptr)
        {
            result[branch.displayData->name] = branch.alpha;
        }
    }

    return result;
}

// ---------------------------------------------------------------------------
// Shared fixture: one armature, two slots. The coat slot has five displays:
//   0 skin  : skinned 4-vertex / 2-triangle mesh, two bones, non-unit
//             slotPose and bonePose matrices, constant non-zero FFD.
//   1 plain : unskinned 5-vertex / 3-triangle mesh with its own FFD.
//   2 pic   : image with a pivot; the test attaches a TextureData with a frame.
//   3 noTex : image without any TextureData (transition must be rejected).
//   4 road  : Path display (parses to null display data; unsupported).
// The root bone translates in two steps (0 -> 6 at frame 12) so bone motion is
// observable through real Armature::advanceTime calls.
// ---------------------------------------------------------------------------
const char* const kMainJson = R"JSON(
{
  "version": "5.5", "name": "main", "frameRate": 24,
  "armature": [
    {
      "name": "rig", "type": "Armature", "frameRate": 24,
      "bone": [
        { "name": "root" },
        { "name": "arm", "parent": "root", "transform": { "x": 2, "y": 0 } }
      ],
      "slot": [
        { "name": "coat", "parent": "arm", "displayIndex": 0 },
        { "name": "hat", "parent": "root", "displayIndex": 0 }
      ],
      "skin": [
        {
          "name": "default",
          "slot": [
            {
              "name": "coat",
              "display": [
                {
                  "type": "mesh", "name": "skin",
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
                  "type": "mesh", "name": "plain",
                  "vertices": [0, 0, 2, 0, 2, 2, 0, 2, 1, 3],
                  "uvs": [0, 0, 1, 0, 1, 1, 0, 1, 0.5, 1],
                  "triangles": [0, 1, 2, 0, 2, 3, 3, 2, 4]
                },
                {
                  "type": "image", "name": "pic",
                  "pivot": { "x": 0.25, "y": 0.5 }
                },
                {
                  "type": "image", "name": "noTex",
                  "pivot": { "x": 0.5, "y": 0.5 }
                },
                {
                  "type": "path", "name": "road"
                }
              ]
            },
            {
              "name": "hat",
              "display": [
                {
                  "type": "mesh", "name": "hatMesh",
                  "vertices": [0, 0, 1, 0, 0, 1],
                  "uvs": [0, 0, 1, 0, 0, 1],
                  "triangles": [0, 1, 2]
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
              "skin": "default", "slot": "coat", "name": "skin",
              "frame": [ { "duration": 24, "vertices": [1, 0, 0, 1, 1, 1, 0, 0] } ]
            },
            {
              "skin": "default", "slot": "coat", "name": "plain",
              "frame": [ { "duration": 24, "vertices": [0.5, 0, -0.5, 0.5, 0.5, 0.5, 0, 0, -0.25, 0.25] } ]
            }
          ]
        }
      ]
    }
  ]
}
)JSON";

struct Env
{
    HeadlessFactory factory;
    std::vector<Armature*> armatures;
    bool loaded = false;

    ~Env()
    {
        for (Armature* armature : armatures)
        {
            if (armature != nullptr)
            {
                armature->dispose();
                factory.runtime.advanceTime(0.0f);
            }
        }
    }

    bool load(const char* json)
    {
        if (loaded)
        {
            return true;
        }

        loaded = factory.parseDragonBonesData(json) != nullptr;
        return loaded;
    }

    Armature* build(const char* armatureName = "rig")
    {
        if (!loaded)
        {
            return nullptr;
        }

        Armature* armature = factory.buildArmature(armatureName);

        if (armature != nullptr)
        {
            armatures.push_back(armature);
        }

        return armature;
    }
};

void attachFrameTexture(Armature* armature, const char* slotName, int displayIndex)
{
    SkinData* skin = armature->getArmatureData()->defaultSkin;
    std::vector<DisplayData*>* displays = skin->getDisplays(slotName);
    ImageDisplayData* image = static_cast<ImageDisplayData*>((*displays)[displayIndex]);

    MemoryAtlas* atlas = BaseObject::borrowObject<MemoryAtlas>();
    atlas->scale = 1.0f;

    MemoryTexture* texture = BaseObject::borrowObject<MemoryTexture>();
    texture->region.x = 0.0f;
    texture->region.y = 0.0f;
    texture->region.width = 40.0f;
    texture->region.height = 20.0f;

    Rectangle* frame = TextureData::createRectangle();
    frame->x = 2.0f;
    frame->y = 3.0f;
    frame->width = 20.0f;
    frame->height = 10.0f;
    texture->frame = frame;
    texture->parent = atlas;

    image->texture = texture;
}

// ---------------------------------------------------------------------------
// Independent 2D matrix reference (plain floats, written separately from the
// runtime evaluator). It re-parses the fixture JSON with RapidJSON and applies
// the documented DragonBones bake/skinning math against the live bone matrices
// produced by real Armature::advanceTime calls.
// ---------------------------------------------------------------------------
struct RMat
{
    float a, b, c, d, tx, ty;
};

RMat rMatFrom(const rapidjson::Value& v)
{
    return { v[0].GetFloat(), v[1].GetFloat(), v[2].GetFloat(), v[3].GetFloat(), v[4].GetFloat(), v[5].GetFloat() };
}

void rApply(const RMat& m, float x, float y, float& outX, float& outY, bool delta)
{
    outX = m.a * x + m.c * y;
    outY = m.b * x + m.d * y;

    if (!delta)
    {
        outX += m.tx;
        outY += m.ty;
    }
}

RMat rInvert(const RMat& m)
{
    const float n = m.a * m.d - m.b * m.c;
    RMat r;
    r.a = m.d / n;
    r.b = -m.b / n;
    r.c = -m.c / n;
    r.d = m.a / n;
    r.tx = (m.c * m.ty - m.d * m.tx) / n;
    r.ty = -(m.a * m.ty - m.b * m.tx) / n;
    return r;
}

const rapidjson::Value& firstDisplay(const rapidjson::Document& doc, const char* slotName, const char* displayName)
{
    const rapidjson::Value& armature = doc["armature"][0];
    const rapidjson::Value& skins = armature["skin"];

    for (const auto& skin : skins.GetArray())
    {
        for (const auto& slot : skin["slot"].GetArray())
        {
            if (std::string(slot["name"].GetString()) != slotName)
            {
                continue;
            }

            for (const auto& display : slot["display"].GetArray())
            {
                if (!display.IsNull() && std::string(display["name"].GetString()) == displayName)
                {
                    return display;
                }
            }
        }
    }

    static const rapidjson::Value invalid;
    return invalid;
}

// Expected armature-space vertices for the skinned "skin" display using the raw
// JSON layout and the current runtime bone matrices. ffdRaw are the raw per
// mesh-vertex FFD deltas of the frame active at the reference instant.
std::vector<float> refSkinnedSkin(Armature* armature, const rapidjson::Document& doc, const std::vector<float>& ffdRaw)
{
    const rapidjson::Value& display = firstDisplay(doc, "coat", "skin");
    const rapidjson::Value& bones = doc["armature"][0]["bone"];
    const rapidjson::Value& vertices = display["vertices"];
    const rapidjson::Value& weights = display["weights"];
    const rapidjson::Value& slotPose = display["slotPose"];
    const rapidjson::Value& bonePoses = display["bonePose"];

    const RMat slotMatrix = rMatFrom(slotPose);

    std::map<int, RMat> poseByRawIndex;
    const unsigned poseCount = bonePoses.Size() / 7;

    for (unsigned k = 0; k < poseCount; ++k)
    {
        const unsigned base = k * 7;
        const int rawIndex = bonePoses[base].GetInt();
        // Each bonePose block is flat: [rawBoneIndex, a, b, c, d, tx, ty].
        poseByRawIndex[rawIndex] = RMat{
            bonePoses[base + 1].GetFloat(),
            bonePoses[base + 2].GetFloat(),
            bonePoses[base + 3].GetFloat(),
            bonePoses[base + 4].GetFloat(),
            bonePoses[base + 5].GetFloat(),
            bonePoses[base + 6].GetFloat()
        };
    }

    const unsigned vertexCount = vertices.Size() / 2;
    std::vector<float> expected(vertexCount * 2, 0.0f);

    unsigned weightCursor = 0;

    for (unsigned i = 0; i < vertexCount; ++i)
    {
        const float vx = vertices[i * 2].GetFloat();
        const float vy = vertices[i * 2 + 1].GetFloat();

        float px, py;
        rApply(slotMatrix, vx, vy, px, py, false);

        const float fx = (i * 2 < ffdRaw.size()) ? ffdRaw[i * 2] : 0.0f;
        const float fy = (i * 2 + 1 < ffdRaw.size()) ? ffdRaw[i * 2 + 1] : 0.0f;

        float fdx, fdy;
        rApply(slotMatrix, fx, fy, fdx, fdy, true);

        const unsigned boneCount = weights[weightCursor++].GetUint();
        float gx = 0.0f;
        float gy = 0.0f;

        for (unsigned j = 0; j < boneCount; ++j)
        {
            const int rawBoneIndex = weights[weightCursor++].GetInt();
            const float weight = weights[weightCursor++].GetFloat();

            const RMat bonePose = poseByRawIndex[rawBoneIndex];
            const RMat bonePoseInv = rInvert(bonePose);

            float lx, ly;
            rApply(bonePoseInv, px, py, lx, ly, false);

            float dx, dy;
            rApply(bonePoseInv, fdx, fdy, dx, dy, true);

            const char* boneName = bones[rawBoneIndex]["name"].GetString();
            Bone* bone = armature->getBone(boneName);
            const Matrix& matrix = bone->globalTransformMatrix;

            const float xLocal = lx + dx;
            const float yLocal = ly + dy;

            gx += (matrix.a * xLocal + matrix.c * yLocal + matrix.tx) * weight;
            gy += (matrix.b * xLocal + matrix.d * yLocal + matrix.ty) * weight;
        }

        expected[i * 2] = gx;
        expected[i * 2 + 1] = gy;
    }

    return expected;
}

std::vector<float> refPlain(Armature* armature, const rapidjson::Document& doc, const std::vector<float>& ffdRaw)
{
    const rapidjson::Value& display = firstDisplay(doc, "coat", "plain");
    const rapidjson::Value& vertices = display["vertices"];
    const unsigned vertexCount = vertices.Size() / 2;

    const Matrix& slotMatrix = armature->getSlot("coat")->globalTransformMatrix;
    std::vector<float> expected(vertexCount * 2, 0.0f);
    Point point;

    for (unsigned i = 0; i < vertexCount; ++i)
    {
        float x = vertices[i * 2].GetFloat();
        float y = vertices[i * 2 + 1].GetFloat();

        if (i * 2 < ffdRaw.size())
        {
            x += ffdRaw[i * 2];
            y += ffdRaw[i * 2 + 1];
        }

        slotMatrix.transformPoint(x, y, point);
        expected[i * 2] = point.x;
        expected[i * 2 + 1] = point.y;
    }

    return expected;
}

std::vector<float> ffdRawByName(const rapidjson::Document& doc, const char* displayName)
{
    const rapidjson::Value& animations = doc["armature"][0]["animation"];

    for (const auto& animation : animations.GetArray())
    {
        if (!animation.HasMember("ffd"))
        {
            continue;
        }

        for (const auto& timeline : animation["ffd"].GetArray())
        {
            if (std::string(timeline["name"].GetString()) == displayName)
            {
                const rapidjson::Value& frameVertices = timeline["frame"][0]["vertices"];
                std::vector<float> raw(frameVertices.Size());

                for (std::size_t i = 0; i < frameVertices.Size(); ++i)
                {
                    raw[i] = frameVertices[i].GetFloat();
                }

                return raw;
            }
        }
    }

    return {};
}

rapidjson::Document parseMainJson()
{
    rapidjson::Document doc;
    doc.Parse(kMainJson);
    return doc;
}

// Advance the shared fixture to t=0.25s of "move" (root step frame 0, x=0).
static int poseAtQuarter(Armature* armature)
{
    TASK_CHECK(armature->getAnimation()->play("move"));
    armature->advanceTime(0.25f);
    return 0;
}

} // namespace

// ===========================================================================
// Geometry group
// ===========================================================================

static int case_geometry_skinned_reference()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    TASK_CHECK(poseAtQuarter(armature) == 0);

    std::vector<SlotRenderBranch> branches;
    TASK_CHECK(slot->getRenderBranches(branches));
    TASK_CHECK(branches.size() == 1);

    const SlotRenderBranch* branch = findBranch(branches, "skin");
    TASK_CHECK(branch != nullptr);
    TASK_CHECK(branch->displayData != nullptr);
    TASK_CHECK(branch->displayData->type == DisplayType::Mesh);
    TASK_CHECK(std::fabs(branch->alpha - 1.0f) < 1.0e-6f);
    TASK_CHECK(branch->vertices.size() == 8);
    TASK_CHECK(branch->triangles.size() == 6);
    TASK_CHECK(branch->triangles == std::vector<int>({ 0, 1, 2, 0, 2, 3 }));

    // Hand-derived anchors for the chosen non-unit slotPose/bonePose and FFD.
    // At t=0.25 root matrix is identity-ish (root translate frame 0 x=0) and
    // the arm bone global translation is 2 (its data transform x=2).
    const std::vector<float> handExpected = {
        0.5f, -1.5f,
        3.5f, -0.5f,
        4.5f,  2.5f,
        -0.5f, 1.5f
    };
    TASK_CHECK(nearlyV(branch->vertices, handExpected, kTol));

    // Independent RapidJSON + matrix reference over every vertex.
    rapidjson::Document doc = parseMainJson();
    const std::vector<float> ffd = ffdRawByName(doc, "skin");
    const std::vector<float> reference = refSkinnedSkin(armature, doc, ffd);
    TASK_CHECK(nearlyV(branch->vertices, reference, kTol));

    // The returned vectors are owned copies: advancing the animation and
    // re-evaluating must not mutate the branch snapshot the adapter already got.
    const std::vector<float> savedVertices = branch->vertices;
    const std::vector<int> savedTriangles = branch->triangles;
    armature->advanceTime(0.5f); // t=0.75 -> root step frame 1, x=6
    TASK_CHECK(nearlyV(branch->vertices, savedVertices, 0.0f));
    TASK_CHECK(branch->triangles == savedTriangles);

    std::vector<SlotRenderBranch> refreshed;
    TASK_CHECK(slot->getRenderBranches(refreshed));
    const SlotRenderBranch* moved = findBranch(refreshed, "skin");
    TASK_CHECK(moved != nullptr);
    const std::vector<float> movedExpected = refSkinnedSkin(armature, parseMainJson(), ffd);
    TASK_CHECK(nearlyV(moved->vertices, movedExpected, kTol));
    TASK_CHECK(!nearlyV(moved->vertices, savedVertices, 1.0e-3f));

    return 0;
}

static int case_geometry_unskinned_topology_ffd()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    TASK_CHECK(poseAtQuarter(armature) == 0);

    // Immediate swap to the unskinned mesh with a different topology.
    TASK_CHECK(slot->transitionToDisplay(1, 0.0f));
    armature->advanceTime(0.0f); // Refresh slot matrix and first FFD frame sample.

    std::vector<SlotRenderBranch> branches;
    TASK_CHECK(slot->getRenderBranches(branches));
    TASK_CHECK(branches.size() == 1);

    const SlotRenderBranch* branch = findBranch(branches, "plain");
    TASK_CHECK(branch != nullptr);
    TASK_CHECK(branch->displayData->type == DisplayType::Mesh);
    TASK_CHECK(branch->vertices.size() == 10); // 5 vertices * 2
    TASK_CHECK(branch->triangles.size() == 9); // 3 triangles * 3
    TASK_CHECK(branch->triangles == std::vector<int>({ 0, 1, 2, 0, 2, 3, 3, 2, 4 }));

    // Hand anchors: slot matrix is the arm matrix at translate (2,0); FFD adds
    // the per-vertex deltas before the slot transform.
    const std::vector<float> handExpected = {
        2.5f, 0.0f,   // v0 (0,0)   + ( 0.50, 0.00)
        3.5f, 0.5f,   // v1 (2,0)   + (-0.50, 0.50)
        4.5f, 2.5f,   // v2 (2,2)   + ( 0.50, 0.50)
        2.0f, 2.0f,   // v3 (0,2)   + ( 0.00, 0.00)
        2.75f, 3.25f  // v4 (1,3)   + (-0.25, 0.25)
    };
    TASK_CHECK(nearlyV(branch->vertices, handExpected, kTol));

    rapidjson::Document doc = parseMainJson();
    const std::vector<float> ffd = ffdRawByName(doc, "plain");
    const std::vector<float> reference = refPlain(armature, doc, ffd);
    TASK_CHECK(nearlyV(branch->vertices, reference, kTol));

    return 0;
}

static int case_geometry_image_frame_pivot()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    attachFrameTexture(armature, "coat", 2);

    TASK_CHECK(poseAtQuarter(armature) == 0);

    TASK_CHECK(slot->transitionToDisplay(2, 0.0f));
    armature->advanceTime(0.0f); // Compute the image slot armature matrix.

    std::vector<SlotRenderBranch> branches;
    TASK_CHECK(slot->getRenderBranches(branches));
    const SlotRenderBranch* branch = findBranch(branches, "pic");
    TASK_CHECK(branch != nullptr);
    TASK_CHECK(branch->displayData->type == DisplayType::Image);
    TASK_CHECK(branch->texture != nullptr);
    TASK_CHECK(branch->vertices.size() == 8);
    TASK_CHECK(branch->triangles == std::vector<int>({ 0, 1, 2, 1, 2, 3 }));

    // Texture frame is 20x10 at (2,3) inside a 40x20 region; pivot JSON is
    // (0.25, 0.5). Existing pivot convention yields pivot (7,8); the slot matrix
    // is the arm matrix at translate (2,0) at t=0.25.
    const std::vector<float> expected = {
        -5.0f, -8.0f,
        -5.0f,  2.0f,
        15.0f, -8.0f,
        15.0f,  2.0f
    };
    TASK_CHECK(nearlyV(branch->vertices, expected, kTol));

    // The adapter owns the returned arrays: mutate the delivered copy and prove a
    // subsequent evaluation still produces the original geometry.
    TASK_CHECK(branches.size() == 1);
    branches[0].vertices[0] = 12345.0f;
    std::vector<SlotRenderBranch> again;
    TASK_CHECK(slot->getRenderBranches(again));
    const SlotRenderBranch* fresh = findBranch(again, "pic");
    TASK_CHECK(fresh != nullptr);
    TASK_CHECK(nearly(fresh->vertices[0], expected[0], 0.0f));

    return 0;
}

static int case_geometry_hat_slot_independent_geometry()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();

    TASK_CHECK(poseAtQuarter(armature) == 0);

    Slot* coat = armature->getSlot("coat");
    Slot* hat = armature->getSlot("hat");
    TASK_CHECK(coat != nullptr);
    TASK_CHECK(hat != nullptr);

    std::vector<SlotRenderBranch> coatBranches;
    std::vector<SlotRenderBranch> hatBranches;
    TASK_CHECK(coat->getRenderBranches(coatBranches));
    TASK_CHECK(hat->getRenderBranches(hatBranches));

    const SlotRenderBranch* coatMesh = findBranch(coatBranches, "skin");
    const SlotRenderBranch* hatMesh = findBranch(hatBranches, "hatMesh");
    TASK_CHECK(coatMesh != nullptr);
    TASK_CHECK(hatMesh != nullptr);

    // The hat slot is parented to root (matrix translate 0 at frame 0) and its
    // unskinned triangle is the raw (0,0),(1,0),(0,1) triangle.
    TASK_CHECK(hatMesh->vertices.size() == 6);
    TASK_CHECK(nearlyV(hatMesh->vertices, std::vector<float>{ 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f }, kTol));
    TASK_CHECK(hatMesh->triangles == std::vector<int>({ 0, 1, 2 }));

    // Slots keep their own draw position: the coat mesh is offset by the arm
    // bone while the hat mesh stays at the root origin.
    TASK_CHECK(coatMesh->vertices[0] != hatMesh->vertices[0] ||
               coatMesh->vertices[1] != hatMesh->vertices[1]);

    return 0;
}

// ===========================================================================
// Redirect group: transition weights, identity reuse, step equivalence,
// transparent target and rejection atomicity.
// ===========================================================================

static int case_redirect_continuous_weights_example()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    const DisplayData* idA = (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[0];
    const DisplayData* idB = (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[1];
    const DisplayData* idC = (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[2];
    TASK_CHECK(idA != nullptr && idB != nullptr && idC != nullptr);

    // A -> B over one second; reach the halfway point: A=0.5, B=0.5.
    TASK_CHECK(slot->transitionToDisplay(1, 1.0f));
    TASK_CHECK(slot->getDisplayIndex() == 1); // displayIndex points at target immediately
    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> atHalf;
    TASK_CHECK(slot->getRenderBranches(atHalf));
    TASK_CHECK(atHalf.size() == 2);
    TASK_CHECK(atHalf[0].displayData == idA); // first-add order
    TASK_CHECK(atHalf[1].displayData == idB);
    TASK_CHECK(nearly(atHalf[0].alpha, 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(atHalf[1].alpha, 0.5f, 1.0e-6f));

    // Re-call to C from the visible half weights: instant state is A=.5 B=.5 C=0.
    TASK_CHECK(slot->transitionToDisplay(2, 1.0f));
    TASK_CHECK(slot->getDisplayIndex() == 2);

    std::vector<SlotRenderBranch> atRecall;
    TASK_CHECK(slot->getRenderBranches(atRecall));
    TASK_CHECK(atRecall.size() == 3);
    TASK_CHECK(atRecall[0].displayData == idA); // order preserved
    TASK_CHECK(atRecall[1].displayData == idB);
    TASK_CHECK(atRecall[2].displayData == idC); // new target appended last, from zero
    TASK_CHECK(nearly(atRecall[0].alpha, 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(atRecall[1].alpha, 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(atRecall[2].alpha, 0.0f, 1.0e-6f));

    // Half of the new ramp: A=.25, B=.25, C=.5.
    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> atQuarter;
    TASK_CHECK(slot->getRenderBranches(atQuarter));
    TASK_CHECK(atQuarter.size() == 3);
    const std::map<std::string, float> weights = weightMap(atQuarter);
    TASK_CHECK(nearly(weights.at("skin"), 0.25f, 1.0e-6f));
    TASK_CHECK(nearly(weights.at("plain"), 0.25f, 1.0e-6f));
    TASK_CHECK(nearly(weights.at("pic"), 0.5f, 1.0e-6f));

    // Complete the ramp: leaving branches are released, only C remains at 1.
    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> settled;
    TASK_CHECK(slot->getRenderBranches(settled));
    TASK_CHECK(settled.size() == 1);
    TASK_CHECK(settled[0].displayData == idC);
    TASK_CHECK(nearly(settled[0].alpha, 1.0f, 1.0e-6f));
    TASK_CHECK(slot->getDisplayIndex() == 2);

    return 0;
}

static int case_redirect_big_step_matches_small_steps()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));

    Armature* big = env.build();
    Armature* small = env.build();
    TASK_CHECK(big != nullptr && small != nullptr);
    attachFrameTexture(big, "coat", 2); // shared DisplayData cache

    Slot* bigSlot = big->getSlot("coat");
    Slot* smallSlot = small->getSlot("coat");

    // Same transition; the big run advances one 0.5s step, the small run two
    // 0.25s steps summing to the same total.
    TASK_CHECK(bigSlot->transitionToDisplay(1, 1.0f));
    TASK_CHECK(smallSlot->transitionToDisplay(1, 1.0f));

    big->advanceTime(0.5f);
    small->advanceTime(0.25f);
    small->advanceTime(0.25f);

    std::vector<SlotRenderBranch> bigHalf;
    std::vector<SlotRenderBranch> smallHalf;
    TASK_CHECK(bigSlot->getRenderBranches(bigHalf));
    TASK_CHECK(smallSlot->getRenderBranches(smallHalf));
    TASK_CHECK(bigHalf.size() == 2 && smallHalf.size() == 2);

    const std::map<std::string, float> bigWeights = weightMap(bigHalf);
    const std::map<std::string, float> smallWeights = weightMap(smallHalf);
    TASK_CHECK(bigWeights.at("skin") == smallWeights.at("skin"));
    TASK_CHECK(bigWeights.at("plain") == smallWeights.at("plain"));
    TASK_CHECK(nearly(bigWeights.at("skin"), 0.5f, 1.0e-7f));
    TASK_CHECK(nearly(bigWeights.at("plain"), 0.5f, 1.0e-7f));

    // Geometry is evaluated from the same bind pose and snapshots, so the
    // branch vertex copies agree as well.
    for (std::size_t i = 0; i < bigHalf.size(); ++i)
    {
        TASK_CHECK(bigHalf[i].displayData == smallHalf[i].displayData);
        TASK_CHECK(bigHalf[i].triangles == smallHalf[i].triangles);
        TASK_CHECK(nearlyV(bigHalf[i].vertices, smallHalf[i].vertices, 1.0e-5f));
    }

    // Reach completion with different chunking; both converge to plain alpha 1.
    big->advanceTime(0.5f);
    small->advanceTime(0.25f);
    small->advanceTime(0.25f);

    std::vector<SlotRenderBranch> bigDone;
    std::vector<SlotRenderBranch> smallDone;
    TASK_CHECK(bigSlot->getRenderBranches(bigDone));
    TASK_CHECK(smallSlot->getRenderBranches(smallDone));
    TASK_CHECK(bigDone.size() == 1 && smallDone.size() == 1);
    TASK_CHECK(bigDone[0].displayData->name == "plain");
    TASK_CHECK(smallDone[0].displayData->name == "plain");
    TASK_CHECK(nearly(bigDone[0].alpha, 1.0f, 1.0e-6f));
    TASK_CHECK(nearly(smallDone[0].alpha, 1.0f, 1.0e-6f));

    return 0;
}

static int case_redirect_reselect_identity()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    const DisplayData* idA = (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[0];
    const DisplayData* idB = (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[1];

    TASK_CHECK(slot->transitionToDisplay(1, 1.0f)); // A -> B
    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> half;
    TASK_CHECK(slot->getRenderBranches(half));
    TASK_CHECK(half.size() == 2);
    const SlotRenderBranch* aBefore = findBranch(half, "skin");
    TASK_CHECK(aBefore != nullptr);
    const DisplayData* aIdentity = aBefore->displayData;
    TASK_CHECK(aIdentity == idA);

    // Re-select the still-present A: same branch identity and current alpha,
    // no second A is created.
    TASK_CHECK(slot->transitionToDisplay(0, 1.0f));
    TASK_CHECK(slot->getDisplayIndex() == 0);

    std::vector<SlotRenderBranch> reselected;
    TASK_CHECK(slot->getRenderBranches(reselected));
    TASK_CHECK(reselected.size() == 2);
    int aCount = 0;
    for (const auto& branch : reselected)
    {
        if (branch.displayData == idA)
        {
            ++aCount;
        }
    }
    TASK_CHECK(aCount == 1);
    TASK_CHECK(reselected[0].displayData == idA); // identity keeps first-add position
    TASK_CHECK(reselected[1].displayData == idB);
    // New ramp starts from A=0.5/B=0.5 toward A=1/B=0.
    TASK_CHECK(nearly(reselected[0].alpha, 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(reselected[1].alpha, 0.5f, 1.0e-6f));

    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> mid;
    TASK_CHECK(slot->getRenderBranches(mid));
    const std::map<std::string, float> weights = weightMap(mid);
    TASK_CHECK(nearly(weights.at("skin"), 0.75f, 1.0e-6f));
    TASK_CHECK(nearly(weights.at("plain"), 0.25f, 1.0e-6f));

    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> done;
    TASK_CHECK(slot->getRenderBranches(done));
    TASK_CHECK(done.size() == 1);
    TASK_CHECK(done[0].displayData == idA);
    TASK_CHECK(nearly(done[0].alpha, 1.0f, 1.0e-6f));

    return 0;
}

static int case_redirect_transparent_target_and_invalid()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    // Transparent target with a duration: outgoing image fades then disappears.
    TASK_CHECK(slot->transitionToDisplay(2, 1.0f)); // A -> pic
    armature->advanceTime(0.5f);
    std::vector<SlotRenderBranch> picHalf;
    TASK_CHECK(slot->getRenderBranches(picHalf));
    TASK_CHECK(findBranch(picHalf, "pic") != nullptr);
    TASK_CHECK(nearly(findBranch(picHalf, "pic")->alpha, 0.5f, 1.0e-6f));

    TASK_CHECK(slot->transitionToDisplay(-1, 0.5f)); // transparent restart from A=.5/pic=.5
    TASK_CHECK(slot->getDisplayIndex() == -1);
    armature->advanceTime(0.25f);
    std::vector<SlotRenderBranch> fade;
    TASK_CHECK(slot->getRenderBranches(fade));
    const SlotRenderBranch* fading = findBranch(fade, "pic");
    TASK_CHECK(fading != nullptr);
    // Restart ramps from the currently visible .5 weights; at half of the new
    // 0.5s ramp toward zero the weight is 0.25 (same restart rule as the
    // A=.5/B=.5 -> C example).
    TASK_CHECK(nearly(fading->alpha, 0.25f, 1.0e-6f));
    TASK_CHECK(fading->vertices.size() == 8);

    armature->advanceTime(0.25f);
    std::vector<SlotRenderBranch> empty;
    TASK_CHECK(slot->getRenderBranches(empty));
    TASK_CHECK(empty.empty()); // transparent target produces no draw item
    TASK_CHECK(slot->getDisplayIndex() == -1);

    // seconds=0 to transparent is immediate.
    TASK_CHECK(slot->transitionToDisplay(0, 1.0f)); // recover A
    TASK_CHECK(slot->transitionToDisplay(-1, 0.0f));
    std::vector<SlotRenderBranch> instantEmpty;
    TASK_CHECK(slot->getRenderBranches(instantEmpty));
    TASK_CHECK(instantEmpty.empty());

    // Invalid requests are rejected and leave index/branches/progress untouched.
    TASK_CHECK(slot->transitionToDisplay(0, 1.0f)); // A again, active ramp
    armature->advanceTime(0.25f);
    std::vector<SlotRenderBranch> beforeInvalid;
    TASK_CHECK(slot->getRenderBranches(beforeInvalid));
    const int indexBefore = slot->getDisplayIndex();
    const std::map<std::string, float> weightsBefore = weightMap(beforeInvalid);

    TASK_CHECK(!slot->transitionToDisplay(0, -0.5f));
    TASK_CHECK(!slot->transitionToDisplay(0, std::numeric_limits<float>::quiet_NaN()));
    TASK_CHECK(!slot->transitionToDisplay(0, std::numeric_limits<float>::infinity()));
    TASK_CHECK(!slot->transitionToDisplay(-2, 0.1f));
    TASK_CHECK(!slot->transitionToDisplay(99, 0.1f));
    TASK_CHECK(!slot->transitionToDisplay(3, 0.1f)); // image without texture
    TASK_CHECK(!slot->transitionToDisplay(4, 0.1f)); // path / null data

    TASK_CHECK(slot->getDisplayIndex() == indexBefore);
    std::vector<SlotRenderBranch> afterInvalid;
    TASK_CHECK(slot->getRenderBranches(afterInvalid));
    TASK_CHECK(weightMap(afterInvalid) == weightsBefore);
    TASK_CHECK(afterInvalid.size() == beforeInvalid.size());

    // The rejected calls did not consume or reset transition time.
    armature->advanceTime(0.75f); // total 1.0s of the original ramp
    std::vector<SlotRenderBranch> afterProgress;
    TASK_CHECK(slot->getRenderBranches(afterProgress));
    TASK_CHECK(afterProgress.size() == 1);
    TASK_CHECK(afterProgress[0].displayData ==
               (*armature->getArmatureData()->defaultSkin->getDisplays("coat"))[0]);
    TASK_CHECK(nearly(afterProgress[0].alpha, 1.0f, 1.0e-6f));

    return 0;
}

// ===========================================================================
// Lifetime group: frozen snapshots following bones, repeated switching,
// same-frame refresh, shared asset isolation and object-pool cleanup.
// ===========================================================================

static int case_lifetime_frozen_branch_follows_bones()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    TASK_CHECK(poseAtQuarter(armature) == 0); // t=0.25, root step frame 0 -> root x=0

    std::vector<SlotRenderBranch> atSwitch;
    TASK_CHECK(slot->getRenderBranches(atSwitch));
    const SlotRenderBranch* skinAtSwitch = findBranch(atSwitch, "skin");
    TASK_CHECK(skinAtSwitch != nullptr);
    const std::vector<float> switchVertices = skinAtSwitch->vertices;
    TASK_CHECK(nearlyV(switchVertices,
        std::vector<float>{ 0.5f, -1.5f, 3.5f, -0.5f, 4.5f, 2.5f, -0.5f, 1.5f }, kTol));

    // Leave skin for plain over one second. Skin's local deform is frozen at
    // this instant; it must keep being re-skinned against live bones.
    TASK_CHECK(slot->transitionToDisplay(1, 1.0f));

    armature->advanceTime(0.5f); // t=0.75 -> root step frame 1 -> root x=6

    std::vector<SlotRenderBranch> mid;
    TASK_CHECK(slot->getRenderBranches(mid));
    const SlotRenderBranch* frozenSkin = findBranch(mid, "skin");
    const SlotRenderBranch* livePlain = findBranch(mid, "plain");
    TASK_CHECK(frozenSkin != nullptr);
    TASK_CHECK(livePlain != nullptr);
    TASK_CHECK(nearly(frozenSkin->alpha, 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(livePlain->alpha, 0.5f, 1.0e-6f));

    // The frozen branch moved with the arm: v0 shifted by ~+6 in x (the root
    // translation propagates through both weighted bones).
    TASK_CHECK(nearly(frozenSkin->vertices[0], switchVertices[0] + 6.0f, 2.0e-3f));
    TASK_CHECK(frozenSkin->vertices[0] > switchVertices[0] + 5.0f);

    // Independent reference using the switch-time constant FFD and the CURRENT
    // bone matrices must match the frozen branch (local deform not re-sampled
    // from the moving FFD timeline).
    rapidjson::Document doc = parseMainJson();
    const std::vector<float> ffd = ffdRawByName(doc, "skin");
    const std::vector<float> reference = refSkinnedSkin(armature, doc, ffd);
    TASK_CHECK(nearlyV(frozenSkin->vertices, reference, kTol));

    // And the frozen result must NOT equal a hypothetical re-sample with a
    // different deform: sanity-check the reference itself moved with bones
    // versus the switch anchors.
    TASK_CHECK(!nearlyV(reference, switchVertices, 1.0e-3f));

    return 0;
}

static int case_lifetime_repeated_switching_weights()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    const char* sequence[] = { "skin", "plain", "pic", "skin", "pic", "plain", "skin" };
    const int indices[] = { 0, 1, 2, 0, 2, 1, 0 };

    for (int step = 0; step < 7; ++step)
    {
        const float duration = (step % 2 == 0) ? 1.0f : 0.4f;
        TASK_CHECK(slot->transitionToDisplay(indices[step], duration));
        TASK_CHECK(slot->getDisplayIndex() == indices[step]);

        // A zero step only refreshes pose and never consumes transition time.
        armature->advanceTime(0.0f);

        std::vector<SlotRenderBranch> branches;
        TASK_CHECK(slot->getRenderBranches(branches));

        float weightSum = 0.0f;
        for (const auto& branch : branches)
        {
            TASK_CHECK(branch.alpha >= -1.0e-6f && branch.alpha <= 1.0f + 1.0e-6f);
            weightSum += branch.alpha;
        }

        // Restart weights are convex and destinations sum to one, so the
        // visible branch weights always sum to one (zero-alpha new target at
        // the call instant is included).
        TASK_CHECK(nearly(weightSum, 1.0f, 1.0e-5f));

        // Advance to completion (two chunks for the 0.4s ramp to exercise steps).
        armature->advanceTime(duration * 0.6f);
        armature->advanceTime(duration * 0.4f + 1.0e-4f);

        std::vector<SlotRenderBranch> done;
        TASK_CHECK(slot->getRenderBranches(done));
        TASK_CHECK(done.size() == 1);
        TASK_CHECK(done[0].displayData != nullptr);
        TASK_CHECK(std::string(done[0].displayData->name) == sequence[step]);
        TASK_CHECK(nearly(done[0].alpha, 1.0f, 1.0e-6f));
    }

    return 0;
}

static int case_lifetime_same_frame_offset_refresh()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    TASK_CHECK(poseAtQuarter(armature) == 0); // root frame 0 x=0; arm data x=2

    // Start a short A -> pic dissolve, then change the arm bone offset and
    // force an invalidation; advanceTime(0) must refresh matrices/pose without
    // consuming transition time.
    TASK_CHECK(slot->transitionToDisplay(2, 0.25f));

    Bone* armBone = armature->getBone("arm");
    TASK_CHECK(armBone != nullptr);
    armBone->offset.x = 4.0f; // arm global translation becomes 2 + 4 = 6

    armature->invalidUpdate("", true);
    armature->advanceTime(0.0f);

    TASK_CHECK(nearly(armBone->globalTransformMatrix.tx, 6.0f, 1.0e-5f));

    std::vector<SlotRenderBranch> branches;
    TASK_CHECK(slot->getRenderBranches(branches));

    // Zero elapsed: the new pic target is still at weight 0 and the leaving
    // skin branch at weight 1 (transition time not consumed).
    const SlotRenderBranch* pic = findBranch(branches, "pic");
    const SlotRenderBranch* skin = findBranch(branches, "skin");
    TASK_CHECK(pic != nullptr);
    TASK_CHECK(skin != nullptr);
    TASK_CHECK(nearly(pic->alpha, 0.0f, 1.0e-6f));
    TASK_CHECK(nearly(skin->alpha, 1.0f, 1.0e-6f));

    // The image vertices must use the refreshed slot matrix (arm tx=6) and the
    // frame/pivot convention: expected x = cornerX - 7 + 6, y = cornerY - 8.
    const std::vector<float> expected = {
        -1.0f, -8.0f,
        -1.0f,  2.0f,
        19.0f, -8.0f,
        19.0f,  2.0f
    };
    TASK_CHECK(nearlyV(pic->vertices, expected, kTol));

    // The leaving skinned branch also follows the offset bone immediately.
    rapidjson::Document doc = parseMainJson();
    const std::vector<float> ffd = ffdRawByName(doc, "skin");
    const std::vector<float> reference = refSkinnedSkin(armature, doc, ffd);
    TASK_CHECK(nearlyV(skin->vertices, reference, kTol));

    // A positive step consumes the ramp and settles on pic.
    armature->advanceTime(0.25f);
    std::vector<SlotRenderBranch> settled;
    TASK_CHECK(slot->getRenderBranches(settled));
    TASK_CHECK(settled.size() == 1);
    TASK_CHECK(settled[0].displayData->name == "pic");
    TASK_CHECK(nearly(settled[0].alpha, 1.0f, 1.0e-6f));

    return 0;
}

static int case_lifetime_shared_asset_isolation()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    Armature* a1 = env.build();
    TASK_CHECK(a1 != nullptr);
    attachFrameTexture(a1, "coat", 2);

    // Second role shares the same parsed ArmatureData / DisplayData cache.
    Armature* a2 = env.build(); // same factory -> same cached data
    TASK_CHECK(a2 != nullptr);

    Slot* s1 = a1->getSlot("coat");
    Slot* s2 = a2->getSlot("coat");
    TASK_CHECK(s1 != nullptr && s2 != nullptr && s1 != s2);
    TASK_CHECK(s1->getSlotData() == s2->getSlotData());

    poseAtQuarter(a1); // a1 animated to t=0.25 (root step frame 0)

    // a1 starts a dissolve; a2 stays at its bind pose with no transition.
    TASK_CHECK(s1->transitionToDisplay(2, 1.0f));
    a1->advanceTime(0.5f); // a1 time reaches 0.75 -> root step frame 1 x=6

    std::vector<SlotRenderBranch> b1;
    std::vector<SlotRenderBranch> b2;
    TASK_CHECK(s1->getRenderBranches(b1));
    TASK_CHECK(s2->getRenderBranches(b2));

    const SlotRenderBranch* p1 = findBranch(b1, "pic");
    const SlotRenderBranch* a1Skin = findBranch(b1, "skin");
    const SlotRenderBranch* a2Skin = findBranch(b2, "skin");
    TASK_CHECK(p1 != nullptr && a1Skin != nullptr && a2Skin != nullptr);

    // Original DisplayData identity is the shared cache object across roles.
    TASK_CHECK(a2Skin->displayData == a1Skin->displayData);
    TASK_CHECK(a2Skin->displayData ==
               (*a2->getArmatureData()->defaultSkin->getDisplays("coat"))[0]);

    // a2 has no dissolve state: single opaque skin branch at bind pose.
    TASK_CHECK(b2.size() == 1);
    TASK_CHECK(nearly(a2Skin->alpha, 1.0f, 1.0e-6f));
    TASK_CHECK(nearly(a2->getBone("arm")->globalTransformMatrix.tx, 2.0f, 1.0e-5f));

    // a1's pose/state is independent: its frozen skin reflects root x=6.
    TASK_CHECK(a1Skin->vertices[0] > 5.0f);
    TASK_CHECK(!nearlyV(a1Skin->vertices, a2Skin->vertices, 1.0e-3f));

    // Changing a1 bone offset must not touch the shared asset or a2. At t=0.75
    // root tx=6; arm bind x=2 plus offset 5 gives arm global tx = 13.
    a1->getBone("arm")->offset.x = 5.0f;
    a1->invalidUpdate("arm", true);
    a1->advanceTime(0.0f);
    TASK_CHECK(nearly(a2->getBone("arm")->globalTransformMatrix.tx, 2.0f, 1.0e-5f));
    TASK_CHECK(nearly(a1->getBone("arm")->globalTransformMatrix.tx, 13.0f, 1.0e-5f));
    std::vector<SlotRenderBranch> b1After;
    TASK_CHECK(s1->getRenderBranches(b1After));
    TASK_CHECK(findBranch(b1After, "skin") != nullptr);

    // The shared cache stays open and can build yet another role.
    TASK_CHECK(env.factory.getDragonBonesData("main") != nullptr);
    Armature* a3 = env.build();
    TASK_CHECK(a3 != nullptr);
    TASK_CHECK(a3->getSlot("coat") != nullptr);

    return 0;
}

static int case_lifetime_pool_and_display_list_cleanup()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    // Populate branch state (including an owned deform snapshot).
    TASK_CHECK(slot->transitionToDisplay(1, 1.0f));
    armature->advanceTime(0.5f);
    TASK_CHECK(slot->transitionToDisplay(2, 1.0f));

    Slot* rawSlot = slot;

    // Dispose through the runtime object buffer and flush the pool.
    armature->dispose();
    env.factory.runtime.advanceTime(0.0f);

    // A cleared/pooled slot reports failure and leaves out untouched.
    std::vector<SlotRenderBranch> sentinel;
    SlotRenderBranch marker;
    marker.alpha = 42.0f;
    marker.vertices = { 1.0f, 2.0f, 3.0f };
    sentinel.push_back(marker);

    TASK_CHECK(!rawSlot->getRenderBranches(sentinel));
    TASK_CHECK(sentinel.size() == 1);
    TASK_CHECK(nearly(sentinel[0].alpha, 42.0f, 0.0f));
    TASK_CHECK(sentinel[0].vertices.size() == 3);

    // Reuse the same factory/cache to build a fresh role: dissolve state must be
    // gone (no stale branches/weights from the disposed slot).
    Armature* rebuilt = env.build();
    TASK_CHECK(rebuilt != nullptr);
    Slot* fresh = rebuilt->getSlot("coat");
    TASK_CHECK(fresh != nullptr);

    std::vector<SlotRenderBranch> freshBranches;
    TASK_CHECK(fresh->getRenderBranches(freshBranches));
    TASK_CHECK(freshBranches.size() == 1);
    TASK_CHECK(freshBranches[0].displayData != nullptr);
    TASK_CHECK(freshBranches[0].displayData->name == "skin");
    TASK_CHECK(nearly(freshBranches[0].alpha, 1.0f, 1.0e-6f));

    // A new transition from the clean slot behaves from zero state.
    TASK_CHECK(fresh->transitionToDisplay(1, 0.25f));
    rebuilt->advanceTime(0.125f);
    std::vector<SlotRenderBranch> ramp;
    TASK_CHECK(fresh->getRenderBranches(ramp));
    TASK_CHECK(ramp.size() == 2);
    const std::map<std::string, float> weights = weightMap(ramp);
    TASK_CHECK(nearly(weights.at("skin"), 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(weights.at("plain"), 0.5f, 1.0e-6f));

    // Clearing the display list drops tracked dissolve branches.
    TASK_CHECK(fresh->transitionToDisplay(2, 1.0f));
    rebuilt->advanceTime(0.5f);
    fresh->setDisplayList({});
    std::vector<SlotRenderBranch> afterClear;
    TASK_CHECK(fresh->getRenderBranches(afterClear));
    TASK_CHECK(afterClear.size() == 1); // lazy current display only, no stale ramp
    TASK_CHECK(nearly(afterClear[0].alpha, 1.0f, 1.0e-6f));

    fresh->setRawDisplayDatas(nullptr);
    fresh->setDisplayList({});
    std::vector<SlotRenderBranch> emptyAfterClear;
    TASK_CHECK(fresh->getRenderBranches(emptyAfterClear));
    TASK_CHECK(emptyAfterClear.empty());

    return 0;
}

static int case_lifetime_slot_order_grouping()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();

    TASK_CHECK(poseAtQuarter(armature) == 0);

    // Adapter-style consumption: walk slots in Armature order and consume each
    // slot's branches as one contiguous group.
    std::vector<std::string> drawSequence;
    const std::vector<Slot*>& slots = armature->getSlots();
    TASK_CHECK(slots.size() == 2);

    for (Slot* slot : slots)
    {
        std::vector<SlotRenderBranch> branches;
        TASK_CHECK(slot->getRenderBranches(branches));

        for (const SlotRenderBranch& branch : branches)
        {
            drawSequence.push_back(slot->getName() + ":" +
                                   (branch.displayData != nullptr ? branch.displayData->name : "?"));
        }
    }

    // Parse/zOrder order is coat (z=0) before hat (z=1).
    TASK_CHECK(slots[0]->getName() == "coat");
    TASK_CHECK(slots[1]->getName() == "hat");

    bool sawCoat = false;
    bool sawHat = false;
    for (const std::string& item : drawSequence)
    {
        if (item.rfind("coat:", 0) == 0)
        {
            TASK_CHECK(!sawHat); // coat branches must not interleave with hat
            sawCoat = true;
        }
        else if (item.rfind("hat:", 0) == 0)
        {
            sawHat = true;
        }
    }
    TASK_CHECK(sawCoat && sawHat);
    TASK_CHECK(drawSequence.size() == 2); // coat skin + hat mesh at bind/quarter pose

    // A dissolve on coat does not reorder slots or cross the other slot.
    Slot* coat = armature->getSlot("coat");
    TASK_CHECK(coat->transitionToDisplay(1, 1.0f));
    armature->advanceTime(0.5f);

    drawSequence.clear();
    for (Slot* slot : armature->getSlots())
    {
        std::vector<SlotRenderBranch> branches;
        TASK_CHECK(slot->getRenderBranches(branches));
        for (const SlotRenderBranch& branch : branches)
        {
            drawSequence.push_back(slot->getName() + ":" +
                                   (branch.displayData != nullptr ? branch.displayData->name : "?"));
        }
    }

    TASK_CHECK(armature->getSlots()[0]->getName() == "coat");
    TASK_CHECK(armature->getSlots()[1]->getName() == "hat");
    TASK_CHECK(drawSequence.size() == 3); // coat now has skin+plain, hat has hatMesh
    TASK_CHECK(drawSequence[0].rfind("coat:", 0) == 0);
    TASK_CHECK(drawSequence[1].rfind("coat:", 0) == 0);
    TASK_CHECK(drawSequence[2].rfind("hat:", 0) == 0);

    return 0;
}

static int case_lifetime_transparent_fade_geometry_fresh()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    Armature* armature = env.build();
    TASK_CHECK(armature != nullptr);
    Slot* slot = armature->getSlot("coat");
    attachFrameTexture(armature, "coat", 2);

    TASK_CHECK(poseAtQuarter(armature) == 0); // t=0.25, root frame 0 x=0

    // Settle on the image first (ramp long enough to complete).
    TASK_CHECK(slot->transitionToDisplay(2, 1.0f));
    armature->advanceTime(1.0f); // t=1.25 -> loops to root frame 0 pose
    std::vector<SlotRenderBranch> settledPic;
    TASK_CHECK(slot->getRenderBranches(settledPic));
    TASK_CHECK(settledPic.size() == 1);
    TASK_CHECK(settledPic[0].displayData->name == "pic");

    // Fade the image to the transparent target while the arm animation moves
    // the root to its step frame x=6 (t=1.75). With displayIndex == -1 the
    // legacy Slot update skips the slot matrix refresh; the branch geometry
    // must still be evaluated from the current parent bone matrix.
    TASK_CHECK(slot->transitionToDisplay(-1, 1.0f));
    armature->advanceTime(0.5f);

    TASK_CHECK(slot->getDisplayIndex() == -1);
    std::vector<SlotRenderBranch> fading;
    TASK_CHECK(slot->getRenderBranches(fading));
    const SlotRenderBranch* pic = findBranch(fading, "pic");
    TASK_CHECK(pic != nullptr);
    TASK_CHECK(nearly(pic->alpha, 0.5f, 1.0e-6f));

    // arm global tx = root 6 + arm bind x 2 = 8; pivot (7,8); frame 20x10.
    const std::vector<float> expectedAtRootSix = {
        1.0f, -8.0f,
        1.0f,  2.0f,
        21.0f, -8.0f,
        21.0f,  2.0f
    };
    TASK_CHECK(nearlyV(pic->vertices, expectedAtRootSix, kTol));

    armature->advanceTime(0.5f);
    std::vector<SlotRenderBranch> gone;
    TASK_CHECK(slot->getRenderBranches(gone));
    TASK_CHECK(gone.empty());

    return 0;
}

static int case_lifetime_time_scale_independent()
{
    Env env;
    TASK_CHECK(env.load(kMainJson));
    TASK_CHECK(env.build() != nullptr);
    Armature* armature = env.armatures.back();
    Slot* slot = armature->getSlot("coat");

    TASK_CHECK(armature->getAnimation()->play("move"));
    armature->getAnimation()->timeScale = 4.0f; // Animation time runs fast...

    TASK_CHECK(slot->transitionToDisplay(1, 1.0f));

    // The dissolve clock counts the raw Armature::advanceTime argument (0.5),
    // unaffected by Animation.timeScale (which scales only animation sampling).
    armature->advanceTime(0.5f);

    std::vector<SlotRenderBranch> branches;
    TASK_CHECK(slot->getRenderBranches(branches));
    const std::map<std::string, float> weights = weightMap(branches);
    TASK_CHECK(nearly(weights.at("skin"), 0.5f, 1.0e-6f));
    TASK_CHECK(nearly(weights.at("plain"), 0.5f, 1.0e-6f));

    armature->getAnimation()->timeScale = 1.0f;
    armature->advanceTime(0.5f);
    std::vector<SlotRenderBranch> done;
    TASK_CHECK(slot->getRenderBranches(done));
    TASK_CHECK(done.size() == 1);
    TASK_CHECK(done[0].displayData->name == "plain");
    TASK_CHECK(nearly(done[0].alpha, 1.0f, 1.0e-6f));

    return 0;
}

// ---------------------------------------------------------------------------
// Case registry consumed by task_support/driver.c.
// ---------------------------------------------------------------------------
const struct task_case task_cases[] = {
    { "Geometry",  "skinned_two_bone_matrix_reference", case_geometry_skinned_reference },
    { "Geometry",  "unskinned_topology_ffd_reference",   case_geometry_unskinned_topology_ffd },
    { "Geometry",  "image_frame_pivot_quad",             case_geometry_image_frame_pivot },
    { "Geometry",  "second_slot_independent_geometry",   case_geometry_hat_slot_independent_geometry },

    { "Redirect",  "continuous_weights_recall_example", case_redirect_continuous_weights_example },
    { "Redirect",  "big_step_matches_small_steps",       case_redirect_big_step_matches_small_steps },
    { "Redirect",  "reselect_existing_identity",         case_redirect_reselect_identity },
    { "Redirect",  "transparent_target_and_invalid",    case_redirect_transparent_target_and_invalid },

    { "Lifetime",  "frozen_branch_follows_bones",       case_lifetime_frozen_branch_follows_bones },
    { "Lifetime",  "repeated_switching_continuous",     case_lifetime_repeated_switching_weights },
    { "Lifetime",  "same_frame_offset_refresh",         case_lifetime_same_frame_offset_refresh },
    { "Lifetime",  "shared_asset_isolation",            case_lifetime_shared_asset_isolation },
    { "Lifetime",  "pool_and_display_list_cleanup",     case_lifetime_pool_and_display_list_cleanup },
    { "Lifetime",  "slot_order_grouping",               case_lifetime_slot_order_grouping },
    { "Lifetime",  "transparent_fade_geometry_fresh",   case_lifetime_transparent_fade_geometry_fresh },
    { "Lifetime",  "transition_time_ignores_timescale",  case_lifetime_time_scale_independent },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
