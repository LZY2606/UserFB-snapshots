/*
    ogt_voxel_interfaces - scene-wide, directed material interface extraction
    for paletted .vox scenes. MIT licensed.

    Unlike the per-model triangle meshers in ogt_voxel_meshify.h, this entry
    point works on a whole scene at a single animation frame:

      1. every visible instance is sampled with the ogt_vox scene sampling
         functions to obtain its model and its world transform,
      2. the model voxels are moved into a single sparse world voxel grid,
         resolving overlaps with a caller supplied instance priority,
      3. the occupied world cells are turned into one directed unit interface
         per material transition and coplanar transitions with identical
         materials and orientation are merged into rectangle quads.

    The result is a single, non-duplicated set of interfaces intended for
    refraction / transmission shading. Transmissive materials are determined
    exclusively by a caller supplied lookup table -- palette alpha, MATL trans
    values and material types are never consulted.
*/
#ifndef OGT_VOXEL_INTERFACES_H__
#define OGT_VOXEL_INTERFACES_H__

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// ogt_vox.h is an unguarded single-header library and may already have been
// included (with OGT_VOX_IMPLEMENTATION) by the consumer, so only forward
// declare the scene type here. the implementation file includes ogt_vox.h.
struct ogt_vox_scene;

#ifdef __cplusplus
extern "C" {
#endif

// a rectangular material interface quad on the integer world voxel grid.
//
// every interface is recorded canonically: it points along the positive
// direction of `axis`, material_neg is the material on the negative side of
// the plane and material_pos the material on the positive side. sampling the
// same interface from the opposite direction simply swaps material_neg and
// material_pos.
//
//   axis         : world axis of the interface normal (0=x, 1=y, 2=z)
//   base[3]      : integer lower corner of the quad. base[axis] is the plane
//                  coordinate; the other two entries are the lower bounds of
//                  the rectangle on the plane.
//   size[3]      : extent of the rectangle along each axis; size[axis] is
//                  always 0, the tangential extents are always >= 1.
//   material_neg : palette index on the negative side, 0 means fixed air
//   material_pos : palette index on the positive side, 0 means fixed air
typedef struct ogt_voxel_interface_face
{
    int32_t axis;
    int32_t base[3];
    int32_t size[3];
    uint8_t material_neg;
    uint8_t material_pos;
} ogt_voxel_interface_face;

// the set of directed interfaces extracted for one scene frame.
// release with ogt_voxel_interfaces_destroy().
typedef struct ogt_voxel_interface_set
{
    uint32_t                  face_count;
    ogt_voxel_interface_face* faces;
} ogt_voxel_interface_set;

// Builds the directed material interface set for a scene at one frame.
//
//   scene          : scene to sample. instance models and world transforms are
//                    obtained through ogt_vox_sample_instance_model() and
//                    ogt_vox_sample_instance_transform_global().
//   frame_index    : animation frame to sample.
//   transmissive   : caller owned 256-entry table; transmissive[c] is true when
//                    palette color c is transmissive. this table is the sole
//                    source of transmissivity; palette alpha, MATL trans and
//                    material types are ignored. index 0 is always fixed air.
//   priority_order : instance indices ordered from highest to lowest priority.
//                    when visible instances occupy the same world cell, the
//                    first non-empty voxel wins. may be null, in which case
//                    ascending scene instance order is used. a partial list is
//                    completed with any unlisted instances in ascending order.
//   priority_count : number of entries in priority_order.
//   out_set        : required output; on success holds the extracted faces.
//
// only integer translations combined with axis permutations and axis flips
// are supported. returns false (without touching *out_set) on null arguments
// or when a visible instance uses a transform outside that support.
bool ogt_voxel_interfaces_build_scene(const ogt_vox_scene* scene,
                                      uint32_t frame_index,
                                      const bool transmissive[256],
                                      const uint32_t* priority_order,
                                      uint32_t priority_count,
                                      ogt_voxel_interface_set* out_set);

// releases an interface set previously returned by ogt_voxel_interfaces_build_scene.
void ogt_voxel_interfaces_destroy(ogt_voxel_interface_set* set);

#ifdef __cplusplus
}
#endif

#endif // OGT_VOXEL_INTERFACES_H__
