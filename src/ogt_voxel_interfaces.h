/*
    Scene-level voxel material interface extraction.

    This module builds a SINGLE world voxel field from the visible instances of
    an ogt_vox_scene at a given animation frame, then extracts the directed
    material interfaces between adjacent world voxels for use by refraction /
    transmission shaders.

    Supported instance transforms are limited to integer translations, axis
    permutations and axis flips (the linear part must be a signed permutation
    matrix with entries in {0, +1, -1}); instances not matching that form are
    skipped.

    The per-model meshify API in ogt_voxel_meshify.h remains independently
    available and is not affected by this module.
*/
#ifndef OGT_VOXEL_INTERFACES_H__
#define OGT_VOXEL_INTERFACES_H__

#include <stdint.h>
// ogt_vox.h keeps its implementation section outside its include guard, so
// only pull it in when it has not already been included by the TU that owns
// OGT_VOX_IMPLEMENTATION.
#ifndef OGT_VOX_H__
#include "ogt_vox.h"
#endif

// A directed material interface quad in world integer voxel space.
//
// The quad lies on the integer plane perpendicular to `axis` at world
// coordinate `plane`. Its canonical normal points toward +axis, from the
// voxel on the negative side (world coordinate plane-1) toward the voxel on
// the positive side (world coordinate plane). Sampling the same interface
// from the opposite direction therefore simply swaps material_neg /
// material_pos. Color index 0 is fixed air.
struct ogt_interface_quad
{
    uint8_t axis;          // 0 = x, 1 = y, 2 = z; normal always points to +axis
    int32_t plane;         // world coordinate of the interface plane along `axis`
    int32_t origin[3];     // integer lower corner of the quad; origin[axis] == plane
    int32_t size[2];       // extents along the two in-plane axes, ascending axis order
    uint8_t material_neg;  // material (color index) on the -axis side; 0 == air
    uint8_t material_pos;  // material (color index) on the +axis side; 0 == air
};

struct ogt_scene_interface_params
{
    const ogt_vox_scene* scene;

    // animation frame sampled through ogt_vox_sample_instance_* functions
    uint32_t frame_index;

    // caller-owned [256] boolean table: true == transmissive material.
    // Entry 0 is ignored: color index 0 is always fixed air. Palette alpha,
    // MATL trans and material types are never consulted.
    const bool* transmissive;
    uint32_t    transmissive_count;  // must be 256

    // scene instance indices ordered from high to low priority. When several
    // instances occupy the same world cell, the first non-empty voxel from the
    // highest-priority instance wins. May be null, in which case scene
    // instance order (index 0 first) is used.
    const uint32_t* instance_order;
    uint32_t        instance_order_count;
};

// Extracts directed, plane-merged material interfaces for the scene at the
// requested frame. Returns the number of quads and writes a heap allocated
// array (free with ogt_destroy_interfaces) to *out_quads. Returns 0 and sets
// *out_quads to NULL when there are no interfaces.
uint32_t ogt_scene_extract_interfaces(const ogt_scene_interface_params* params,
                                      ogt_interface_quad** out_quads);

void ogt_destroy_interfaces(ogt_interface_quad* quads);

#endif // OGT_VOXEL_INTERFACES_H__
