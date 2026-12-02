/*
    Scene-level voxel material interface extraction. See ogt_voxel_interfaces.h
    for the contract. Implementation notes:

    * instance models and global transforms at a frame are obtained exclusively
      through ogt_vox_sample_instance_model / ogt_vox_sample_instance_transform_global.
    * local cell [i, i+1) is first shifted to pivot-relative coordinates using
      the per-axis integer pivot size/2, then mapped through the instance
      global transform. After an axis flip the world integer lower corner is
      re-derived from the (flipped) world bounds, rather than reusing the local
      cell's lower corner.
    * overlapping cells resolve by caller-supplied instance priority, keeping
      the first non-empty voxel only, so the resulting world field is a single
      directed interface set with no duplicated sheets.
*/
#include "ogt_voxel_interfaces.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr uint32_t k_invalid_group = UINT32_MAX;

    struct CellKey
    {
        int32_t x, y, z;
        bool operator==(const CellKey& rhs) const
        {
            return x == rhs.x && y == rhs.y && z == rhs.z;
        }
    };

    struct CellKeyHash
    {
        size_t operator()(const CellKey& key) const
        {
            // FNV-style combine of the three integer coordinates.
            size_t h = 1469598103934665603ULL;
            auto mix = [&](uint32_t v)
            {
                for (int b = 0; b < 4; ++b)
                {
                    h ^= (size_t)((v >> (b * 8)) & 0xFFu);
                    h *= 1099511628211ULL;
                }
            };
            mix((uint32_t)key.x);
            mix((uint32_t)key.y);
            mix((uint32_t)key.z);
            return h;
        }
    };

    struct AxisMap
    {
        bool    valid;
        int     local_axis[3]; // world axis a <- local axis local_axis[a]
        int     sign[3];       // +1 / -1 contribution of that local axis
        int32_t translate[3];  // integer world translation
    };

    static bool nearly_integer(float v, int32_t* out_value)
    {
        float r = std::round(v);
        if (std::fabs(v - r) > 1e-4f)
            return false;
        *out_value = (int32_t)r;
        return true;
    }

    // Decompose a transform into an integer translation plus a signed axis
    // permutation (integer displacement, axis permutation, axis flip).
    static AxisMap decompose_transform(const ogt_vox_transform& tr)
    {
        AxisMap map = {};
        map.valid = false;
        for (int a = 0; a < 3; ++a)
            map.local_axis[a] = -1;

        // the 3x3 linear part is stored column-major as m{row}{col}.
        float L[3][3] = {
            { tr.m00, tr.m01, tr.m02 },
            { tr.m10, tr.m11, tr.m12 },
            { tr.m20, tr.m21, tr.m22 },
        };

        bool used_local[3] = { false, false, false };
        for (int row = 0; row < 3; ++row)
        {
            int found = -1;
            int sign = 0;
            for (int col = 0; col < 3; ++col)
            {
                float v = L[row][col];
                if (std::fabs(v) < 1e-6f)
                    continue;
                if (std::fabs(std::fabs(v) - 1.0f) > 1e-4f)
                    return map; // non cardinal entry: unsupported
                if (found != -1)
                    return map; // more than one nonzero entry on this world axis
                found = col;
                sign = (v > 0.0f) ? 1 : -1;
            }
            if (found == -1 || used_local[found])
                return map;
            used_local[found] = true;
            map.local_axis[row] = found;
            map.sign[row] = sign;
        }
        for (int col = 0; col < 3; ++col)
            if (!used_local[col])
                return map;

        if (!nearly_integer(tr.m30, &map.translate[0]) ||
            !nearly_integer(tr.m31, &map.translate[1]) ||
            !nearly_integer(tr.m32, &map.translate[2]))
            return map;

        map.valid = true;
        return map;
    }

    static bool layer_is_hidden(const ogt_vox_scene* scene, uint32_t layer_index)
    {
        return layer_index < scene->num_layers && scene->layers[layer_index].hidden;
    }

    // An instance is hidden when itself, the layer it belongs to, or any
    // ancestor group (with its layer) is hidden.
    static bool instance_is_hidden(const ogt_vox_scene* scene, const ogt_vox_instance& instance)
    {
        if (instance.hidden || layer_is_hidden(scene, instance.layer_index))
            return true;

        uint32_t group_index = instance.group_index;
        while (group_index != k_invalid_group && group_index < scene->num_groups)
        {
            const ogt_vox_group& group = scene->groups[group_index];
            if (group.hidden || layer_is_hidden(scene, group.layer_index))
                return true;
            group_index = group.parent_group_index;
        }
        return false;
    }

    static int32_t cell_axis(const CellKey& key, int axis)
    {
        return axis == 0 ? key.x : (axis == 1 ? key.y : key.z);
    }

    struct WorldField
    {
        std::unordered_map<CellKey, uint8_t, CellKeyHash> cells;
        int32_t min[3] = { 0, 0, 0 };
        int32_t max[3] = { -1, -1, -1 }; // inclusive lower-corner bounds
        bool any = false;

        void put(const CellKey& key, uint8_t material)
        {
            auto inserted = cells.emplace(key, material);
            if (inserted.second)
            {
                if (!any)
                {
                    min[0] = max[0] = key.x;
                    min[1] = max[1] = key.y;
                    min[2] = max[2] = key.z;
                    any = true;
                }
                else
                {
                    for (int a = 0; a < 3; ++a)
                    {
                        int32_t v = cell_axis(key, a);
                        if (v < min[a]) min[a] = v;
                        if (v > max[a]) max[a] = v;
                    }
                }
            }
        }

        uint8_t get(int32_t x, int32_t y, int32_t z) const
        {
            auto it = cells.find(CellKey{ x, y, z });
            return it == cells.end() ? 0u : it->second;
        }
    };

    static void rasterize_instance(const ogt_vox_scene* scene,
                                   const ogt_vox_instance& instance,
                                   uint32_t frame_index,
                                   WorldField& field)
    {
        uint32_t model_index = ogt_vox_sample_instance_model(&instance, frame_index);
        if (model_index >= scene->num_models)
            return;
        const ogt_vox_model* model = scene->models[model_index];
        if (!model || model->size_x == 0 || model->size_y == 0 || model->size_z == 0)
            return;

        ogt_vox_transform global =
            ogt_vox_sample_instance_transform_global(&instance, frame_index, scene);
        AxisMap map = decompose_transform(global);
        if (!map.valid)
            return; // unsupported transform: contributes nothing

        const int32_t size_local[3] = {
            (int32_t)model->size_x, (int32_t)model->size_y, (int32_t)model->size_z
        };
        // integer pivot: local cell [i, i+1) becomes [i - pivot, i + 1 - pivot)
        const int32_t pivot[3] = {
            size_local[0] / 2, size_local[1] / 2, size_local[2] / 2
        };

        for (int32_t lz = 0; lz < size_local[2]; ++lz)
        {
            for (int32_t ly = 0; ly < size_local[1]; ++ly)
            {
                for (int32_t lx = 0; lx < size_local[0]; ++lx)
                {
                    uint32_t vidx = (uint32_t)lx +
                                    (uint32_t)ly * model->size_x +
                                    (uint32_t)lz * model->size_x * model->size_y;
                    uint8_t material = model->voxel_data[vidx];
                    if (material == 0)
                        continue;

                    const int32_t local_rel[3] = {
                        lx - pivot[0], ly - pivot[1], lz - pivot[2]
                    };

                    CellKey cell = {};
                    int32_t* corner[3] = { &cell.x, &cell.y, &cell.z };
                    for (int a = 0; a < 3; ++a)
                    {
                        int s = map.local_axis[a];
                        // integer anchor of the mapped unit cube on this world axis
                        int32_t anchor = map.translate[a] + map.sign[a] * local_rel[s];
                        // a flipped axis reverses the cube, so the integer lower
                        // corner is re-derived from the world bounds.
                        *corner[a] = (map.sign[a] < 0) ? anchor - 1 : anchor;
                    }
                    field.put(cell, material);
                }
            }
        }
    }

    struct FaceLabel
    {
        uint8_t material_neg;
        uint8_t material_pos;
        bool operator==(const FaceLabel& rhs) const
        {
            return material_neg == rhs.material_neg && material_pos == rhs.material_pos;
        }
    };

    static bool interface_kept(const bool* transmissive, uint8_t material_neg, uint8_t material_pos)
    {
        if (material_neg == material_pos)
            return false; // identical media, including air/air and opaque/opaque same id
        // both non-air and fully opaque: no transmission path
        if (material_neg != 0 && material_pos != 0 &&
            !transmissive[material_neg] && !transmissive[material_pos])
            return false;
        // air (0) or at least one transmissive side, and materials differ
        return true;
    }

    // Greedy plane merge of the kept per-cell faces on one (axis, plane) slice,
    // using the standard 2D mask expansion algorithm. Only faces sharing both
    // materials and canonical direction are merged; interface turns / junctions
    // carry different labels and stay separate.
    static void merge_plane_faces(const WorldField& field,
                                  const bool* transmissive,
                                  int axis, int32_t plane,
                                  int u_axis, int v_axis,
                                  std::vector<ogt_interface_quad>& out)
    {
        const int32_t umin = field.min[u_axis], umax = field.max[u_axis];
        const int32_t vmin = field.min[v_axis], vmax = field.max[v_axis];
        const int32_t w = umax - umin + 1;
        const int32_t h = vmax - vmin + 1;

        struct Slot { FaceLabel label; bool used; };
        std::vector<Slot> slots((size_t)w * h);
        for (int32_t v = vmin; v <= vmax; ++v)
        {
            for (int32_t u = umin; u <= umax; ++u)
            {
                int32_t neg[3] = { 0, 0, 0 }, pos[3] = { 0, 0, 0 };
                neg[u_axis] = u; neg[v_axis] = v; neg[axis] = plane - 1;
                pos[u_axis] = u; pos[v_axis] = v; pos[axis] = plane;
                FaceLabel label;
                label.material_neg = field.get(neg[0], neg[1], neg[2]);
                label.material_pos = field.get(pos[0], pos[1], pos[2]);
                Slot& slot = slots[(size_t)(v - vmin) * w + (u - umin)];
                slot.label = label;
                // "no interface" slots are pre-consumed so expansion skips them.
                slot.used = !interface_kept(transmissive, label.material_neg, label.material_pos);
            }
        }

        for (int32_t rv = 0; rv < h; ++rv)
        {
            int32_t ru = 0;
            while (ru < w)
            {
                Slot& first = slots[(size_t)rv * w + ru];
                if (first.used)
                {
                    ++ru;
                    continue;
                }
                FaceLabel label = first.label;

                // extend the run across this row
                int32_t ru_end = ru + 1;
                while (ru_end < w)
                {
                    Slot& s = slots[(size_t)rv * w + ru_end];
                    if (s.used || !(s.label == label))
                        break;
                    ++ru_end;
                }

                // extend into following rows while every covered slot matches
                int32_t rv_end = rv + 1;
                bool can_grow = true;
                while (can_grow && rv_end < h)
                {
                    for (int32_t cu = ru; cu < ru_end; ++cu)
                    {
                        Slot& s = slots[(size_t)rv_end * w + cu];
                        if (s.used || !(s.label == label))
                        {
                            can_grow = false;
                            break;
                        }
                    }
                    if (can_grow)
                        ++rv_end;
                }

                for (int32_t cv = rv; cv < rv_end; ++cv)
                    for (int32_t cu = ru; cu < ru_end; ++cu)
                        slots[(size_t)cv * w + cu].used = true;

                ogt_interface_quad quad = {};
                quad.axis = (uint8_t)axis;
                quad.plane = plane;
                int32_t origin[3] = { 0, 0, 0 };
                int32_t extent[3] = { 0, 0, 0 };
                origin[axis] = plane;
                origin[u_axis] = umin + ru;
                origin[v_axis] = vmin + rv;
                extent[u_axis] = ru_end - ru;
                extent[v_axis] = rv_end - rv;
                for (int a = 0; a < 3; ++a)
                    quad.origin[a] = origin[a];
                int q = 0;
                for (int a = 0; a < 3; ++a)
                    if (a != axis)
                        quad.size[q++] = extent[a];
                quad.material_neg = label.material_neg;
                quad.material_pos = label.material_pos;
                out.push_back(quad);

                ru = ru_end;
            }
        }
    }
}

uint32_t ogt_scene_extract_interfaces(const ogt_scene_interface_params* params,
                                      ogt_interface_quad** out_quads)
{
    *out_quads = nullptr;
    if (!params || !params->scene || !params->transmissive ||
        params->transmissive_count != 256)
        return 0;

    const ogt_vox_scene* scene = params->scene;
    const bool* transmissive = params->transmissive;

    // Resolve the high-to-low priority traversal order.
    std::vector<uint32_t> order;
    order.reserve(scene->num_instances);
    if (params->instance_order && params->instance_order_count)
    {
        for (uint32_t i = 0; i < params->instance_order_count; ++i)
        {
            uint32_t idx = params->instance_order[i];
            if (idx < scene->num_instances)
                order.push_back(idx);
        }
    }
    else
    {
        for (uint32_t i = 0; i < scene->num_instances; ++i)
            order.push_back(i);
    }

    WorldField field;
    for (uint32_t instance_index : order)
    {
        const ogt_vox_instance& instance = scene->instances[instance_index];
        if (instance_is_hidden(scene, instance))
            continue; // hidden instances never occlude other instances
        rasterize_instance(scene, instance, params->frame_index, field);
    }

    if (!field.any)
        return 0;

    std::vector<ogt_interface_quad> quads;
    for (int axis = 0; axis < 3; ++axis)
    {
        int u_axis = (axis + 1) % 3;
        int v_axis = (axis + 2) % 3;
        // planes span every integer boundary of the occupied region, including
        // the outer air boundaries.
        for (int32_t plane = field.min[axis]; plane <= field.max[axis] + 1; ++plane)
            merge_plane_faces(field, transmissive, axis, plane, u_axis, v_axis, quads);
    }

    if (quads.empty())
        return 0;

    ogt_interface_quad* heap = new ogt_interface_quad[quads.size()];
    for (size_t i = 0; i < quads.size(); ++i)
        heap[i] = quads[i];
    *out_quads = heap;
    return (uint32_t)quads.size();
}

void ogt_destroy_interfaces(ogt_interface_quad* quads)
{
    delete[] quads;
}
