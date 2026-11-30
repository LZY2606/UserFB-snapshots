/*
    ogt_voxel_interfaces implementation. See ogt_voxel_interfaces.h for the
    public contract. Everything below is internal to this translation unit.
*/
#include "ogt_voxel_interfaces.h"
#include "ogt_vox.h"

#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace {

// integer cell of the sparse world grid
struct CellKey
{
    int32_t x, y, z;

    bool operator==(const CellKey& other) const
    {
        return x == other.x && y == other.y && z == other.z;
    }
};

struct CellKeyHash
{
    size_t operator()(const CellKey& key) const
    {
        // mix each signed coordinate into a 64 bit hash
        uint64_t h = (uint64_t)(uint32_t)key.x + 0x9e3779b97f4a7c15ull;
        h ^= (uint64_t)(uint32_t)key.y + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)key.z + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return (size_t)h;
    }
};

struct IntTransform
{
    // world[k] = sign[k] * local[perm[k]] + translation[k]
    int32_t perm[3];
    int32_t sign[3];
    int32_t translation[3];
    bool    valid;
};

// the scene sampling contract only supports integer translations, axis
// permutations and axis flips. reject anything else (e.g. fractional or
// sheared matrices) instead of silently snapping it.
//
// ogt_vox matrices use row-vector semantics, so entry m{la}{k} is the
// coefficient of local axis `la` in world axis k and the translation is in
// m30/m31/m32. the 16 floats are laid out contiguously as m00..m33.
IntTransform decode_integer_transform(const ogt_vox_transform& t)
{
    IntTransform result;
    result.valid = false;
    memset(result.perm, 0, sizeof(result.perm));
    memset(result.sign, 0, sizeof(result.sign));
    memset(result.translation, 0, sizeof(result.translation));

    const float* m = &t.m00;

    // the homogeneous row must be (0, 0, 0, 1).
    if (m[0 * 4 + 3] != 0.0f || m[1 * 4 + 3] != 0.0f ||
        m[2 * 4 + 3] != 0.0f || m[3 * 4 + 3] != 1.0f)
        return result;

    bool used_axis[3] = { false, false, false };

    for (int world_axis = 0; world_axis < 3; ++world_axis)
    {
        int local_axis = -1;
        for (int la = 0; la < 3; ++la)
        {
            float entry = m[la * 4 + world_axis];
            if (entry == 1.0f || entry == -1.0f)
            {
                if (local_axis != -1)
                    return result; // more than one non-zero entry
                local_axis = la;
            }
            else if (entry != 0.0f)
            {
                return result; // non cardinal entry
            }
        }
        if (local_axis == -1 || used_axis[local_axis])
            return result; // zero column or repeated local axis

        used_axis[local_axis] = true;
        result.perm[world_axis] = local_axis;
        result.sign[world_axis] = (m[local_axis * 4 + world_axis] < 0.0f) ? -1 : 1;

        // translation must be an integer value.
        float value = m[3 * 4 + world_axis];
        float rounded = (float)(int64_t)value;
        if (rounded != value)
            return result;
        int64_t integer = (int64_t)value;
        if (integer < INT32_MIN || integer > INT32_MAX)
            return result;
        result.translation[world_axis] = (int32_t)integer;
    }

    result.valid = true;
    return result;
}

// an instance is hidden when it is hidden itself, when its layer is hidden,
// or when any of its ancestor groups is hidden.
bool is_instance_visible(const ogt_vox_scene* scene, const ogt_vox_instance* instance)
{
    if (instance->hidden)
        return false;

    if (instance->layer_index != k_invalid_layer_index &&
        instance->layer_index < scene->num_layers &&
        scene->layers[instance->layer_index].hidden)
        return false;

    uint32_t group_index = instance->group_index;
    while (group_index != k_invalid_group_index && group_index < scene->num_groups)
    {
        const ogt_vox_group* group = &scene->groups[group_index];
        if (group->hidden)
            return false;
        if (group->layer_index != k_invalid_layer_index &&
            group->layer_index < scene->num_layers &&
            scene->layers[group->layer_index].hidden)
            return false;
        group_index = group->parent_group_index;
    }
    return true;
}

// key of a canonical unit interface, used to deduplicate faces.
struct InterfaceKey
{
    int32_t axis;
    int32_t p;     // plane coordinate
    int32_t a, b;  // cell coordinates on the negative side along the other axes
    uint8_t material_neg;
    uint8_t material_pos;

    bool operator==(const InterfaceKey& other) const
    {
        return axis == other.axis && p == other.p && a == other.a && b == other.b &&
               material_neg == other.material_neg && material_pos == other.material_pos;
    }
};

struct InterfaceKeyHash
{
    size_t operator()(const InterfaceKey& key) const
    {
        uint64_t h = (uint64_t)(uint32_t)key.axis + 0x9e3779b97f4a7c15ull;
        h ^= (uint64_t)(uint32_t)key.p + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)key.a + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)key.b + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= (uint64_t)key.material_neg + (h << 6) + (h >> 2);
        h ^= (uint64_t)key.material_pos + (h << 6) + (h >> 2);
        return (size_t)h;
    }
};

// greedy merge of unit interfaces into rectangles. each stored interface is a
// single cell patch; patches are only merged while their plane, tangential
// layer, orientation and both material ids stay identical, so interface
// turns and junctions are never erased.
std::vector<ogt_voxel_interface_face>
merge_interfaces(int32_t axis, const std::unordered_set<InterfaceKey, InterfaceKeyHash>& unit_faces)
{
    const int u_axis = (axis + 1) % 3;
    const int v_axis = (axis + 2) % 3;

    // one row table per (plane, tangential layer, material pair).
    struct RowKey
    {
        int32_t p;
        int32_t v;
        uint8_t material_neg;
        uint8_t material_pos;

        bool operator==(const RowKey& other) const
        {
            return p == other.p && v == other.v &&
                   material_neg == other.material_neg &&
                   material_pos == other.material_pos;
        }
    };
    struct RowKeyHash
    {
        size_t operator()(const RowKey& key) const
        {
            uint64_t h = (uint64_t)(uint32_t)key.p + 0x9e3779b97f4a7c15ull;
            h ^= (uint64_t)(uint32_t)key.v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            h ^= (uint64_t)key.material_neg + (h << 6) + (h >> 2);
            h ^= (uint64_t)key.material_pos + (h << 6) + (h >> 2);
            return (size_t)h;
        }
    };
    struct Span
    {
        int32_t u_min, u_max; // inclusive u range of the row
    };
    struct Row
    {
        RowKey key;
        std::vector<Span> spans; // abutting unit spans already merged
    };

    std::unordered_map<RowKey, size_t, RowKeyHash> row_index;
    std::vector<Row> rows;

    for (const InterfaceKey& key : unit_faces)
    {
        if (key.axis != axis)
            continue;
        RowKey row_key;
        row_key.p = key.p;
        row_key.v = key.b;
        row_key.material_neg = key.material_neg;
        row_key.material_pos = key.material_pos;

        auto found = row_index.find(row_key);
        if (found == row_index.end())
        {
            Row row;
            row.key = row_key;
            row_index.emplace(row_key, rows.size());
            rows.push_back(std::move(row));
            found = row_index.find(row_key);
        }
        rows[found->second].spans.push_back(Span{ key.a, key.a });
    }

    // sort and coalesce the unit spans of every row.
    for (Row& row : rows)
    {
        std::sort(row.spans.begin(), row.spans.end(),
                  [](const Span& lhs, const Span& rhs) { return lhs.u_min < rhs.u_min; });
        std::vector<Span> merged;
        for (const Span& span : row.spans)
        {
            if (!merged.empty() && merged.back().u_max + 1 == span.u_min)
                merged.back().u_max = span.u_max;
            else
                merged.push_back(span);
        }
        row.spans.swap(merged);
    }

    // deterministic row order: plane, then v layer, then material pair.
    std::vector<size_t> row_order;
    row_order.reserve(rows.size());
    for (size_t i = 0; i < rows.size(); ++i)
        row_order.push_back(i);
    std::sort(row_order.begin(), row_order.end(), [&](size_t lhs, size_t rhs) {
        const RowKey& a = rows[lhs].key;
        const RowKey& b = rows[rhs].key;
        if (a.p != b.p) return a.p < b.p;
        if (a.v != b.v) return a.v < b.v;
        if (a.material_neg != b.material_neg) return a.material_neg < b.material_neg;
        return a.material_pos < b.material_pos;
    });

    // consumed (row, span) pairs belong to an already emitted rectangle.
    std::vector<std::vector<bool>> consumed(rows.size());
    for (size_t r = 0; r < rows.size(); ++r)
        consumed[r].assign(rows[r].spans.size(), false);

    std::vector<ogt_voxel_interface_face> result;

    for (size_t row_pos : row_order)
    {
        const Row& row = rows[row_pos];
        for (size_t s = 0; s < row.spans.size(); ++s)
        {
            if (consumed[row_pos][s])
                continue;
            consumed[row_pos][s] = true;

            const Span& initial = row.spans[s];
            int32_t v_min = row.key.v;
            int32_t v_max = row.key.v;

            // extend along +v while the next identical row carries a span
            // with exactly the same u range.
            for (int32_t next_v = row.key.v + 1; ; ++next_v)
            {
                RowKey next_key = row.key;
                next_key.v = next_v;
                auto next_it = row_index.find(next_key);
                if (next_it == row_index.end())
                    break;
                size_t next_row = next_it->second;
                const Span* match = nullptr;
                size_t match_span = 0;
                for (size_t k = 0; k < rows[next_row].spans.size(); ++k)
                {
                    const Span& candidate = rows[next_row].spans[k];
                    if (candidate.u_min == initial.u_min && candidate.u_max == initial.u_max)
                    {
                        match = &candidate;
                        match_span = k;
                        break;
                    }
                }
                if (!match || consumed[next_row][match_span])
                    break;
                consumed[next_row][match_span] = true;
                v_max = next_v;
            }

            ogt_voxel_interface_face face;
            memset(&face, 0, sizeof(face));
            face.axis = axis;
            face.base[axis] = row.key.p;
            face.base[u_axis] = initial.u_min;
            face.base[v_axis] = v_min;
            face.size[axis] = 0;
            face.size[u_axis] = initial.u_max - initial.u_min + 1;
            face.size[v_axis] = v_max - v_min + 1;
            face.material_neg = row.key.material_neg;
            face.material_pos = row.key.material_pos;
            result.push_back(face);
        }
    }

    return result;
}

} // namespace

bool ogt_voxel_interfaces_build_scene(const ogt_vox_scene* scene,
                                      uint32_t frame_index,
                                      const bool transmissive[256],
                                      const uint32_t* priority_order,
                                      uint32_t priority_count,
                                      ogt_voxel_interface_set* out_set)
{
    if (!scene || !transmissive || !out_set)
        return false;
    out_set->face_count = 0;
    out_set->faces = nullptr;

    // resolve the high-to-low instance priority. explicit entries come first,
    // any unlisted instance follows in ascending scene order.
    std::vector<uint32_t> ordered_instances;
    ordered_instances.reserve(scene->num_instances);
    std::vector<bool> listed(scene->num_instances, false);

    if (priority_order && priority_count)
    {
        for (uint32_t i = 0; i < priority_count; ++i)
        {
            uint32_t instance_index = priority_order[i];
            if (instance_index >= scene->num_instances || listed[instance_index])
                continue;
            listed[instance_index] = true;
            ordered_instances.push_back(instance_index);
        }
    }
    for (uint32_t i = 0; i < scene->num_instances; ++i)
    {
        if (!listed[i])
            ordered_instances.push_back(i);
    }

    // rasterize every visible instance into the sparse world grid.
    std::unordered_map<CellKey, uint8_t, CellKeyHash> world_voxels;

    for (uint32_t instance_index : ordered_instances)
    {
        const ogt_vox_instance* instance = &scene->instances[instance_index];
        if (!is_instance_visible(scene, instance))
            continue;

        uint32_t model_index = ogt_vox_sample_instance_model(instance, frame_index);
        if (model_index >= scene->num_models)
            return false;
        const ogt_vox_model* model = scene->models[model_index];
        if (!model)
            return false;

        ogt_vox_transform world_transform =
            ogt_vox_sample_instance_transform_global(instance, frame_index, scene);
        IntTransform transform = decode_integer_transform(world_transform);
        if (!transform.valid)
            return false;

        const int32_t pivot[3] = {
            (int32_t)(model->size_x / 2),
            (int32_t)(model->size_y / 2),
            (int32_t)(model->size_z / 2)
        };

        for (uint32_t lz = 0; lz < model->size_z; ++lz)
        {
            for (uint32_t ly = 0; ly < model->size_y; ++ly)
            {
                for (uint32_t lx = 0; lx < model->size_x; ++lx)
                {
                    uint8_t color_index =
                        model->voxel_data[lx + ly * model->size_x + lz * model->size_x * model->size_y];
                    if (color_index == 0)
                        continue;

                    // local cell [i, i+1) is first expressed relative to the
                    // model pivot, then moved into world space.
                    const int32_t local[3] = { (int32_t)lx, (int32_t)ly, (int32_t)lz };
                    int32_t pivot_relative[3];
                    int32_t world_corner[3];
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        int local_axis = transform.perm[axis];
                        pivot_relative[axis] = local[local_axis] - pivot[local_axis];
                        world_corner[axis] =
                            transform.sign[axis] * pivot_relative[axis] + transform.translation[axis];
                    }

                    // after a flip the transformed corner is the upper corner;
                    // the integer lower corner is always min(lo, hi) of the
                    // mapped cell, never the old lower corner reused as-is.
                    CellKey cell;
                    cell.x = world_corner[0] + (transform.sign[0] < 0 ? -1 : 0);
                    cell.y = world_corner[1] + (transform.sign[1] < 0 ? -1 : 0);
                    cell.z = world_corner[2] + (transform.sign[2] < 0 ? -1 : 0);

                    auto existing = world_voxels.find(cell);
                    if (existing == world_voxels.end())
                        world_voxels.emplace(cell, color_index);
                    // an occupied cell keeps the first (highest priority)
                    // non-empty voxel, later instances never overwrite it.
                }
            }
        }
    }

    // emit one canonical unit interface per material transition. every
    // occupied cell is checked on both sides along each axis; the canonical
    // record always stores the material on the negative side first.
    std::unordered_set<InterfaceKey, InterfaceKeyHash> unit_faces;

    for (const auto& entry : world_voxels)
    {
        const CellKey& cell = entry.first;
        const int32_t cell_coord[3] = { cell.x, cell.y, cell.z };

        for (int axis = 0; axis < 3; ++axis)
        {
            for (int direction = -1; direction <= 1; direction += 2)
            {
                CellKey neighbor = cell;
                if (axis == 0) neighbor.x += direction;
                if (axis == 1) neighbor.y += direction;
                if (axis == 2) neighbor.z += direction;

                auto neighbor_it = world_voxels.find(neighbor);
                uint8_t neighbor_material =
                    (neighbor_it == world_voxels.end()) ? 0 : neighbor_it->second;

                uint8_t material_neg;
                uint8_t material_pos;
                int32_t plane;
                if (direction < 0)
                {
                    // interface between neighbor (negative side) and this cell
                    material_neg = neighbor_material;
                    material_pos = entry.second;
                    plane = cell_coord[axis];
                }
                else
                {
                    // interface between this cell (negative side) and neighbor
                    material_neg = entry.second;
                    material_pos = neighbor_material;
                    plane = cell_coord[axis] + 1;
                }

                // same material on both sides: no interface.
                if (material_neg == material_pos)
                    continue;

                const bool neg_transmissive =
                    (material_neg == 0) || transmissive[material_neg];
                const bool pos_transmissive =
                    (material_pos == 0) || transmissive[material_pos];

                // two fully opaque materials never form a refraction interface.
                if (!neg_transmissive && !pos_transmissive)
                    continue;

                const int u_axis = (axis + 1) % 3;
                const int v_axis = (axis + 2) % 3;

                InterfaceKey key;
                key.axis = axis;
                key.p = plane;
                key.a = cell_coord[u_axis];
                key.b = cell_coord[v_axis];
                key.material_neg = material_neg;
                key.material_pos = material_pos;
                unit_faces.insert(key);
            }
        }
    }

    // merge coplanar unit interfaces, preserving every turn and junction.
    std::vector<ogt_voxel_interface_face> all_faces;
    for (int axis = 0; axis < 3; ++axis)
    {
        std::vector<ogt_voxel_interface_face> axis_faces = merge_interfaces(axis, unit_faces);
        all_faces.insert(all_faces.end(), axis_faces.begin(), axis_faces.end());
    }

    if (all_faces.empty())
        return true;

    ogt_voxel_interface_face* faces =
        (ogt_voxel_interface_face*)malloc(sizeof(ogt_voxel_interface_face) * all_faces.size());
    if (!faces)
        return false;
    memcpy(faces, all_faces.data(), sizeof(ogt_voxel_interface_face) * all_faces.size());

    out_set->faces = faces;
    out_set->face_count = (uint32_t)all_faces.size();
    return true;
}

void ogt_voxel_interfaces_destroy(ogt_voxel_interface_set* set)
{
    if (!set)
        return;
    if (set->faces)
        free(set->faces);
    set->faces = nullptr;
    set->face_count = 0;
}
