/*
    Regression tests for scene-level voxel material interface extraction.

    The cases below drive ogt_scene_extract_interfaces from hand-built
    ogt_vox_scene fixtures and compare the merged output against an
    independently written per-cell face reference (8-corner/floor rasterization
    plus a naive adjacent-cell face enumeration). No main() is defined here:
    task_review/driver.c provides the runner and discovers task_cases.
*/
#define OGT_VOX_IMPLEMENTATION
#define OGT_VOXEL_MESHIFY_IMPLEMENTATION
#include "ogt_vox.h"
#include "ogt_voxel_meshify.h"
#include "ogt_voxel_interfaces.h"
#include "task_review/check.h"

// task_review/driver.c supplies main()/task_check() and is appended to the
// compile command by task_review/bin/c++; this file only defines task_cases.

#include <cmath>
#include <cstdint>
#include <climits>
#include <map>
#include <tuple>
#include <vector>

namespace
{
    using CellMap = std::map<std::tuple<int32_t, int32_t, int32_t>, uint8_t>;
    using FaceKey = std::tuple<uint8_t, int32_t, int32_t, int32_t>; // axis, plane, u, v
    using FaceMap = std::map<FaceKey, std::pair<uint8_t, uint8_t>>;

    constexpr uint8_t MAT_OPAQUE = 1;
    constexpr uint8_t MAT_GLASS_LIKE = 2; // transmissive per table, palette alpha 255
    constexpr uint8_t MAT_FAKE_ALPHA = 3;  // opaque per table, palette alpha 0 + MATL glass

    struct VoxModel
    {
        std::vector<uint8_t> data;
        ogt_vox_model model = {};
    };

    struct SceneFixture
    {
        ogt_vox_scene scene = {};
        std::vector<VoxModel> models;
        std::vector<const ogt_vox_model*> model_ptrs;
        std::vector<ogt_vox_instance> instances;
        std::vector<ogt_vox_group> groups;
        std::vector<ogt_vox_layer> layers;
        std::vector<std::vector<ogt_vox_keyframe_transform>> xf_keys;
        std::vector<std::vector<ogt_vox_keyframe_transform>> grp_keys;
        std::vector<std::vector<ogt_vox_keyframe_model>> mdl_keys;
        ogt_vox_palette palette = {};
        ogt_vox_matl_array matl = {};

        void add_model(uint32_t sx, uint32_t sy, uint32_t sz, std::vector<uint8_t> vox)
        {
            VoxModel vm;
            vm.data = std::move(vox);
            vm.model.size_x = sx;
            vm.model.size_y = sy;
            vm.model.size_z = sz;
            vm.model.voxel_hash = 0;
            models.push_back(std::move(vm));
        }

        void finish()
        {
            model_ptrs.clear();
            for (VoxModel& m : models)
            {
                m.model.voxel_data = m.data.data();
                model_ptrs.push_back(&m.model);
            }

            scene.num_models = (uint32_t)model_ptrs.size();
            scene.models = model_ptrs.data();

            scene.num_instances = (uint32_t)instances.size();
            scene.instances = instances.data();
            scene.num_groups = (uint32_t)groups.size();
            scene.groups = groups.data();
            scene.num_layers = (uint32_t)layers.size();
            scene.layers = layers.data();
            scene.palette = palette;
            scene.materials = matl;
        }
    };

    static ogt_vox_transform make_transform(const float L[3][3], int32_t tx, int32_t ty, int32_t tz)
    {
        ogt_vox_transform t = ogt_vox_transform_get_identity();
        t.m00 = L[0][0]; t.m01 = L[0][1]; t.m02 = L[0][2];
        t.m10 = L[1][0]; t.m11 = L[1][1]; t.m12 = L[1][2];
        t.m20 = L[2][0]; t.m21 = L[2][1]; t.m22 = L[2][2];
        t.m30 = (float)tx; t.m31 = (float)ty; t.m32 = (float)tz;
        return t;
    }

    static ogt_vox_transform tr_translate(int32_t x, int32_t y, int32_t z)
    {
        const float L[3][3] = { {1,0,0},{0,1,0},{0,0,1} };
        return make_transform(L, x, y, z);
    }

    static ogt_vox_transform tr_flip_x(int32_t tx, int32_t ty, int32_t tz)
    {
        const float L[3][3] = { {-1,0,0},{0,1,0},{0,0,1} };
        return make_transform(L, tx, ty, tz);
    }

    static ogt_vox_transform tr_swap_xy(int32_t tx, int32_t ty, int32_t tz)
    {
        const float L[3][3] = { {0,1,0},{1,0,0},{0,0,1} };
        return make_transform(L, tx, ty, tz);
    }

    static void apply_transform(const ogt_vox_transform& t,
                                float x, float y, float z,
                                float* ox, float* oy, float* oz)
    {
        *ox = t.m00 * x + t.m01 * y + t.m02 * z + t.m30;
        *oy = t.m10 * x + t.m11 * y + t.m12 * z + t.m31;
        *oz = t.m20 * x + t.m21 * y + t.m22 * z + t.m32;
    }

    // Independent reference rasterizer: transform all 8 corners of the
    // pivot-relative unit cube and take the floor of the world bounds. This
    // deliberately does not share the production anchor/corner code path.
    static void reference_rasterize(const ogt_vox_model* model,
                                    const ogt_vox_transform& tr,
                                    CellMap& field)
    {
        const int32_t pivot[3] = {
            (int32_t)model->size_x / 2,
            (int32_t)model->size_y / 2,
            (int32_t)model->size_z / 2
        };
        for (uint32_t lz = 0; lz < model->size_z; ++lz)
        for (uint32_t ly = 0; ly < model->size_y; ++ly)
        for (uint32_t lx = 0; lx < model->size_x; ++lx)
        {
            uint32_t idx = lx + ly * model->size_x + lz * model->size_x * model->size_y;
            uint8_t material = model->voxel_data[idx];
            if (material == 0)
                continue;
            float lo[3] = { (float)((int32_t)lx - pivot[0]),
                            (float)((int32_t)ly - pivot[1]),
                            float((int32_t)lz - pivot[2]) };
            float wmin[3] = { 1e30f, 1e30f, 1e30f }, wmax[3] = { -1e30f, -1e30f, -1e30f };
            for (int cx = 0; cx < 2; ++cx)
            for (int cy = 0; cy < 2; ++cy)
            for (int cz = 0; cz < 2; ++cz)
            {
                float wx, wy, wz;
                apply_transform(tr, lo[0] + cx, lo[1] + cy, lo[2] + cz, &wx, &wy, &wz);
                float w[3] = { wx, wy, wz };
                for (int a = 0; a < 3; ++a)
                {
                    if (w[a] < wmin[a]) wmin[a] = w[a];
                    if (w[a] > wmax[a]) wmax[a] = w[a];
                }
            }
            int32_t corner[3];
            for (int a = 0; a < 3; ++a)
            {
                corner[a] = (int32_t)std::floor(wmin[a] + 1e-5f);
                // cardinal integer transforms must map a unit cube onto one cell
                if (std::fabs(wmax[a] - wmin[a] - 1.0f) > 1e-4f)
                    corner[a] = INT32_MIN; // would mark a malformed fixture
            }
            field.emplace(std::make_tuple(corner[0], corner[1], corner[2]), material);
        }
    }

    static bool ref_interface_kept(const bool* transmissive, uint8_t mn, uint8_t mp)
    {
        if (mn == mp)
            return false;
        if (mn != 0 && mp != 0 && !transmissive[mn] && !transmissive[mp])
            return false;
        return true;
    }

    static FaceMap reference_faces(const CellMap& field, const bool* transmissive)
    {
        int32_t lo[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
        int32_t hi[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
        for (const auto& kv : field)
        {
            const int32_t cs[3] = {
                std::get<0>(kv.first), std::get<1>(kv.first), std::get<2>(kv.first)
            };
            for (int a = 0; a < 3; ++a)
            {
                int32_t c = cs[a];
                if (c < lo[a]) lo[a] = c;
                if (c > hi[a]) hi[a] = c;
            }
        }
        auto mat_at = [&](int32_t x, int32_t y, int32_t z) -> uint8_t
        {
            auto it = field.find(std::make_tuple(x, y, z));
            return it == field.end() ? 0u : it->second;
        };

        FaceMap faces;
        for (int axis = 0; axis < 3; ++axis)
        {
            int u_axis = (axis + 1) % 3;
            int v_axis = (axis + 2) % 3;
            for (int32_t plane = lo[axis]; plane <= hi[axis] + 1; ++plane)
            for (int32_t u = lo[u_axis] - 1; u <= hi[u_axis] + 1; ++u)
            for (int32_t v = lo[v_axis] - 1; v <= hi[v_axis] + 1; ++v)
            {
                int32_t neg[3] = { 0, 0, 0 }, pos[3] = { 0, 0, 0 };
                neg[u_axis] = u; neg[v_axis] = v; neg[axis] = plane - 1;
                pos[u_axis] = u; pos[v_axis] = v; pos[axis] = plane;
                uint8_t mn = mat_at(neg[0], neg[1], neg[2]);
                uint8_t mp = mat_at(pos[0], pos[1], pos[2]);
                if (ref_interface_kept(transmissive, mn, mp))
                    faces[FaceKey{(uint8_t)axis, plane, u, v}] = std::make_pair(mn, mp);
            }
        }
        return faces;
    }

    static FaceMap production_faces(const std::vector<ogt_interface_quad>& quads)
    {
        FaceMap faces;
        for (const ogt_interface_quad& q : quads)
        {
            // size[] follows ascending in-plane axis order, not u/v loop order
            int inplane[2];
            int n = 0;
            for (int a = 0; a < 3; ++a)
                if (a != q.axis)
                    inplane[n++] = a;
            int u_axis = (q.axis + 1) % 3;
            int v_axis = (q.axis + 2) % 3;
            for (int32_t du = 0; du < q.size[0]; ++du)
            for (int32_t dv = 0; dv < q.size[1]; ++dv)
            {
                int32_t coord[3] = { 0, 0, 0 };
                coord[q.axis] = q.plane;
                coord[inplane[0]] = q.origin[inplane[0]] + du;
                coord[inplane[1]] = q.origin[inplane[1]] + dv;
                FaceKey key{ q.axis, q.plane, coord[u_axis], coord[v_axis] };
                // duplicate coverage would mean two quads own the same per-cell face
                if (!faces.emplace(key, std::make_pair(q.material_neg, q.material_pos)).second)
                    faces[key] = std::make_pair((uint8_t)255, (uint8_t)255);
            }
        }
        return faces;
    }

    static std::vector<ogt_interface_quad>
    extract(const ogt_vox_scene* scene, uint32_t frame,
            const bool* transmissive,
            const uint32_t* order = nullptr, uint32_t order_count = 0)
    {
        ogt_scene_interface_params params = {};
        params.scene = scene;
        params.frame_index = frame;
        params.transmissive = transmissive;
        params.transmissive_count = 256;
        params.instance_order = order;
        params.instance_order_count = order_count;
        ogt_interface_quad* quads = nullptr;
        uint32_t count = ogt_scene_extract_interfaces(&params, &quads);
        std::vector<ogt_interface_quad> result(quads, quads + count);
        ogt_destroy_interfaces(quads);
        return result;
    }

    static void default_transmission_table(bool* table)
    {
        for (int i = 0; i < 256; ++i) table[i] = false;
        table[MAT_GLASS_LIKE] = true; // only color 2 transmits; 0 stays fixed air
    }

    static void install_palette_and_matl(SceneFixture& fx)
    {
        fx.palette.color[MAT_OPAQUE] = ogt_vox_rgba{ 255, 0, 0, 255 };
        // deliberately contradictory: alpha says solid, transmission table says glass
        fx.palette.color[MAT_GLASS_LIKE] = ogt_vox_rgba{ 0, 255, 0, 255 };
        // deliberately contradictory: alpha says empty/transparent, table says opaque
        fx.palette.color[MAT_FAKE_ALPHA] = ogt_vox_rgba{ 0, 0, 255, 0 };
        fx.matl.matl[MAT_GLASS_LIKE].type = ogt_matl_type_diffuse;
        fx.matl.matl[MAT_GLASS_LIKE].content_flags = 0;
        fx.matl.matl[MAT_FAKE_ALPHA].type = ogt_matl_type_glass;
        fx.matl.matl[MAT_FAKE_ALPHA].content_flags = k_ogt_vox_matl_have_trans;
        fx.matl.matl[MAT_FAKE_ALPHA].trans = 1.0f;
    }

    // Main fixture:
    //  model 0 is 3x2x1 (odd/even/odd pivot 1,1,0):
    //    y=0: 1 2 1 ; y=1: 3 1 2
    //  model 1 is 2x2x2 (even pivot 1,1,1), all material 1.
    // Groups:
    //   G0 root; G1 a hidden parent group; G2 a visible group whose own
    //   transform is animated (identity at frame 0, +10 y at frame 1).
    // Instances:
    //   I0 uses ONE model (model 0) and only changes position between frames.
    //   I1 model 0 with x flip at (7,5,0): overlaps I0 in 4 cells.
    //   I2 under the hidden parent group.
    //   I3 individually hidden.
    //   I4 on a hidden layer.
    //   I5 model 0 with an x/y axis permutation at (20,20,0).
    //   I6 model 0, identity local transform, carried by the animated group G2.
    //   I7 swaps model 0 -> model 1 through model animation at (30,0,0).
    static SceneFixture build_main_scene()
    {
        SceneFixture fx;
        fx.add_model(3, 2, 1, { 1, 2, 1,
                                3, 1, 2 });
        fx.add_model(2, 2, 2, { 1, 1,
                                1, 1,
                                1, 1,
                                1, 1 });
        install_palette_and_matl(fx);

        fx.layers.push_back(ogt_vox_layer{ "shown", ogt_vox_rgba{ 255,255,255,255 }, false });
        fx.layers.push_back(ogt_vox_layer{ "hidden", ogt_vox_rgba{ 255,255,255,255 }, true });

        ogt_vox_group root = {};
        root.name = "root";
        root.transform = ogt_vox_transform_get_identity();
        root.parent_group_index = k_invalid_group_index;
        root.layer_index = 0;
        ogt_vox_group hidden_group = {};
        hidden_group.name = "hidden_group";
        hidden_group.transform = ogt_vox_transform_get_identity();
        hidden_group.parent_group_index = 0;
        hidden_group.layer_index = 0;
        hidden_group.hidden = true;
        ogt_vox_group anim_group = {};
        anim_group.name = "anim_group";
        anim_group.transform = ogt_vox_transform_get_identity();
        anim_group.parent_group_index = 0;
        anim_group.layer_index = 0;
        fx.groups.push_back(root);
        fx.groups.push_back(hidden_group);
        fx.groups.push_back(anim_group);

        // G2 group animation: identity at frame 0, +10 y at frame 1.
        fx.grp_keys.resize(1);
        fx.grp_keys[0] = { { 0, ogt_vox_transform_get_identity() },
                           { 1, tr_translate(0, 10, 0) } };
        fx.groups[2].transform_anim = { fx.grp_keys[0].data(), 2, false };

        // I0 transform animation: the same model 0 moves between the frames.
        fx.xf_keys.resize(1);
        fx.mdl_keys.resize(1);
        fx.xf_keys[0] = { { 0, tr_translate(5, 5, 0) }, { 1, tr_translate(1, 1, 1) } };
        // I7 model animation: model 0 at frame 0, model 1 at frame 1.
        fx.mdl_keys[0] = { { 0, 0 }, { 1, 1 } };

        auto base_instance = [&](uint32_t model_index)
        {
            ogt_vox_instance inst = {};
            inst.model_index = model_index;
            inst.layer_index = 0;
            inst.group_index = 0;
            return inst;
        };

        ogt_vox_instance i0 = base_instance(0);
        i0.transform = tr_translate(5, 5, 0);
        i0.transform_anim = { fx.xf_keys[0].data(), 2, false };

        ogt_vox_instance i1 = base_instance(0);
        i1.transform = tr_flip_x(7, 5, 0);

        ogt_vox_instance i2 = base_instance(0);
        i2.transform = tr_translate(5, 5, 0);
        i2.group_index = 1; // hidden group

        ogt_vox_instance i3 = base_instance(0);
        i3.transform = tr_translate(6, 6, 0);
        i3.hidden = true;

        ogt_vox_instance i4 = base_instance(0);
        i4.transform = tr_translate(7, 7, 0);
        i4.layer_index = 1; // hidden layer

        ogt_vox_instance i5 = base_instance(0);
        i5.transform = tr_swap_xy(20, 20, 0);

        ogt_vox_instance i6 = base_instance(0);
        i6.transform = ogt_vox_transform_get_identity();
        i6.group_index = 2; // animated group

        ogt_vox_instance i7 = base_instance(0);
        i7.transform = tr_translate(30, 0, 0);
        i7.model_anim = { fx.mdl_keys[0].data(), 2, false };

        fx.instances = { i0, i1, i2, i3, i4, i5, i6, i7 };
        fx.finish();
        return fx;
    }

    // Visible instances of the main fixture, in the same high-to-low order the
    // production code will traverse.
    static CellMap reference_main_field(SceneFixture& fx, const uint32_t* order,
                                        uint32_t order_count, uint32_t frame_index)
    {
        CellMap field;
        for (uint32_t k = 0; k < order_count; ++k)
        {
            uint32_t idx = order[k];
            const ogt_vox_instance& inst = fx.instances[idx];
            bool hidden = inst.hidden ||
                (inst.layer_index < fx.scene.num_layers && fx.layers[inst.layer_index].hidden);
            uint32_t g = inst.group_index;
            while (!hidden && g != k_invalid_group_index && g < fx.groups.size())
            {
                if (fx.groups[g].hidden ||
                    (fx.groups[g].layer_index < fx.layers.size() &&
                     fx.layers[fx.groups[g].layer_index].hidden))
                    hidden = true;
                g = fx.groups[g].parent_group_index;
            }
            if (hidden)
                continue;
            uint32_t model_index = ogt_vox_sample_instance_model(&inst, frame_index);
            ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&inst, frame_index, &fx.scene);
            reference_rasterize(fx.scene.models[model_index], tr, field);
        }
        return field;
    }

    static SceneFixture build_tiny_scene(std::vector<uint8_t> vox, uint32_t sx, uint32_t sy, uint32_t sz)
    {
        SceneFixture fx;
        fx.add_model(sx, sy, sz, std::move(vox));
        install_palette_and_matl(fx);
        fx.layers.push_back(ogt_vox_layer{ "shown", ogt_vox_rgba{ 255,255,255,255 }, false });
        ogt_vox_group root = {};
        root.transform = ogt_vox_transform_get_identity();
        root.parent_group_index = k_invalid_group_index;
        fx.groups.push_back(root);
        ogt_vox_instance inst = {};
        inst.model_index = 0;
        // translation equal to the pivot puts local cell 0 on world cell 0
        inst.transform = tr_translate((int32_t)sx / 2, (int32_t)sy / 2, (int32_t)sz / 2);
        fx.instances.push_back(inst);
        fx.finish();
        return fx;
    }

    // ------------------------------------------------------------------
    // normal group
    // ------------------------------------------------------------------

    static int run_normal_overlap_flip()
    {
        SceneFixture fx = build_main_scene();
        bool trans[256];
        default_transmission_table(trans);

        const uint32_t natural[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
        const uint32_t flipped_priority[8] = { 1, 0, 7, 6, 5, 2, 3, 4 };

        // explicit overlap expectation at world cell (5,4,0): I0 has material
        // 2 there while the x-flipped I1 maps material 1 into the same cell.
        auto quads_natural = extract(&fx.scene, 0, trans, natural, 8);
        CellMap ref_natural = reference_main_field(fx, natural, 8, 0);
        TASK_CHECK(ref_natural[std::make_tuple(5, 4, 0)] == MAT_GLASS_LIKE);
        TASK_CHECK(ref_natural[std::make_tuple(6, 4, 0)] == MAT_OPAQUE);

        auto quads_priority = extract(&fx.scene, 0, trans, flipped_priority, 8);
        CellMap ref_priority = reference_main_field(fx, flipped_priority, 8, 0);
        TASK_CHECK(ref_priority[std::make_tuple(5, 4, 0)] == MAT_OPAQUE);
        TASK_CHECK(ref_priority[std::make_tuple(6, 4, 0)] == MAT_GLASS_LIKE);

        // mirroring re-derives integer lower corners: flipped local (2,0,0),
        // pivot-relative (1,-1), lands on integer cell (5,4,0), never (6,4,0).
        TASK_CHECK(ref_natural.count(std::make_tuple(5, 4, 0)) == 1);
        TASK_CHECK(ref_priority.count(std::make_tuple(5, 4, 0)) == 1);

        // axis permutation: local (0,0,0) pivot-relative (-1,-1) swaps to (19,19,0)
        TASK_CHECK(ref_natural[std::make_tuple(19, 19, 0)] == MAT_OPAQUE);

        // I6 rides the animated group whose frame-0 transform is identity: its
        // own identity local transform still goes through the group hierarchy.
        TASK_CHECK(ref_natural[std::make_tuple(-1, -1, 0)] == MAT_OPAQUE);
        // I7 at frame 0 still uses model 0, placed via integer translation.
        TASK_CHECK(ref_natural[std::make_tuple(29, -1, 0)] == MAT_OPAQUE);

        // exact per-cell face coverage, labels and canonical orientation
        FaceMap prod_n = production_faces(quads_natural);
        FaceMap ref_f_n = reference_faces(ref_natural, trans);
        TASK_CHECK(prod_n == ref_f_n);
        FaceMap prod_p = production_faces(quads_priority);
        FaceMap ref_f_p = reference_faces(ref_priority, trans);
        TASK_CHECK(prod_p == ref_f_p);

        // priority actually changes the produced interfaces
        TASK_CHECK(prod_n != prod_p);
        return 0;
    }

    static int run_normal_transparent()
    {
        // 1x3x1 row: glass(2), opaque(1), fake-alpha(3, opaque per table)
        SceneFixture fx = build_tiny_scene({ 2, 1, 3 }, 3, 1, 1);
        bool trans[256];
        default_transmission_table(trans);
        auto quads = extract(&fx.scene, 0, trans);

        // x-axis inner interfaces: plane 1 = 2/1 kept, plane 2 = 1/3 dropped,
        // recorded canonically from the -x side to the +x side.
        const ogt_interface_quad* glass_opaque = nullptr;
        const ogt_interface_quad* opaque_pair = nullptr;
        for (const ogt_interface_quad& q : quads)
        {
            if (q.axis == 0 && q.plane == 1) glass_opaque = &q;
            if (q.axis == 0 && q.plane == 2) opaque_pair = &q;
        }
        TASK_CHECK(glass_opaque != nullptr);
        TASK_CHECK(glass_opaque->material_neg == MAT_GLASS_LIKE);
        TASK_CHECK(glass_opaque->material_pos == MAT_OPAQUE);
        TASK_CHECK(opaque_pair == nullptr); // two opaque materials, even though ids differ

        // outer air contacts on both ends survive
        bool air_glass = false, fakealpha_air = false;
        for (const ogt_interface_quad& q : quads)
        {
            if (q.axis == 0 && q.plane == 0 &&
                q.material_neg == 0 && q.material_pos == MAT_GLASS_LIKE)
                air_glass = true;
            if (q.axis == 0 && q.plane == 3 &&
                q.material_neg == MAT_FAKE_ALPHA && q.material_pos == 0)
                fakealpha_air = true;
        }
        TASK_CHECK(air_glass);
        TASK_CHECK(fakealpha_air);

        // reference coverage must match exactly
        CellMap field;
        reference_rasterize(fx.scene.models[0], fx.instances[0].transform, field);
        TASK_CHECK(production_faces(quads) == reference_faces(field, trans));
        return 0;
    }

    static int run_normal_merge()
    {
        // 2x2x1 (x-then-y storage): y0 = 1 1, y1 = 1 2. The -y outer face is
        // one uniform strip and must merge; the +y outer face crosses a
        // material junction and must stay split into two quads.
        SceneFixture fx = build_tiny_scene({ 1, 1,
                                             1, 2 }, 2, 2, 1);
        bool trans[256];
        default_transmission_table(trans);
        auto quads = extract(&fx.scene, 0, trans);

        const ogt_interface_quad* merged_minus_y = nullptr;
        std::vector<const ogt_interface_quad*> plus_y;
        for (const ogt_interface_quad& q : quads)
        {
            if (q.axis != 1) continue;
            if (q.plane == 0 && q.material_neg == 0 && q.material_pos == MAT_OPAQUE)
                merged_minus_y = &q;
            if (q.plane == 2)
                plus_y.push_back(&q);
        }
        TASK_CHECK(merged_minus_y != nullptr);
        // axis == 1: size[] follows in-plane axes x then z; the strip spans 2 x-cells
        TASK_CHECK(merged_minus_y->size[0] == 2 && merged_minus_y->size[1] == 1);
        TASK_CHECK(plus_y.size() == 2); // junction preserved, no merge across it
        for (const ogt_interface_quad* q : plus_y)
            TASK_CHECK(q->size[0] == 1 && q->size[1] == 1);

        // same-material interior: no face is emitted between identical media
        for (const ogt_interface_quad& q : quads)
            TASK_CHECK(q.material_neg != q.material_pos);

        CellMap field;
        reference_rasterize(fx.scene.models[0], fx.instances[0].transform, field);
        TASK_CHECK(production_faces(quads) == reference_faces(field, trans));
        return 0;
    }

    // ------------------------------------------------------------------
    // boundary group
    // ------------------------------------------------------------------

    static int run_boundary_single()
    {
        SceneFixture fx = build_tiny_scene({ MAT_OPAQUE }, 1, 1, 1);
        bool trans[256];
        default_transmission_table(trans);
        auto quads = extract(&fx.scene, 0, trans);

        // one isolated voxel keeps exactly six directed unit faces
        TASK_CHECK(quads.size() == 6);
        for (int axis = 0; axis < 3; ++axis)
        {
            const ogt_interface_quad* low = nullptr;
            const ogt_interface_quad* high = nullptr;
            for (const ogt_interface_quad& q : quads)
            {
                if (q.axis != axis) continue;
                TASK_CHECK(q.size[0] == 1 && q.size[1] == 1);
                if (q.plane == 0) low = &q;
                if (q.plane == 1) high = &q;
            }
            TASK_CHECK(low && high);
            TASK_CHECK(low->material_neg == 0 && low->material_pos == MAT_OPAQUE);
            TASK_CHECK(high->material_neg == MAT_OPAQUE && high->material_pos == 0);
        }
        return 0;
    }

    static int run_boundary_pivot()
    {
        SceneFixture fx = build_main_scene();
        bool trans[256];
        default_transmission_table(trans);
        const uint32_t natural[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };

        // frame 0: odd/even model 3x2x1 with pivot (1,1,0), translation
        // (5,5,0): local origin cell lands at (4,4,0), nothing goes negative.
        auto quads0 = extract(&fx.scene, 0, trans, natural, 8);
        CellMap ref0;
        {
            const ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&fx.instances[0], 0, &fx.scene);
            reference_rasterize(fx.scene.models[0], tr, ref0);
        }
        TASK_CHECK(ref0[std::make_tuple(4, 4, 0)] == MAT_OPAQUE);
        TASK_CHECK(ref0.count(std::make_tuple(3, 3, 0)) == 0);
        TASK_CHECK(ref0.count(std::make_tuple(4, 3, 0)) == 0); // even y pivot consumes no -y cell
        FaceMap faces0 = production_faces(quads0);
        // full fixture reference (all visible instances) for exact coverage
        CellMap full0 = reference_main_field(fx, natural, 8, 0);
        TASK_CHECK(faces0 == reference_faces(full0, trans));

        // I0 is ONE model that only changes position: same model index at both
        // frames, but the frame-1 translation moves its grid next to the origin.
        TASK_CHECK(ogt_vox_sample_instance_model(&fx.instances[0], 0) == 0);
        TASK_CHECK(ogt_vox_sample_instance_model(&fx.instances[0], 1) == 0);
        CellMap i0_frame1;
        {
            const ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&fx.instances[0], 1, &fx.scene);
            reference_rasterize(fx.scene.models[0], tr, i0_frame1);
        }
        TASK_CHECK(i0_frame1[std::make_tuple(0, 0, 1)] == MAT_OPAQUE);
        TASK_CHECK(i0_frame1.count(std::make_tuple(-1, -1, 1)) == 0);

        // model animation moves to I7: at frame 1 it swaps model 0 for the even
        // 2x2x2 model (pivot 1,1,1) while staying at translation (30,0,0), so
        // that grid occupies exactly [29,31) x [-1,1) x [-1,1).
        TASK_CHECK(ogt_vox_sample_instance_model(&fx.instances[7], 0) == 0);
        TASK_CHECK(ogt_vox_sample_instance_model(&fx.instances[7], 1) == 1);
        CellMap i7_frame1;
        {
            const ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&fx.instances[7], 1, &fx.scene);
            reference_rasterize(fx.scene.models[1], tr, i7_frame1);
        }
        TASK_CHECK(i7_frame1.size() == 8);
        TASK_CHECK(i7_frame1[std::make_tuple(29, -1, -1)] == MAT_OPAQUE);
        TASK_CHECK(i7_frame1[std::make_tuple(30, 0, 0)] == MAT_OPAQUE);
        TASK_CHECK(i7_frame1.count(std::make_tuple(31, 0, 0)) == 0);

        // group animation: I6 keeps an identity local transform but its group
        // adds +10 y at frame 1, shifting the whole grid upward by 10 cells.
        TASK_CHECK(ogt_vox_sample_instance_transform_global(&fx.instances[6], 1, &fx.scene).m31
                   == 10.0f);
        CellMap i6_frame1;
        {
            const ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&fx.instances[6], 1, &fx.scene);
            reference_rasterize(fx.scene.models[0], tr, i6_frame1);
        }
        TASK_CHECK(i6_frame1[std::make_tuple(-1, 9, 0)] == MAT_OPAQUE);
        TASK_CHECK(i6_frame1.count(std::make_tuple(-1, -1, 0)) == 0);

        // full frame-1 coverage, built per visible instance via the library's
        // own sampling functions, must match production exactly.
        auto quads1 = extract(&fx.scene, 1, trans, natural, 8);
        CellMap full1 = reference_main_field(fx, natural, 8, 1);
        TASK_CHECK(production_faces(quads1) == reference_faces(full1, trans));
        // the two frames genuinely produce different interface sets
        TASK_CHECK(production_faces(quads0) != production_faces(quads1));
        return 0;
    }

    static int run_boundary_hidden()
    {
        SceneFixture fx = build_main_scene();
        bool trans[256];
        default_transmission_table(trans);
        const uint32_t natural[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };

        auto quads = extract(&fx.scene, 0, trans, natural, 8);
        CellMap visible = reference_main_field(fx, natural, 8, 0);

        // the hidden instances occupy (or cover) cells around (5,5,0)/(6,6,0)/
        // (7,7,0); reference only contains visible instances and output must
        // match it exactly, proving hidden geometry never occludes.
        TASK_CHECK(visible.count(std::make_tuple(7, 7, 0)) == 0);
        TASK_CHECK(visible.count(std::make_tuple(6, 6, 0)) == 0);
        TASK_CHECK(production_faces(quads) == reference_faces(visible, trans));

        // a scene where every instance is hidden produces no interfaces
        for (ogt_vox_instance& inst : fx.instances)
            inst.hidden = true;
        auto empty = extract(&fx.scene, 0, trans, natural, 8);
        TASK_CHECK(empty.empty());

        // hidden parent group alone also removes its whole subtree
        for (ogt_vox_instance& inst : fx.instances)
            inst.hidden = false;
        fx.instances[0].group_index = 1; // move I0 under the hidden group
        auto subtree = extract(&fx.scene, 0, trans, natural, 8);
        CellMap ref_sub;
        for (uint32_t idx : natural)
        {
            if (idx == 0) continue;
            const ogt_vox_instance& inst = fx.instances[idx];
            if (inst.hidden || inst.layer_index == 1 || inst.group_index == 1)
                continue;
            uint32_t mi = ogt_vox_sample_instance_model(&inst, 0);
            ogt_vox_transform tr =
                ogt_vox_sample_instance_transform_global(&inst, 0, &fx.scene);
            reference_rasterize(fx.scene.models[mi], tr, ref_sub);
        }
        TASK_CHECK(production_faces(subtree) == reference_faces(ref_sub, trans));
        return 0;
    }

    // ------------------------------------------------------------------
    // compatibility group
    // ------------------------------------------------------------------

    static int run_compat_table()
    {
        // row glass(2), opaque(1), fake-alpha(3)
        SceneFixture fx = build_tiny_scene({ 2, 1, 3 }, 3, 1, 1);

        bool trans[256] = {};
        trans[MAT_GLASS_LIKE] = true; // palette alpha 255, MATL diffuse: still transmissive
        auto quads = extract(&fx.scene, 0, trans);
        bool has_21 = false, has_13 = false;
        for (const ogt_interface_quad& q : quads)
        {
            if (q.axis != 0) continue;
            if (q.plane == 1 && q.material_neg == 2 && q.material_pos == 1) has_21 = true;
            if (q.plane == 2) has_13 = true; // opaque 1 vs opaque 3 (alpha 0, MATL glass)
        }
        TASK_CHECK(has_21);
        TASK_CHECK(!has_13);

        // invert the table: now 2 is opaque and 3 is transmissive. Palette and
        // MATL are unchanged, so the decisions must flip with the table only.
        bool trans_swapped[256] = {};
        trans_swapped[MAT_FAKE_ALPHA] = true;
        auto swapped = extract(&fx.scene, 0, trans_swapped);
        bool swapped_21 = false, swapped_13 = false;
        for (const ogt_interface_quad& q : swapped)
        {
            if (q.axis != 0) continue;
            if (q.plane == 1) swapped_21 = true;
            if (q.plane == 2 && q.material_neg == 1 && q.material_pos == 3) swapped_13 = true;
        }
        TASK_CHECK(!swapped_21); // both opaque per the swapped table
        TASK_CHECK(swapped_13);

        // air/glass stays an interface under either table because air always counts
        bool air_contact = false;
        for (const ogt_interface_quad& q : swapped)
            if (q.axis == 0 && q.plane == 3 && q.material_pos == 0)
                air_contact = true;
        TASK_CHECK(air_contact);
        return 0;
    }

    static int run_compat_meshify()
    {
        // the original per-model meshify API must remain usable alongside the
        // new scene entry point.
        ogt_voxel_meshify_context ctx = {};
        ogt_mesh_rgba palette[256] = {};
        palette[1] = { 255, 0, 0, 255 };
        const uint8_t voxes[] = { 1, 1 };
        ogt_mesh* mesh = ogt_mesh_from_paletted_voxels_greedy(&ctx, voxes, 2, 1, 1, palette);
        TASK_CHECK(mesh != nullptr);
        TASK_CHECK(mesh->index_count == 36);
        TASK_CHECK(mesh->vertex_count == 24);
        ogt_mesh_destroy(&ctx, mesh);

        ogt_mesh* simple = ogt_mesh_from_paletted_voxels_simple(&ctx, voxes, 2, 1, 1, palette);
        TASK_CHECK(simple != nullptr);
        TASK_CHECK(simple->index_count > 0);
        ogt_mesh_destroy(&ctx, simple);
        return 0;
    }

    static int run_compat_guards()
    {
        SceneFixture fx = build_main_scene();
        bool trans[256];
        default_transmission_table(trans);
        ogt_interface_quad* quads = nullptr;

        TASK_CHECK(ogt_scene_extract_interfaces(nullptr, &quads) == 0);
        TASK_CHECK(quads == nullptr);

        ogt_scene_interface_params bad = {};
        bad.scene = &fx.scene;
        bad.frame_index = 0;
        bad.transmissive = trans;
        bad.transmissive_count = 255; // table must cover all 256 color indices
        TASK_CHECK(ogt_scene_extract_interfaces(&bad, &quads) == 0);
        TASK_CHECK(quads == nullptr);

        bad.transmissive_count = 256;
        bad.transmissive = nullptr;
        TASK_CHECK(ogt_scene_extract_interfaces(&bad, &quads) == 0);

        // out-of-range order entries are ignored, visible scene still meshes
        bad.transmissive = trans;
        const uint32_t order_with_garbage[3] = { 0, 9999, 1 };
        bad.instance_order = order_with_garbage;
        bad.instance_order_count = 3;
        uint32_t count = ogt_scene_extract_interfaces(&bad, &quads);
        TASK_CHECK(count > 0 && quads != nullptr);
        ogt_destroy_interfaces(quads);
        quads = nullptr;

        // default ordering (null order array) also works
        bad.instance_order = nullptr;
        bad.instance_order_count = 0;
        TASK_CHECK(ogt_scene_extract_interfaces(&bad, &quads) > 0);
        ogt_destroy_interfaces(quads);
        return 0;
    }
}

extern "C" const struct task_case task_cases[] = {
    { "normal",        "overlap_flip_coverage",   run_normal_overlap_flip },
    { "normal",        "transparent_adjacency",   run_normal_transparent },
    { "normal",        "plane_merge_junction",    run_normal_merge },
    { "boundary",      "single_voxel_six_faces",  run_boundary_single },
    { "boundary",      "pivot_parity_animation",  run_boundary_pivot },
    { "boundary",      "hidden_instances_skipped", run_boundary_hidden },
    { "compatibility", "transmission_table_wins", run_compat_table },
    { "compatibility", "legacy_meshify_api",      run_compat_meshify },
    { "compatibility", "api_argument_guards",     run_compat_guards },
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
