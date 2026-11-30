/*
 * cgltf_uv_bake - bake KHR_texture_transform into mesh TEXCOORD attributes.
 *
 * Offline viewers that only read TEXCOORD attributes cannot evaluate
 * KHR_texture_transform on the material side. This entry point sits between
 * cgltf parsing (cgltf.h) and cgltf writing (cgltf_write.h): call
 * `cgltf_uv_bake` on a parsed `cgltf_data` and the coordinate transforms of
 * the core PBR texture slots (base color, metallic-roughness, occlusion,
 * emissive and normal) are folded into new TEXCOORD channels on every mesh
 * primitive that uses the material. Afterwards the texture views no longer
 * carry the extension, so the data can be written out and re-read without
 * KHR_texture_transform support.
 *
 * Semantics:
 *  - The effective source coordinates of a texture view are the ones the
 *    extension overrides (transform.texCoord when present, otherwise the
 *    view's own texCoord). Sources may live in any TEXCOORD_n channel and
 *    may be normalized integer and/or sparse accessors; they are read back
 *    as floats before the transform is applied.
 *  - Texture views of one material that share the same effective source
 *    channel and the exact same transform share a single new channel;
 *    views with different transforms get their own channels.
 *  - A material shared by several primitives (or instances) gets one
 *    consistent set of new channel indices; every primitive using it gains
 *    every new channel, so no reference is broken.
 *  - When the normal texture's coordinates change, tangents are rebuilt
 *    from the baked normal-map UVs, including mirrored handedness. Shared
 *    vertices whose corners end up in different handedness groups are
 *    split into multiple output vertices; the remaining per-vertex
 *    attributes are copied. Triangle count, corner order, winding, normals
 *    and positions are preserved. The returned report maps every output
 *    corner back to the input corner it came from.
 *  - Only unskinned triangle meshes without morph targets are supported;
 *    anything else is reported as unsupported.
 *  - On any error the whole conversion fails and the input data is left
 *    unmodified.
 *
 * Memory allocated for the report is released with `cgltf_uv_bake_free`.
 * New accessors/buffer views/buffers added to `cgltf_data` use the same
 * memory options as the parsed data and are released by `cgltf_free`.
 */
#ifndef CGLTF_UV_BAKE_H_INCLUDED__
#define CGLTF_UV_BAKE_H_INCLUDED__

#include "cgltf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgltf_uv_bake_status
{
	cgltf_uv_bake_status_success = 0,
	cgltf_uv_bake_status_unsupported,      /* a primitive that needs baking is skinned, has morph targets, or is not triangles */
	cgltf_uv_bake_status_invalid_input,    /* dangling texCoord/index reference, degenerate normals or normal-map UVs */
	cgltf_uv_bake_status_budget_exceeded,  /* a new TEXCOORD channel would exceed cgltf_uv_bake_options::max_texcoords */
	cgltf_uv_bake_status_out_of_memory
} cgltf_uv_bake_status;

typedef struct cgltf_uv_bake_options
{
	cgltf_size max_texcoords; /* maximum number of TEXCOORD channels per primitive; 0 selects the default (8) */
} cgltf_uv_bake_options;

typedef struct cgltf_uv_bake_primitive_result
{
	cgltf_size mesh_index;
	cgltf_size primitive_index;
	cgltf_size vertex_count;   /* number of output vertices */
	cgltf_size* vertex_source; /* vertex_source[i] = input vertex that output vertex i was copied from */
	cgltf_size corner_count;   /* number of output corners (== number of output indices) */
	cgltf_size* corner_source; /* corner_source[i] = input corner that output corner i originates from */
} cgltf_uv_bake_primitive_result;

typedef struct cgltf_uv_bake_report
{
	/* one entry per primitive whose tangents were rebuilt (with or without vertex splits) */
	cgltf_size primitives_count;
	cgltf_uv_bake_primitive_result* primitives;
} cgltf_uv_bake_report;

cgltf_uv_bake_status cgltf_uv_bake(cgltf_data* data, const cgltf_uv_bake_options* options, cgltf_uv_bake_report** out_report);
void cgltf_uv_bake_free(cgltf_data* data, cgltf_uv_bake_report* report);

#ifdef __cplusplus
}
#endif

#endif /* CGLTF_UV_BAKE_H_INCLUDED__ */
