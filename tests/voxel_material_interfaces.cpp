/*
    Regression tests for the scene-wide directed voxel material interface
    extraction in src/ogt_voxel_interfaces.cpp.

    The tests construct ogt_vox_scene values by hand (no .vox file IO), run
    the production entry point and compare its merged output against an
    independently written per-cell reference: the reference rasterizes the
    same instances into a sparse world grid, enumerates every canonical unit
    interface, and the production quads are rasterized back to unit faces so
    the two sets can be compared exactly.
*/
#define OGT_VOX_IMPLEMENTATION
#define OGT_VOXEL_MESHIFY_IMPLEMENTATION
#include "ogt_vox.h"
#include "ogt_voxel_meshify.h"
#include "ogt_voxel_interfaces.h"
#include "task_review/check.h"

#include <array>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// small scene construction helpers
// ---------------------------------------------------------------------------

struct VoxelSpec
{
    int x, y, z;
    uint8_t color;
};

struct TestScene
{
    std::vector<ogt_vox_model> models;
    std::vector<const ogt_vox_model*> model_ptrs;
    std::vector<std::vector<uint8_t>> model_storage;
    std::vector<ogt_vox_layer> layers;
    std::vector<ogt_vox_group> groups;
    std::vector<ogt_vox_instance> instances;
    std::vector<std::vector<ogt_vox_keyframe_model>> model_keys;
    std::vector<std::vector<ogt_vox_keyframe_transform>> xform_keys;
    std::vector<std::vector<ogt_vox_keyframe_transform>> group_keys;
    ogt_vox_palette palette{};
    ogt_vox_matl_array materials{};
    ogt_vox_scene scene{};

    TestScene()
    {
        // a visible default layer and the root group.
        ogt_vox_layer layer{};
        layer.hidden = false;
        layers.push_back(layer);

        ogt_vox_group root{};
        root.transform = ogt_vox_transform_get_identity();
        root.parent_group_index = k_invalid_group_index;
        root.layer_index = 0;
        root.hidden = false;
        groups.push_back(root);
        group_keys.emplace_back();
    }

    uint32_t add_layer(bool hidden)
    {
        ogt_vox_layer layer{};
        layer.hidden = hidden;
        layers.push_back(layer);
        return (uint32_t)layers.size() - 1;
    }

    uint32_t add_group(uint32_t parent_index, bool hidden, uint32_t layer_index = 0,
                       const ogt_vox_transform* transform = nullptr)
    {
        ogt_vox_group group{};
        group.transform = transform ? *transform : ogt_vox_transform_get_identity();
        group.parent_group_index = parent_index;
        group.layer_index = layer_index;
        group.hidden = hidden;
        groups.push_back(group);
        group_keys.emplace_back();
        return (uint32_t)groups.size() - 1;
    }

    void set_group_xform_anim(uint32_t group_index,
                              const std::vector<std::pair<uint32_t, ogt_vox_transform>>& keyframes)
    {
        for (const auto& keyframe : keyframes)
            group_keys[group_index].push_back(
                ogt_vox_keyframe_transform{ keyframe.first, keyframe.second });
    }

    uint32_t add_model(uint32_t size_x, uint32_t size_y, uint32_t size_z,
                       const std::vector<VoxelSpec>& voxels)
    {
        ogt_vox_model model{};
        model.size_x = size_x;
        model.size_y = size_y;
        model.size_z = size_z;
        model_storage.emplace_back((size_t)size_x * size_y * size_z, 0);
        for (const VoxelSpec& v : voxels)
        {
            model_storage.back()[v.x + v.y * size_x + v.z * size_x * size_y] = v.color;
        }
        model.voxel_data = model_storage.back().data();
        models.push_back(model);
        return (uint32_t)models.size() - 1;
    }

    uint32_t add_instance(uint32_t model_index, const ogt_vox_transform& transform,
                          uint32_t layer_index = 0, uint32_t group_index = 0,
                          bool hidden = false)
    {
        ogt_vox_instance instance{};
        instance.transform = transform;
        instance.model_index = model_index;
        instance.layer_index = layer_index;
        instance.group_index = group_index;
        instance.hidden = hidden;
        instances.push_back(instance);
        model_keys.emplace_back();
        xform_keys.emplace_back();
        return (uint32_t)instances.size() - 1;
    }

    void set_model_anim(uint32_t instance_index,
                        const std::vector<std::pair<uint32_t, uint32_t>>& keyframes)
    {
        for (const auto& keyframe : keyframes)
            model_keys[instance_index].push_back(ogt_vox_keyframe_model{ keyframe.first, keyframe.second });
    }

    void set_xform_anim(uint32_t instance_index,
                        const std::vector<std::pair<uint32_t, ogt_vox_transform>>& keyframes)
    {
        for (const auto& keyframe : keyframes)
            xform_keys[instance_index].push_back(ogt_vox_keyframe_transform{ keyframe.first, keyframe.second });
    }

    const ogt_vox_scene* build()
    {
        for (uint32_t i = 0; i < instances.size(); ++i)
        {
            if (!model_keys[i].empty())
            {
                instances[i].model_anim.keyframes = model_keys[i].data();
                instances[i].model_anim.num_keyframes = (uint32_t)model_keys[i].size();
                instances[i].model_anim.loop = false;
            }
            if (!xform_keys[i].empty())
            {
                instances[i].transform_anim.keyframes = xform_keys[i].data();
                instances[i].transform_anim.num_keyframes = (uint32_t)xform_keys[i].size();
                instances[i].transform_anim.loop = false;
            }
        }
        for (uint32_t g = 0; g < groups.size(); ++g)
        {
            if (!group_keys[g].empty())
            {
                groups[g].transform_anim.keyframes = group_keys[g].data();
                groups[g].transform_anim.num_keyframes = (uint32_t)group_keys[g].size();
                groups[g].transform_anim.loop = false;
            }
        }
        scene.num_models = (uint32_t)models.size();
        model_ptrs.clear();
        model_ptrs.reserve(models.size());
        for (ogt_vox_model& model : models)
            model_ptrs.push_back(&model);
        scene.models = model_ptrs.data();
        scene.num_instances = (uint32_t)instances.size();
        scene.instances = instances.data();
        scene.num_layers = (uint32_t)layers.size();
        scene.layers = layers.data();
        scene.num_groups = (uint32_t)groups.size();
        scene.groups = groups.data();
        scene.palette = palette;
        scene.materials = materials;
        return &scene;
    }
};

using Triple = std::tuple<int, int, int>;

// world[k] = sign[k] * local[perm[k]] + translation[k]. ogt_vox matrices are
// row-vector: coefficient m{la}{k} sits at float offset la*4+k.
ogt_vox_transform make_xform(const std::array<int, 3>& perm,
                             const std::array<int, 3>& sign,
                             const std::array<int, 3>& translation)
{
    ogt_vox_transform t = ogt_vox_transform_get_identity();
    float* m = &t.m00;
    for (int k = 0; k < 3; ++k)
    {
        for (int la = 0; la < 3; ++la)
            m[la * 4 + k] = 0.0f;
        m[perm[k] * 4 + k] = (float)sign[k];
    }
    m[3 * 4 + 0] = (float)translation[0];
    m[3 * 4 + 1] = (float)translation[1];
    m[3 * 4 + 2] = (float)translation[2];
    return t;
}

ogt_vox_transform identity_xform(int tx, int ty, int tz)
{
    return make_xform({ 0, 1, 2 }, { 1, 1, 1 }, { tx, ty, tz });
}

// ---------------------------------------------------------------------------
// independent reference implementation
// ---------------------------------------------------------------------------

struct RefIntXform
{
    int perm[3];
    int sign[3];
    int translation[3];
};

RefIntXform ref_decode(const ogt_vox_transform& t)
{
    RefIntXform r{};
    const float* m = &t.m00;
    for (int k = 0; k < 3; ++k)
    {
        for (int la = 0; la < 3; ++la)
        {
            if (m[la * 4 + k] != 0.0f)
            {
                r.perm[k] = la;
                r.sign[k] = m[la * 4 + k] > 0.0f ? 1 : -1;
            }
        }
        r.translation[k] = (int)m[3 * 4 + k];
    }
    return r;
}

bool ref_visible(const ogt_vox_scene* scene, const ogt_vox_instance* instance)
{
    if (instance->hidden)
        return false;
    if (instance->layer_index < scene->num_layers && scene->layers[instance->layer_index].hidden)
        return false;
    uint32_t g = instance->group_index;
    while (g != k_invalid_group_index && g < scene->num_groups)
    {
        const ogt_vox_group* group = &scene->groups[g];
        if (group->hidden)
            return false;
        if (group->layer_index < scene->num_layers && scene->layers[group->layer_index].hidden)
            return false;
        g = group->parent_group_index;
    }
    return true;
}

struct RefScene
{
    // world cell -> winning material (0 means empty)
    std::map<Triple, uint8_t> cells;

    uint8_t material_at(int x, int y, int z) const
    {
        auto it = cells.find(Triple(x, y, z));
        return it == cells.end() ? 0 : it->second;
    }
};

void ref_rasterize(const ogt_vox_scene* scene, uint32_t frame,
                   const std::vector<uint32_t>& order, RefScene& out)
{
    for (uint32_t instance_index : order)
    {
        const ogt_vox_instance* instance = &scene->instances[instance_index];
        if (!ref_visible(scene, instance))
            continue;
        uint32_t model_index = ogt_vox_sample_instance_model(instance, frame);
        const ogt_vox_model* model = scene->models[model_index];
        ogt_vox_transform global =
            ogt_vox_sample_instance_transform_global(instance, frame, scene);
        RefIntXform xform = ref_decode(global);
        const int pivot[3] = { (int)(model->size_x / 2), (int)(model->size_y / 2),
                               (int)(model->size_z / 2) };

        for (uint32_t lz = 0; lz < model->size_z; ++lz)
        for (uint32_t ly = 0; ly < model->size_y; ++ly)
        for (uint32_t lx = 0; lx < model->size_x; ++lx)
        {
            uint8_t color = model->voxel_data[lx + ly * model->size_x +
                                              lz * model->size_x * model->size_y];
            if (color == 0)
                continue;
            const int local[3] = { (int)lx, (int)ly, (int)lz };
            Triple cell;
            for (int axis = 0; axis < 3; ++axis)
            {
                int la = xform.perm[axis];
                int corner = xform.sign[axis] * (local[la] - pivot[la]) + xform.translation[axis];
                int lower = (xform.sign[axis] < 0) ? corner - 1 : corner;
                std::get<0>(cell) = axis == 0 ? lower : std::get<0>(cell);
                std::get<1>(cell) = axis == 1 ? lower : std::get<1>(cell);
                std::get<2>(cell) = axis == 2 ? lower : std::get<2>(cell);
            }
            if (out.cells.find(cell) == out.cells.end())
                out.cells.emplace(cell, color);
        }
    }
}

struct FaceKey
{
    int axis;
    int plane;
    int u;
    int v;
    int material_neg;
    int material_pos;

    bool operator<(const FaceKey& other) const
    {
        return std::tie(axis, plane, u, v, material_neg, material_pos) <
               std::tie(other.axis, other.plane, other.u, other.v,
                        other.material_neg, other.material_pos);
    }
    bool operator==(const FaceKey& other) const
    {
        return axis == other.axis && plane == other.plane && u == other.u && v == other.v &&
               material_neg == other.material_neg && material_pos == other.material_pos;
    }
};

// per-cell canonical interfaces implied by the reference grid.
std::set<FaceKey> reference_faces(const RefScene& grid, const bool transmissive[256])
{
    std::set<FaceKey> faces;
    for (const auto& entry : grid.cells)
    {
        const Triple& cell = entry.first;
        const int coord[3] = { std::get<0>(cell), std::get<1>(cell), std::get<2>(cell) };
        const int u_axis_base[3] = { 1, 2, 0 };
        const int v_axis_base[3] = { 2, 0, 1 };
        for (int axis = 0; axis < 3; ++axis)
        {
            for (int direction = -1; direction <= 1; direction += 2)
            {
                int neighbor[3] = { coord[0], coord[1], coord[2] };
                neighbor[axis] += direction;
                uint8_t neighbor_material =
                    grid.material_at(neighbor[0], neighbor[1], neighbor[2]);

                uint8_t material_neg, material_pos;
                int plane;
                if (direction < 0)
                {
                    material_neg = neighbor_material;
                    material_pos = entry.second;
                    plane = coord[axis];
                }
                else
                {
                    material_neg = entry.second;
                    material_pos = neighbor_material;
                    plane = coord[axis] + 1;
                }

                if (material_neg == material_pos)
                    continue;
                bool neg_trans = (material_neg == 0) || transmissive[material_neg];
                bool pos_trans = (material_pos == 0) || transmissive[material_pos];
                if (!neg_trans && !pos_trans)
                    continue;
                faces.insert(FaceKey{ axis, plane, coord[u_axis_base[axis]],
                                      coord[v_axis_base[axis]],
                                      material_neg, material_pos });
            }
        }
    }
    return faces;
}

// rasterize the merged production quads back into unit faces.
int production_faces(const ogt_voxel_interface_set& set, const bool transmissive[256],
                     std::set<FaceKey>& out)
{
    for (uint32_t i = 0; i < set.face_count; ++i)
    {
        const ogt_voxel_interface_face& face = set.faces[i];
        TASK_CHECK(face.axis >= 0 && face.axis < 3);
        int u_axis = (face.axis + 1) % 3;
        int v_axis = (face.axis + 2) % 3;
        TASK_CHECK(face.size[face.axis] == 0);
        TASK_CHECK(face.size[u_axis] >= 1 && face.size[v_axis] >= 1);
        TASK_CHECK(face.material_neg != face.material_pos);
        bool neg_trans = (face.material_neg == 0) || transmissive[face.material_neg];
        bool pos_trans = (face.material_pos == 0) || transmissive[face.material_pos];
        TASK_CHECK(neg_trans || pos_trans);

        for (int du = 0; du < face.size[u_axis]; ++du)
        for (int dv = 0; dv < face.size[v_axis]; ++dv)
        {
            FaceKey key{};
            key.axis = face.axis;
            key.plane = face.base[face.axis];
            key.u = face.base[u_axis] + du;
            key.v = face.base[v_axis] + dv;
            key.material_neg = face.material_neg;
            key.material_pos = face.material_pos;
            TASK_CHECK(out.insert(key).second); // no overlapping output quads
        }
    }
    return 0;
}

// full reference comparison, including exact unit-face coverage.
int check_against_reference(const ogt_voxel_interface_set& set, const RefScene& grid,
                            const bool transmissive[256])
{
    std::set<FaceKey> expected = reference_faces(grid, transmissive);
    std::set<FaceKey> actual;
    TASK_CHECK(production_faces(set, transmissive, actual) == 0);
    TASK_CHECK(actual == expected);
    // merging can only reduce the face count, never change coverage.
    TASK_CHECK(set.face_count <= expected.size());
    return 0;
}

std::vector<uint32_t> default_order(uint32_t count)
{
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < count; ++i)
        order.push_back(i);
    return order;
}

const ogt_voxel_interface_face* find_face(const ogt_voxel_interface_set& set, int axis,
                                          const std::array<int, 3>& base,
                                          int material_neg, int material_pos)
{
    for (uint32_t i = 0; i < set.face_count; ++i)
    {
        const ogt_voxel_interface_face& face = set.faces[i];
        if (face.axis == axis && face.base[0] == base[0] && face.base[1] == base[1] &&
            face.base[2] == base[2] && face.material_neg == material_neg &&
            face.material_pos == material_pos)
            return &face;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

// one model relocated to a mirrored position on the second frame; checks
// overlap priority, transparent bordering, mirrored integer cells and the
// palette-alpha conflict all in one animated scene.
int normal_overlap_priority_two_frames()
{
    TestScene builder;
    // 3x2x2: odd x size, even y/z sizes -> pivot (1,1,1)
    const uint32_t moving_model = builder.add_model(3, 2, 2, {
        { 0, 0, 0, 1 }, { 1, 0, 0, 2 }, { 2, 0, 0, 3 },
        { 0, 1, 0, 4 }, { 2, 1, 0, 2 },
    });
    const uint32_t block_model = builder.add_model(1, 1, 1, { { 0, 0, 0, 5 } });

    // color 2 is transmissive despite a fully opaque palette alpha; color 4
    // is opaque per the table despite palette alpha 0 and a glass MATL.
    builder.palette.color[0] = ogt_vox_rgba{ 10, 10, 10, 255 };
    builder.palette.color[1] = ogt_vox_rgba{ 255, 0, 0, 255 };
    builder.palette.color[2] = ogt_vox_rgba{ 0, 0, 255, 255 };
    builder.palette.color[3] = ogt_vox_rgba{ 0, 255, 0, 255 };
    builder.palette.color[4] = ogt_vox_rgba{ 255, 0, 255, 0 };
    builder.palette.color[5] = ogt_vox_rgba{ 255, 255, 0, 255 };
    builder.materials.matl[4].type = ogt_matl_type_glass;
    builder.materials.matl[4].content_flags = k_ogt_vox_matl_have_trans;
    builder.materials.matl[4].trans = 1.0f;

    const uint32_t moving = builder.add_instance(moving_model, identity_xform(10, 0, 0));
    // frame 0: identity at t=10; frame 1: mirrored around x, still t=12.
    builder.set_xform_anim(moving, {
        { 0, identity_xform(10, 0, 0) },
        { 1, make_xform({ 0, 1, 2 }, { -1, 1, 1 }, { 12, 0, 0 }) },
    });
    // the block shares cell (11,-1,-1) with the moving model on both frames:
    // frame 0 it is the moving model's v3 cell, frame 1 its v2 cell.
    const uint32_t block = builder.add_instance(block_model, identity_xform(11, -1, -1));
    const ogt_vox_scene* scene = builder.build();

    bool transmissive[256] = {};
    transmissive[2] = true;

    // ---- frame 0: identity placement, cells x = 9..11 ---------------------
    {
        std::vector<uint32_t> order = default_order(scene->num_instances);
        RefScene reference;
        ref_rasterize(scene, 0, order, reference);

        // even y/z sizes pivot at 1, so ly/lz 0 land on world -1.
        TASK_CHECK(reference.material_at(9, -1, -1) == 1);
        TASK_CHECK(reference.material_at(10, -1, -1) == 2);
        TASK_CHECK(reference.material_at(11, -1, -1) == 3); // moving beats block
        TASK_CHECK(reference.material_at(9, 0, -1) == 4);
        TASK_CHECK(reference.material_at(11, 0, -1) == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);

        // transmissive color 2 keeps both of its internal borders.
        TASK_CHECK(find_face(set, 0, { 10, -1, -1 }, 1, 2) != nullptr);
        TASK_CHECK(find_face(set, 0, { 11, -1, -1 }, 2, 3) != nullptr);
        // opaque color 1 vs opaque color 4 (alpha 0 + glass MATL!) has no
        // interface along y.
        std::set<FaceKey> faces;
        TASK_CHECK(production_faces(set, transmissive, faces) == 0);
        for (const FaceKey& key : faces)
            TASK_CHECK(!(key.axis == 1 && key.plane == 0 && key.material_neg == 1 &&
                         key.material_pos == 4));
        ogt_voxel_interfaces_destroy(&set);
    }

    // ---- frame 1: mirrored placement, cells x = 10..12 reversed -----------
    {
        std::vector<uint32_t> order = default_order(scene->num_instances);
        RefScene reference;
        ref_rasterize(scene, 1, order, reference);

        // lx0 -> 12, lx1 -> 11, lx2 -> 10 after the flip and lower-corner fix.
        TASK_CHECK(reference.material_at(12, -1, -1) == 1);
        TASK_CHECK(reference.material_at(11, -1, -1) == 2);
        TASK_CHECK(reference.material_at(10, -1, -1) == 3);
        TASK_CHECK(reference.material_at(12, 0, -1) == 4);
        TASK_CHECK(reference.material_at(10, 0, -1) == 2);

        // default priority: moving instance wins the shared cell.
        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 1, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);

        // reversed priority: the static block takes the shared cell (11,-1,-1).
        std::vector<uint32_t> reversed = { block, moving };
        RefScene blocked_reference;
        ref_rasterize(scene, 1, reversed, blocked_reference);
        TASK_CHECK(blocked_reference.material_at(11, -1, -1) == 5);
        TASK_CHECK(blocked_reference.material_at(10, -1, -1) == 3);

        ogt_voxel_interface_set blocked_set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 1, transmissive,
                                                    reversed.data(), (uint32_t)reversed.size(),
                                                    &blocked_set));
        TASK_CHECK(check_against_reference(blocked_set, blocked_reference, transmissive) == 0);
        // opaque 3 vs opaque 5 must not produce an interface now that the
        // transmissive voxel lost the overlap.
        std::set<FaceKey> blocked_faces;
        TASK_CHECK(production_faces(blocked_set, transmissive, blocked_faces) == 0);
        for (const FaceKey& key : blocked_faces)
            TASK_CHECK(!(key.axis == 0 && key.plane == 11 &&
                         ((key.material_neg == 3 && key.material_pos == 5) ||
                          (key.material_neg == 5 && key.material_pos == 3))));
        ogt_voxel_interfaces_destroy(&blocked_set);
    }
    return 0;
}

// coplanar faces merge into rectangles, but material turns and junctions stay.
int normal_greedy_merge_and_junctions()
{
    TestScene builder;
    const uint32_t wall_model = builder.add_model(3, 3, 1, {
        { 0, 0, 0, 1 }, { 1, 0, 0, 1 }, { 2, 0, 0, 1 },
        { 0, 1, 0, 1 }, { 1, 1, 0, 1 }, { 2, 1, 0, 1 },
        { 0, 2, 0, 1 }, { 1, 2, 0, 1 }, { 2, 2, 0, 1 },
    });
    builder.add_instance(wall_model, identity_xform(1, 1, 0)); // pivot (1,1,0)
    const ogt_vox_scene* scene = builder.build();
    bool transmissive[256] = {};

    ogt_voxel_interface_set set{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));

    RefScene reference;
    ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
    TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);

    // a solid 3x3x1 block has exactly six rectangular interfaces.
    TASK_CHECK(set.face_count == 6);
    const ogt_voxel_interface_face* top =
        find_face(set, 2, { 0, 0, 1 }, 1, 0);
    TASK_CHECK(top != nullptr && top->size[0] == 3 && top->size[1] == 3 && top->size[2] == 0);
    const ogt_voxel_interface_face* xmin =
        find_face(set, 0, { 0, 0, 0 }, 0, 1);
    TASK_CHECK(xmin != nullptr && xmin->size[1] == 3 && xmin->size[2] == 1);
    ogt_voxel_interfaces_destroy(&set);

    // junction: the center column switches to a transmissive material; the
    // rectangles must split while the per-cell coverage stays exact.
    TestScene junction_builder;
    std::vector<VoxelSpec> voxels;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            voxels.push_back(VoxelSpec{ x, y, 0, (x == 1 && y == 1) ? (uint8_t)2 : (uint8_t)1 });
    const uint32_t junction_model = junction_builder.add_model(3, 3, 1, voxels);
    junction_builder.add_instance(junction_model, identity_xform(1, 1, 0));
    const ogt_vox_scene* junction_scene = junction_builder.build();
    bool junction_transmissive[256] = {};
    junction_transmissive[2] = true;

    ogt_voxel_interface_set junction_set{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(junction_scene, 0, junction_transmissive,
                                                nullptr, 0, &junction_set));
    RefScene junction_reference;
    ref_rasterize(junction_scene, 0, default_order(junction_scene->num_instances),
                  junction_reference);
    TASK_CHECK(check_against_reference(junction_set, junction_reference,
                                       junction_transmissive) == 0);
    TASK_CHECK(junction_set.face_count > 6); // the junction prevented merges
    ogt_voxel_interfaces_destroy(&junction_set);
    return 0;
}

// model animation swaps which model an instance places on each frame.
int normal_model_animation_swap()
{
    TestScene builder;
    const uint32_t model_a = builder.add_model(1, 1, 1, { { 0, 0, 0, 1 } });
    const uint32_t model_b = builder.add_model(1, 1, 1, { { 0, 0, 0, 2 } });
    const uint32_t instance = builder.add_instance(model_a, identity_xform(7, 0, 0));
    builder.set_model_anim(instance, { { 0, model_a }, { 2, model_b } });
    const ogt_vox_scene* scene = builder.build();
    bool transmissive[256] = {};
    transmissive[2] = true;

    ogt_voxel_interface_set set0{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set0));
    RefScene ref0;
    ref_rasterize(scene, 0, default_order(scene->num_instances), ref0);
    TASK_CHECK(ref0.material_at(7, 0, 0) == 1);
    TASK_CHECK(check_against_reference(set0, ref0, transmissive) == 0);
    ogt_voxel_interfaces_destroy(&set0);

    ogt_voxel_interface_set set2{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 2, transmissive, nullptr, 0, &set2));
    RefScene ref2;
    ref_rasterize(scene, 2, default_order(scene->num_instances), ref2);
    TASK_CHECK(ref2.material_at(7, 0, 0) == 2);
    TASK_CHECK(check_against_reference(set2, ref2, transmissive) == 0);
    ogt_voxel_interfaces_destroy(&set2);
    return 0;
}

// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

// flipped axes must recompute the integer lower corner from the world bounds.
int boundary_flip_integer_corners()
{
    bool transmissive[256] = {};

    // even x size (2 -> pivot 1), flip x, translation 5:
    //   lx0 maps to upper corner 6 -> lower 5
    //   lx1 maps to upper corner 5 -> lower 4
    {
        TestScene builder;
        const uint32_t model = builder.add_model(2, 1, 1, {
            { 0, 0, 0, 1 }, { 1, 0, 0, 2 },
        });
        builder.add_instance(model, make_xform({ 0, 1, 2 }, { -1, 1, 1 }, { 5, 0, 0 }));
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(5, 0, 0) == 1);
        TASK_CHECK(reference.material_at(4, 0, 0) == 2);
        TASK_CHECK(reference.cells.size() == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }

    // odd x size (3 -> pivot 1), flip x, translation 0: cells go negative.
    //   lx0 -> 0, lx1 -> -1, lx2 -> -2
    {
        TestScene builder;
        const uint32_t model = builder.add_model(3, 1, 1, {
            { 0, 0, 0, 1 }, { 1, 0, 0, 2 }, { 2, 0, 0, 3 },
        });
        builder.add_instance(model, make_xform({ 0, 1, 2 }, { -1, 1, 1 }, { 0, 0, 0 }));
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(0, 0, 0) == 1);
        TASK_CHECK(reference.material_at(-1, 0, 0) == 2);
        TASK_CHECK(reference.material_at(-2, 0, 0) == 3);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }
    return 0;
}

// odd/even pivots on every axis plus axis permutation and signed permutation.
int boundary_odd_even_pivot_and_permutation()
{
    bool transmissive[256] = {};

    // 3x2x4 -> pivots (1,1,2); identity placement at the origin.
    {
        TestScene builder;
        const uint32_t model = builder.add_model(3, 2, 4, {
            { 0, 0, 0, 1 }, { 1, 1, 3, 2 },
        });
        builder.add_instance(model, identity_xform(0, 0, 0));
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(-1, -1, -2) == 1);
        TASK_CHECK(reference.material_at(0, 0, 1) == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }

    // 2x3x4 -> pivots (1,1,2); world x <- local z, y <- local x, z <- local y.
    {
        TestScene builder;
        const uint32_t model = builder.add_model(2, 3, 4, {
            { 0, 0, 0, 1 }, { 1, 2, 3, 2 },
        });
        builder.add_instance(model, make_xform({ 2, 0, 1 }, { 1, 1, 1 }, { 0, 0, 0 }));
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(-2, -1, -1) == 1);
        TASK_CHECK(reference.material_at(1, 0, 1) == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }

    // signed permutation: world x = -(local z - 2).
    {
        TestScene builder;
        const uint32_t model = builder.add_model(1, 1, 4, { { 0, 0, 3, 3 } });
        builder.add_instance(model, make_xform({ 2, 0, 1 }, { -1, 1, 1 }, { 0, 0, 0 }));
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        // lz3: pivot rel = 3-2 = 1 -> upper -1 -> lower -2.
        TASK_CHECK(reference.material_at(-2, 0, 0) == 3);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }
    return 0;
}

// empty models and fully hidden scenes produce an empty set, not a failure.
int boundary_hidden_and_empty()
{
    bool transmissive[256] = {};

    // an all-empty model contributes nothing.
    {
        TestScene builder;
        const uint32_t empty_model = builder.add_model(2, 2, 2, {});
        builder.add_instance(empty_model, identity_xform(0, 0, 0));
        const ogt_vox_scene* scene = builder.build();

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(set.face_count == 0 && set.faces == nullptr);
        ogt_voxel_interfaces_destroy(&set);
    }

    // every hiding mechanism removes all instances from the world grid.
    for (int mode = 0; mode < 3; ++mode)
    {
        TestScene builder;
        const uint32_t model = builder.add_model(1, 1, 1, { { 0, 0, 0, 1 } });
        if (mode == 0)
        {
            builder.add_instance(model, identity_xform(0, 0, 0), 0, 0, true); // instance hidden
        }
        else if (mode == 1)
        {
            uint32_t hidden_layer = builder.add_layer(true);
            builder.add_instance(model, identity_xform(0, 0, 0), hidden_layer, 0, false);
        }
        else
        {
            uint32_t hidden_group = builder.add_group(0, true);
            builder.add_instance(model, identity_xform(0, 0, 0), 0, hidden_group, false);
        }
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.cells.empty());

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(set.face_count == 0);
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }
    return 0;
}

// visible ancestor groups contribute their (possibly animated) transforms to
// the instance world transform, including a flip inside a nested hierarchy.
int boundary_nested_group_transforms()
{
    bool transmissive[256] = {};

    TestScene builder;
    // 2x1x1 -> pivot x = 1. lx0 color 1, lx1 color 2.
    const uint32_t model = builder.add_model(2, 1, 1, {
        { 0, 0, 0, 1 }, { 1, 0, 0, 2 },
    });

    // root is groups[0]; G2 nests under root, G1 nests under G2.
    const uint32_t g2 = builder.add_group(0, false, 0);          // parent translation y += 6
    ogt_vox_transform g2_xform = identity_xform(0, 6, 0);
    builder.groups[g2].transform = g2_xform;

    const ogt_vox_transform g1_flip =
        make_xform({ 0, 1, 2 }, { -1, 1, 1 }, { 4, 0, 0 });      // flip x, tx = 4
    const ogt_vox_transform g1_plain = identity_xform(4, 0, 0);  // no flip, tx = 4
    const uint32_t g1 = builder.add_group(g2, false, 0, &g1_flip);
    builder.set_group_xform_anim(g1, { { 0, g1_flip }, { 1, g1_plain } });

    // the instance itself contributes no transform; everything comes from
    // the two ancestor groups.
    builder.add_instance(model, ogt_vox_transform_get_identity(), 0, g1);
    const ogt_vox_scene* scene = builder.build();

    TASK_CHECK(scene->groups[g1].parent_group_index == g2);
    TASK_CHECK(scene->groups[g2].parent_group_index == 0);

    // frame 0: group flip reverses the two cells and fixes the lower corner.
    {
        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(4, 6, 0) == 1); // lx0 -> upper 5 -> lower 4
        TASK_CHECK(reference.material_at(3, 6, 0) == 2); // lx1 -> upper 4 -> lower 3
        TASK_CHECK(reference.cells.size() == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }

    // frame 1: the group keyframe removes the flip, swapping the colors back.
    {
        RefScene reference;
        ref_rasterize(scene, 1, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.material_at(3, 6, 0) == 1); // rel -1 + 4 = 3
        TASK_CHECK(reference.material_at(4, 6, 0) == 2); // rel  0 + 4 = 4
        TASK_CHECK(reference.cells.size() == 2);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 1, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        ogt_voxel_interfaces_destroy(&set);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// the caller table is the sole authority for transmissivity.
int compat_transmission_table_authority()
{
    TestScene builder;
    // 6 opaque per table but palette alpha 0 + glass MATL with trans 1.
    // 7 transmissive per table but palette alpha 255.
    // 8 opaque per table with palette alpha 0.
    const uint32_t model = builder.add_model(3, 1, 1, {
        { 0, 0, 0, 6 }, { 1, 0, 0, 7 }, { 2, 0, 0, 8 },
    });
    builder.add_instance(model, identity_xform(1, 0, 0)); // pivot x = 1 -> cells 0,1,2
    builder.palette.color[6] = ogt_vox_rgba{ 1, 2, 3, 0 };
    builder.palette.color[7] = ogt_vox_rgba{ 4, 5, 6, 255 };
    builder.palette.color[8] = ogt_vox_rgba{ 7, 8, 9, 0 };
    builder.materials.matl[6].type = ogt_matl_type_glass;
    builder.materials.matl[6].content_flags = k_ogt_vox_matl_have_trans;
    builder.materials.matl[6].trans = 1.0f;
    const ogt_vox_scene* scene = builder.build();

    bool transmissive[256] = {};
    transmissive[0] = false; // index 0 is fixed air regardless of this entry
    transmissive[7] = true;

    ogt_voxel_interface_set set{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));

    RefScene reference;
    ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
    TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);

    std::set<FaceKey> faces;
    TASK_CHECK(production_faces(set, transmissive, faces) == 0);

    // 6 (opaque) | 7 (transmissive) interface is retained and correctly oriented.
    bool found_trans_border = false;
    for (const FaceKey& key : faces)
    {
        if (key.axis == 0 && key.plane == 1 && key.material_neg == 6 &&
            key.material_pos == 7)
            found_trans_border = true;
    }
    TASK_CHECK(found_trans_border);

    // 7 | 8 is retained as well because 7 is transmissive.
    bool found_other_border = false;
    for (const FaceKey& key : faces)
    {
        if (key.axis == 0 && key.plane == 2 && key.material_neg == 7 &&
            key.material_pos == 8)
            found_other_border = true;
    }
    TASK_CHECK(found_other_border);

    // air borders survive even though transmissive[0] was set false.
    TASK_CHECK(find_face(set, 0, { 0, 0, 0 }, 0, 6) != nullptr);
    TASK_CHECK(find_face(set, 0, { 3, 0, 0 }, 8, 0) != nullptr);

    // with 7 treated as opaque, every internal border disappears and only
    // the two air borders along x remain (plus the y/z air borders).
    bool opaque_table[256] = {};
    ogt_voxel_interface_set opaque_set{};
    TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, opaque_table, nullptr, 0, &opaque_set));
    std::set<FaceKey> opaque_faces;
    TASK_CHECK(production_faces(opaque_set, opaque_table, opaque_faces) == 0);
    for (const FaceKey& key : opaque_faces)
    {
        TASK_CHECK(key.material_neg == 0 || key.material_pos == 0);
    }
    ogt_voxel_interfaces_destroy(&opaque_set);
    ogt_voxel_interfaces_destroy(&set);
    return 0;
}

// hidden instances, ancestor groups and their layers never occlude others.
int compat_hidden_group_layer()
{
    bool transmissive[256] = {};

    for (int mode = 0; mode < 3; ++mode)
    {
        TestScene builder;
        const uint32_t visible_model = builder.add_model(1, 1, 1, { { 0, 0, 0, 1 } });
        const uint32_t hidden_model = builder.add_model(1, 1, 1, { { 0, 0, 0, 2 } });

        // both instances claim the same world cell; the hidden one must lose.
        builder.add_instance(visible_model, identity_xform(4, 0, 0));
        if (mode == 0)
        {
            uint32_t hidden_group = builder.add_group(0, true);
            builder.add_instance(hidden_model, identity_xform(4, 0, 0), 0, hidden_group);
        }
        else if (mode == 1)
        {
            uint32_t hidden_layer = builder.add_layer(true);
            uint32_t group = builder.add_group(0, false, hidden_layer);
            builder.add_instance(hidden_model, identity_xform(4, 0, 0), hidden_layer, group);
        }
        else
        {
            builder.add_instance(hidden_model, identity_xform(4, 0, 0), 0, 0, true);
        }
        const ogt_vox_scene* scene = builder.build();

        RefScene reference;
        ref_rasterize(scene, 0, default_order(scene->num_instances), reference);
        TASK_CHECK(reference.cells.size() == 1);
        TASK_CHECK(reference.material_at(4, 0, 0) == 1);

        ogt_voxel_interface_set set{};
        TASK_CHECK(ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
        TASK_CHECK(check_against_reference(set, reference, transmissive) == 0);
        // the visible voxel keeps all six air-facing unit interfaces.
        std::set<FaceKey> faces;
        TASK_CHECK(production_faces(set, transmissive, faces) == 0);
        TASK_CHECK(faces.size() == 6);
        ogt_voxel_interfaces_destroy(&set);
    }
    return 0;
}

// the per-model mesh API keeps working and unsupported transforms are rejected.
int compat_legacy_mesh_api_and_bad_transform()
{
    // legacy greedy and simple meshers from ogt_voxel_meshify.h still build.
    ogt_voxel_meshify_context ctx{};
    ogt_mesh_rgba palette[256] = {};
    palette[1] = ogt_mesh_rgba{ 255, 0, 0, 255 };
    const uint8_t voxels[] = { 1, 1 };
    ogt_mesh* greedy = ogt_mesh_from_paletted_voxels_greedy(&ctx, voxels, 2, 1, 1, palette);
    TASK_CHECK(greedy && greedy->index_count == 36 && greedy->vertex_count == 24);
    // the simple mesher stays per-voxel: the shared internal face is culled,
    // leaving 10 unit faces (40 vertices / 60 indices).
    ogt_mesh* simple = ogt_mesh_from_paletted_voxels_simple(&ctx, voxels, 2, 1, 1, palette);
    TASK_CHECK(simple && simple->index_count == 60 && simple->vertex_count == 40);
    ogt_mesh_destroy(&ctx, greedy);
    ogt_mesh_destroy(&ctx, simple);

    // a fractional translation falls outside the integer transform support.
    TestScene builder;
    const uint32_t model = builder.add_model(1, 1, 1, { { 0, 0, 0, 1 } });
    const uint32_t instance = builder.add_instance(model, identity_xform(0, 0, 0));
    ogt_vox_transform fractional = identity_xform(0, 0, 0);
    fractional.m30 = 0.5f;
    builder.set_xform_anim(instance, { { 0, fractional } });
    const ogt_vox_scene* scene = builder.build();
    bool transmissive[256] = {};

    ogt_voxel_interface_set set{};
    TASK_CHECK(!ogt_voxel_interfaces_build_scene(scene, 0, transmissive, nullptr, 0, &set));
    TASK_CHECK(set.face_count == 0 && set.faces == nullptr);

    // null arguments are rejected rather than crashing.
    TASK_CHECK(!ogt_voxel_interfaces_build_scene(nullptr, 0, transmissive, nullptr, 0, &set));
    return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] = {
    { "normal", "overlap_priority_two_frames", normal_overlap_priority_two_frames },
    { "normal", "greedy_merge_and_junctions", normal_greedy_merge_and_junctions },
    { "normal", "model_animation_swap", normal_model_animation_swap },
    { "boundary", "flip_integer_corners", boundary_flip_integer_corners },
    { "boundary", "odd_even_pivot_and_permutation", boundary_odd_even_pivot_and_permutation },
    { "boundary", "hidden_and_empty", boundary_hidden_and_empty },
    { "boundary", "nested_group_transforms", boundary_nested_group_transforms },
    { "compatibility", "transmission_table_authority", compat_transmission_table_authority },
    { "compatibility", "hidden_group_layer", compat_hidden_group_layer },
    { "compatibility", "legacy_mesh_api_and_bad_transform", compat_legacy_mesh_api_and_bad_transform },
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
