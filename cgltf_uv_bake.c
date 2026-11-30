/*
 * cgltf_uv_bake - bake KHR_texture_transform into mesh TEXCOORD attributes.
 * See cgltf_uv_bake.h for the documentation of the entry points.
 */
#include "cgltf_uv_bake.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UB_MAX_GROUPS 5 /* base color, metallic-roughness, occlusion, emissive, normal */
#define UB_DEFAULT_MAX_TEXCOORDS 8
#define UB_EPSILON 1e-12f
#define UB_NONE ((cgltf_size)-1)

/* ------------------------------------------------------------------ */
/* memory helpers (always go through the data's memory options)        */
/* ------------------------------------------------------------------ */

static void* ub_alloc(cgltf_data* data, cgltf_size size)
{
	if (size == 0) size = 1;
	if (data->memory.alloc_func) return data->memory.alloc_func(data->memory.user_data, size);
	return malloc(size);
}

static void* ub_zalloc(cgltf_data* data, cgltf_size size)
{
	void* ptr = ub_alloc(data, size);
	if (ptr) memset(ptr, 0, size ? size : 1);
	return ptr;
}

static void ub_free(cgltf_data* data, void* ptr)
{
	if (!ptr) return;
	if (data->memory.free_func) data->memory.free_func(data->memory.user_data, ptr);
	else free(ptr);
}

static char* ub_strdup(cgltf_data* data, const char* s)
{
	cgltf_size n = strlen(s) + 1;
	char* out = (char*)ub_alloc(data, n);
	if (out) memcpy(out, s, n);
	return out;
}

/* ------------------------------------------------------------------ */
/* plan structures                                                     */
/* ------------------------------------------------------------------ */

typedef struct
{
	cgltf_int src_texcoord;  /* effective source TEXCOORD index */
	cgltf_float offset[2];
	cgltf_float rotation;
	cgltf_float scale[2];
	cgltf_int dst_texcoord;  /* assigned output channel */
	cgltf_bool is_normal;    /* group feeds the normal texture */
} ub_group;

typedef struct
{
	cgltf_texture_view* view;
	cgltf_size group;
} ub_view_ref;

typedef struct
{
	cgltf_bool planned;
	ub_group groups[UB_MAX_GROUPS];
	cgltf_size group_count;
	ub_view_ref views[UB_MAX_GROUPS];
	cgltf_size view_count;
	cgltf_bool bakes_normal;
	cgltf_size normal_group;
	cgltf_size base_channel; /* first new TEXCOORD index, shared by all primitives using the material */
	cgltf_size use_count;    /* number of primitives using this material */
} ub_mat;

typedef struct
{
	cgltf_size mesh_index;
	cgltf_size prim_index;
	cgltf_size mat_index;
	cgltf_bool rebuild; /* tangents are rebuilt (normal texture is baked) */
	cgltf_bool split;   /* vertices were split by handedness */
	cgltf_size in_vcount;
	cgltf_size corner_count;
	cgltf_size out_vcount;
	cgltf_size src_attrs_count;
	cgltf_attribute* new_attrs;    /* committed over the primitive's attributes */
	cgltf_size new_attrs_count;
	cgltf_size* attr_sections;     /* per new_attrs slot; UB_NONE keeps the existing accessor */
	cgltf_size indices_section;    /* UB_NONE keeps the existing indices */
	cgltf_size* vertex_source;     /* rebuild only: output vertex -> input vertex */
	cgltf_size* corner_source;     /* rebuild only: output corner -> input corner */
} ub_prim;

typedef struct
{
	cgltf_size offset;
	cgltf_size size;
	cgltf_component_type component_type;
	cgltf_type type;
	cgltf_size count;
} ub_section;

typedef struct
{
	cgltf_data* data;
	cgltf_size max_texcoords;

	ub_mat* mats;            /* materials_count entries */
	cgltf_bool* mesh_skinned;/* meshes_count entries */

	ub_prim* prims;
	cgltf_size prims_count;
	cgltf_size prims_capacity;

	/* binary blob with all new accessor payloads */
	unsigned char* blob;
	cgltf_size blob_size;
	cgltf_size blob_capacity;
	ub_section* sections;
	cgltf_size sections_count;
	cgltf_size sections_capacity;
	char* blob_uri;

	/* commit arrays (prepared before commit so commit itself cannot fail) */
	cgltf_accessor* new_accessors;
	cgltf_size new_accessors_count;
	cgltf_buffer_view* new_views;
	cgltf_size new_views_count;
	cgltf_buffer* new_buffers;
	cgltf_size new_buffers_count;

	cgltf_uv_bake_report* report;
} ub_plan;

/* ------------------------------------------------------------------ */
/* small vector math                                                   */
/* ------------------------------------------------------------------ */

static float ub_dot3(const float* a, const float* b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* ------------------------------------------------------------------ */
/* plan teardown                                                       */
/* ------------------------------------------------------------------ */

void cgltf_uv_bake_free(cgltf_data* data, cgltf_uv_bake_report* report)
{
	cgltf_size i;
	if (!data || !report) return;
	for (i = 0; i < report->primitives_count; ++i)
	{
		ub_free(data, report->primitives[i].vertex_source);
		ub_free(data, report->primitives[i].corner_source);
	}
	ub_free(data, report->primitives);
	ub_free(data, report);
}

static void ub_plan_free(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size i, k;
	if (plan->prims)
	{
		for (i = 0; i < plan->prims_count; ++i)
		{
			ub_prim* pp = &plan->prims[i];
			if (pp->new_attrs)
			{
				/* names of appended attributes were allocated by us; the
				 * copied slots keep names owned by the original array */
				for (k = pp->src_attrs_count; k < pp->new_attrs_count; ++k)
					ub_free(data, pp->new_attrs[k].name);
				ub_free(data, pp->new_attrs);
			}
			ub_free(data, pp->attr_sections);
			ub_free(data, pp->vertex_source);
			ub_free(data, pp->corner_source);
		}
		ub_free(data, plan->prims);
	}
	ub_free(data, plan->mats);
	ub_free(data, plan->mesh_skinned);
	ub_free(data, plan->sections);
	ub_free(data, plan->blob);
	ub_free(data, plan->blob_uri);
	ub_free(data, plan->new_accessors);
	ub_free(data, plan->new_views);
	ub_free(data, plan->new_buffers);
	if (plan->report) cgltf_uv_bake_free(data, plan->report);
	memset(plan, 0, sizeof(*plan));
	plan->data = data;
}

/* ------------------------------------------------------------------ */
/* blob / section builder                                              */
/* ------------------------------------------------------------------ */

static cgltf_size ub_plan_add_section(ub_plan* plan, const void* src, cgltf_size size,
	cgltf_component_type component_type, cgltf_type type, cgltf_size count)
{
	cgltf_data* data = plan->data;
	cgltf_size aligned = (plan->blob_size + 3) & ~(cgltf_size)3;
	cgltf_size need = aligned + size;
	ub_section* sec;

	if (need > plan->blob_capacity)
	{
		cgltf_size cap = plan->blob_capacity ? plan->blob_capacity * 2 : 256;
		unsigned char* nb;
		while (cap < need) cap *= 2;
		nb = (unsigned char*)ub_alloc(data, cap);
		if (!nb) return UB_NONE;
		if (plan->blob) memcpy(nb, plan->blob, plan->blob_size);
		ub_free(data, plan->blob);
		plan->blob = nb;
		plan->blob_capacity = cap;
	}
	if (plan->sections_count == plan->sections_capacity)
	{
		cgltf_size cap = plan->sections_capacity ? plan->sections_capacity * 2 : 16;
		ub_section* ns = (ub_section*)ub_alloc(data, cap * sizeof(ub_section));
		if (!ns) return UB_NONE;
		if (plan->sections) memcpy(ns, plan->sections, plan->sections_count * sizeof(ub_section));
		ub_free(data, plan->sections);
		plan->sections = ns;
		plan->sections_capacity = cap;
	}

	memset(plan->blob + plan->blob_size, 0, aligned - plan->blob_size);
	if (size) memcpy(plan->blob + aligned, src, size);
	plan->blob_size = need;

	sec = &plan->sections[plan->sections_count];
	sec->offset = aligned;
	sec->size = size;
	sec->component_type = component_type;
	sec->type = type;
	sec->count = count;
	return plan->sections_count++;
}

/* ------------------------------------------------------------------ */
/* material planning                                                   */
/* ------------------------------------------------------------------ */

static cgltf_bool ub_transform_matches(const ub_group* g, const cgltf_texture_transform* t, cgltf_int eff)
{
	return g->src_texcoord == eff
		&& g->offset[0] == t->offset[0] && g->offset[1] == t->offset[1]
		&& g->rotation == t->rotation
		&& g->scale[0] == t->scale[0] && g->scale[1] == t->scale[1];
}

static cgltf_uv_bake_status ub_mat_add_view(ub_mat* mat, cgltf_texture_view* view, cgltf_bool is_normal)
{
	cgltf_int eff;
	cgltf_size i;
	if (!view->texture || !view->has_transform)
		return cgltf_uv_bake_status_success;
	eff = view->transform.has_texcoord ? view->transform.texcoord : view->texcoord;
	if (eff < 0)
		return cgltf_uv_bake_status_invalid_input;
	for (i = 0; i < mat->group_count; ++i)
		if (ub_transform_matches(&mat->groups[i], &view->transform, eff))
			break;
	if (i == mat->group_count)
	{
		ub_group* g;
		if (mat->group_count == UB_MAX_GROUPS)
			return cgltf_uv_bake_status_invalid_input; /* unreachable: at most 5 views */
		g = &mat->groups[i];
		g->src_texcoord = eff;
		g->offset[0] = view->transform.offset[0];
		g->offset[1] = view->transform.offset[1];
		g->rotation = view->transform.rotation;
		g->scale[0] = view->transform.scale[0];
		g->scale[1] = view->transform.scale[1];
		g->dst_texcoord = -1;
		g->is_normal = 0;
		mat->group_count++;
	}
	if (is_normal)
	{
		mat->groups[i].is_normal = 1;
		mat->bakes_normal = 1;
		mat->normal_group = i;
	}
	mat->views[mat->view_count].view = view;
	mat->views[mat->view_count].group = i;
	mat->view_count++;
	return cgltf_uv_bake_status_success;
}

static cgltf_uv_bake_status ub_collect_materials(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size i;
	for (i = 0; i < data->materials_count; ++i)
	{
		cgltf_material* m = &data->materials[i];
		ub_mat* mat = &plan->mats[i];
		cgltf_uv_bake_status st;
		if (m->has_pbr_metallic_roughness)
		{
			st = ub_mat_add_view(mat, &m->pbr_metallic_roughness.base_color_texture, 0);
			if (st) return st;
			st = ub_mat_add_view(mat, &m->pbr_metallic_roughness.metallic_roughness_texture, 0);
			if (st) return st;
		}
		st = ub_mat_add_view(mat, &m->occlusion_texture, 0);
		if (st) return st;
		st = ub_mat_add_view(mat, &m->emissive_texture, 0);
		if (st) return st;
		st = ub_mat_add_view(mat, &m->normal_texture, 1);
		if (st) return st;
		mat->planned = mat->group_count > 0;
	}
	return cgltf_uv_bake_status_success;
}

/* ------------------------------------------------------------------ */
/* primitive collection and validation                                 */
/* ------------------------------------------------------------------ */

static cgltf_uv_bake_status ub_collect_prims(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size mi, pi, k;

	for (mi = 0; mi < data->nodes_count; ++mi)
	{
		const cgltf_node* node = &data->nodes[mi];
		if (node->mesh && node->skin && node->mesh >= data->meshes && node->mesh < data->meshes + data->meshes_count)
			plan->mesh_skinned[node->mesh - data->meshes] = 1;
	}

	for (mi = 0; mi < data->meshes_count; ++mi)
	{
		for (pi = 0; pi < data->meshes[mi].primitives_count; ++pi)
		{
			cgltf_primitive* prim = &data->meshes[mi].primitives[pi];
			ub_mat* mat;
			ub_prim* pp;
			cgltf_size mat_index, max_tex = 0, n, gi;
			cgltf_bool has_pos = 0, has_nrm = 0;

			if (!prim->material)
				continue;
			if (prim->material < data->materials || prim->material >= data->materials + data->materials_count)
				return cgltf_uv_bake_status_invalid_input;
			mat_index = (cgltf_size)(prim->material - data->materials);
			mat = &plan->mats[mat_index];
			if (!mat->planned)
				continue;

			/* first version supports unskinned triangle meshes without morph targets only */
			if (prim->type != cgltf_primitive_type_triangles)
				return cgltf_uv_bake_status_unsupported;
			if (prim->targets_count != 0)
				return cgltf_uv_bake_status_unsupported;
			if (plan->mesh_skinned[mi])
				return cgltf_uv_bake_status_unsupported;
			if (prim->has_draco_mesh_compression)
				return cgltf_uv_bake_status_unsupported;
			if (prim->attributes_count == 0)
				return cgltf_uv_bake_status_invalid_input;

			n = prim->attributes[0].data ? prim->attributes[0].data->count : 0;
			if (n == 0)
				return cgltf_uv_bake_status_invalid_input;

			for (k = 0; k < prim->attributes_count; ++k)
			{
				cgltf_attribute* attr = &prim->attributes[k];
				if (!attr->data || attr->data->count != n)
					return cgltf_uv_bake_status_invalid_input;
				if (attr->type == cgltf_attribute_type_joints || attr->type == cgltf_attribute_type_weights)
					return cgltf_uv_bake_status_unsupported;
				if (attr->type == cgltf_attribute_type_position)
					has_pos = 1;
				if (attr->type == cgltf_attribute_type_normal)
					has_nrm = 1;
				if (attr->type == cgltf_attribute_type_texcoord)
				{
					if (attr->index < 0)
						return cgltf_uv_bake_status_invalid_input;
					if ((cgltf_size)(attr->index + 1) > max_tex)
						max_tex = (cgltf_size)(attr->index + 1);
				}
			}

			if (mat->bakes_normal && (!has_pos || !has_nrm))
				return cgltf_uv_bake_status_invalid_input;

			for (gi = 0; gi < mat->group_count; ++gi)
			{
				const cgltf_accessor* acc = cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, mat->groups[gi].src_texcoord);
				if (!acc || acc->type != cgltf_type_vec2 || acc->count != n)
					return cgltf_uv_bake_status_invalid_input;
			}

			if (max_tex > mat->base_channel)
				mat->base_channel = max_tex;
			mat->use_count++;

			if (plan->prims_count == plan->prims_capacity)
			{
				cgltf_size cap = plan->prims_capacity ? plan->prims_capacity * 2 : 8;
				ub_prim* np = (ub_prim*)ub_alloc(data, cap * sizeof(ub_prim));
				if (!np) return cgltf_uv_bake_status_out_of_memory;
				if (plan->prims) memcpy(np, plan->prims, plan->prims_count * sizeof(ub_prim));
				ub_free(data, plan->prims);
				plan->prims = np;
				plan->prims_capacity = cap;
			}
			pp = &plan->prims[plan->prims_count++];
			memset(pp, 0, sizeof(*pp));
			pp->mesh_index = mi;
			pp->prim_index = pi;
			pp->mat_index = mat_index;
			pp->rebuild = mat->bakes_normal;
			pp->in_vcount = n;
			pp->indices_section = UB_NONE;
		}
	}
	return cgltf_uv_bake_status_success;
}

/* ------------------------------------------------------------------ */
/* per-primitive computation                                           */
/* ------------------------------------------------------------------ */

static cgltf_uv_bake_status ub_compute_prim(ub_plan* plan, ub_prim* pp)
{
	cgltf_data* data = plan->data;
	cgltf_primitive* prim = &data->meshes[pp->mesh_index].primitives[pp->prim_index];
	ub_mat* mat = &plan->mats[pp->mat_index];
	cgltf_size n = pp->in_vcount;
	cgltf_size gi, k, c, v, i;
	cgltf_size old_count, slot;
	cgltf_bool has_tangent = 0, add_tangent = 0;
	cgltf_size tangent_slot = 0;
	cgltf_uv_bake_status st = cgltf_uv_bake_status_success;

	cgltf_size* src_indices = NULL;
	float** group_uvs = NULL;
	float* positions = NULL;
	float* normals = NULL;
	float* t_plus = NULL;
	float* b_plus = NULL;
	float* t_minus = NULL;
	float* b_minus = NULL;
	unsigned char* used_plus = NULL;
	unsigned char* used_minus = NULL;
	unsigned char* corner_minus = NULL;
	cgltf_size* id_plus = NULL;
	cgltf_size* id_minus = NULL;
	float* tangents = NULL;
	cgltf_size* out_indices = NULL;
	cgltf_size* uv_sections = NULL;
	cgltf_size* rebuilt_sections = NULL;
	cgltf_size tangent_section = UB_NONE;

	/* transformed UVs for every bake group, at input vertices */
	group_uvs = (float**)ub_zalloc(data, mat->group_count * sizeof(float*));
	if (!group_uvs) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
	for (gi = 0; gi < mat->group_count; ++gi)
	{
		const ub_group* g = &mat->groups[gi];
		const cgltf_accessor* acc = cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, g->src_texcoord);
		float cr = cosf(g->rotation), sr = sinf(g->rotation);
		float* uvs;
		if (!acc) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }
		uvs = (float*)ub_alloc(data, n * 2 * sizeof(float));
		if (!uvs) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		/* reads floats back from UV1, normalized integer and/or sparse sources alike */
		if (cgltf_accessor_unpack_floats(acc, uvs, n * 2) != n * 2)
		{
			ub_free(data, uvs);
			st = cgltf_uv_bake_status_invalid_input;
			goto cleanup;
		}
		for (v = 0; v < n; ++v)
		{
			float u = uvs[2 * v + 0] * g->scale[0];
			float w = uvs[2 * v + 1] * g->scale[1];
			uvs[2 * v + 0] = cr * u - sr * w + g->offset[0];
			uvs[2 * v + 1] = sr * u + cr * w + g->offset[1];
		}
		group_uvs[gi] = uvs;
	}

	if (pp->rebuild)
	{
		const cgltf_accessor* pos_acc = cgltf_find_accessor(prim, cgltf_attribute_type_position, 0);
		const cgltf_accessor* nrm_acc = cgltf_find_accessor(prim, cgltf_attribute_type_normal, 0);
		const float* nuv;
		cgltf_size out;

		if (!pos_acc || pos_acc->type != cgltf_type_vec3 || pos_acc->count != n) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }
		if (!nrm_acc || nrm_acc->type != cgltf_type_vec3 || nrm_acc->count != n) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }

		positions = (float*)ub_alloc(data, n * 3 * sizeof(float));
		normals = (float*)ub_alloc(data, n * 3 * sizeof(float));
		if (!positions || !normals) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		if (cgltf_accessor_unpack_floats(pos_acc, positions, n * 3) != n * 3) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }
		if (cgltf_accessor_unpack_floats(nrm_acc, normals, n * 3) != n * 3) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }
		for (v = 0; v < n; ++v)
		{
			if (ub_dot3(normals + 3 * v, normals + 3 * v) <= UB_EPSILON)
			{
				st = cgltf_uv_bake_status_invalid_input; /* degenerate input normal */
				goto cleanup;
			}
		}

		pp->corner_count = prim->indices ? prim->indices->count : n;
		if (pp->corner_count == 0 || pp->corner_count % 3 != 0) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; }
		src_indices = (cgltf_size*)ub_alloc(data, pp->corner_count * sizeof(cgltf_size));
		if (!src_indices) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		if (prim->indices)
		{
			for (c = 0; c < pp->corner_count; ++c)
			{
				cgltf_size idx = cgltf_accessor_read_index(prim->indices, c);
				if (idx >= n) { st = cgltf_uv_bake_status_invalid_input; goto cleanup; } /* dangling index */
				src_indices[c] = idx;
			}
		}
		else
		{
			for (c = 0; c < pp->corner_count; ++c)
				src_indices[c] = c;
		}

		nuv = group_uvs[mat->normal_group];

		t_plus = (float*)ub_zalloc(data, n * 3 * sizeof(float));
		b_plus = (float*)ub_zalloc(data, n * 3 * sizeof(float));
		t_minus = (float*)ub_zalloc(data, n * 3 * sizeof(float));
		b_minus = (float*)ub_zalloc(data, n * 3 * sizeof(float));
		used_plus = (unsigned char*)ub_zalloc(data, n);
		used_minus = (unsigned char*)ub_zalloc(data, n);
		corner_minus = (unsigned char*)ub_zalloc(data, pp->corner_count);
		id_plus = (cgltf_size*)ub_alloc(data, n * sizeof(cgltf_size));
		id_minus = (cgltf_size*)ub_alloc(data, n * sizeof(cgltf_size));
		if (!t_plus || !b_plus || !t_minus || !b_minus || !used_plus || !used_minus || !corner_minus || !id_plus || !id_minus)
		{
			st = cgltf_uv_bake_status_out_of_memory;
			goto cleanup;
		}

		/* per-triangle tangent frames from the baked normal-map UVs, accumulated
		 * per (input vertex, handedness) slot */
		for (c = 0; c < pp->corner_count; c += 3)
		{
			cgltf_size v0 = src_indices[c + 0], v1 = src_indices[c + 1], v2 = src_indices[c + 2];
			const float* p0 = positions + 3 * v0;
			const float* p1 = positions + 3 * v1;
			const float* p2 = positions + 3 * v2;
			float e1[3], e2[3], du1[2], du2[2], det, tt[3], bb[3];
			e1[0] = p1[0] - p0[0]; e1[1] = p1[1] - p0[1]; e1[2] = p1[2] - p0[2];
			e2[0] = p2[0] - p0[0]; e2[1] = p2[1] - p0[1]; e2[2] = p2[2] - p0[2];
			du1[0] = nuv[2 * v1 + 0] - nuv[2 * v0 + 0]; du1[1] = nuv[2 * v1 + 1] - nuv[2 * v0 + 1];
			du2[0] = nuv[2 * v2 + 0] - nuv[2 * v0 + 0]; du2[1] = nuv[2 * v2 + 1] - nuv[2 * v0 + 1];
			det = du1[0] * du2[1] - du1[1] * du2[0];
			if (fabsf(det) <= UB_EPSILON)
			{
				st = cgltf_uv_bake_status_invalid_input; /* degenerate normal texture coordinates */
				goto cleanup;
			}
			for (k = 0; k < 3; ++k)
			{
				tt[k] = (e1[k] * du2[1] - e2[k] * du1[1]) / det;
				bb[k] = (e2[k] * du1[0] - e1[k] * du2[0]) / det;
			}
			for (k = 0; k < 3; ++k)
			{
				cgltf_size cv = src_indices[c + k];
				const float* nv = normals + 3 * cv;
				float cx = nv[1] * tt[2] - nv[2] * tt[1];
				float cy = nv[2] * tt[0] - nv[0] * tt[2];
				float cz = nv[0] * tt[1] - nv[1] * tt[0];
				float s = cx * bb[0] + cy * bb[1] + cz * bb[2];
				if (s < 0)
				{
					t_minus[3 * cv + 0] += tt[0]; t_minus[3 * cv + 1] += tt[1]; t_minus[3 * cv + 2] += tt[2];
					b_minus[3 * cv + 0] += bb[0]; b_minus[3 * cv + 1] += bb[1]; b_minus[3 * cv + 2] += bb[2];
					used_minus[cv] = 1;
					corner_minus[c + k] = 1;
				}
				else
				{
					t_plus[3 * cv + 0] += tt[0]; t_plus[3 * cv + 1] += tt[1]; t_plus[3 * cv + 2] += tt[2];
					b_plus[3 * cv + 0] += bb[0]; b_plus[3 * cv + 1] += bb[1]; b_plus[3 * cv + 2] += bb[2];
					used_plus[cv] = 1;
				}
			}
		}

		/* one output vertex per (input vertex, handedness) group; unreferenced
		 * input vertices keep one default copy */
		out = 0;
		for (v = 0; v < n; ++v)
		{
			id_plus[v] = UB_NONE;
			id_minus[v] = UB_NONE;
			if (used_plus[v] || !used_minus[v])
				id_plus[v] = out++;
			if (used_minus[v])
				id_minus[v] = out++;
		}
		pp->out_vcount = out;
		pp->split = (out != n);

		pp->vertex_source = (cgltf_size*)ub_alloc(data, out * sizeof(cgltf_size));
		pp->corner_source = (cgltf_size*)ub_alloc(data, pp->corner_count * sizeof(cgltf_size));
		tangents = (float*)ub_alloc(data, out * 4 * sizeof(float));
		if (!pp->vertex_source || !pp->corner_source || !tangents) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }

		for (v = 0; v < n; ++v)
		{
			int slot_id;
			for (slot_id = 0; slot_id < 2; ++slot_id)
			{
				cgltf_size id = slot_id == 0 ? id_plus[v] : id_minus[v];
				const float *tacc, *bacc, *nrm;
				float nn[3], d, tx, ty, tz, l2, il, nl;
				unsigned char used;
				if (id == UB_NONE) continue;
				pp->vertex_source[id] = v;
				used = slot_id == 0 ? used_plus[v] : used_minus[v];
				if (!used)
				{
					tangents[4 * id + 0] = 1.0f; tangents[4 * id + 1] = 0.0f;
					tangents[4 * id + 2] = 0.0f; tangents[4 * id + 3] = 1.0f;
					continue;
				}
				tacc = slot_id == 0 ? t_plus + 3 * v : t_minus + 3 * v;
				bacc = slot_id == 0 ? b_plus + 3 * v : b_minus + 3 * v;
				nrm = normals + 3 * v;
				nl = sqrtf(ub_dot3(nrm, nrm));
				nn[0] = nrm[0] / nl; nn[1] = nrm[1] / nl; nn[2] = nrm[2] / nl;
				d = ub_dot3(nn, tacc);
				tx = tacc[0] - nn[0] * d;
				ty = tacc[1] - nn[1] * d;
				tz = tacc[2] - nn[2] * d;
				l2 = tx * tx + ty * ty + tz * tz;
				if (l2 <= UB_EPSILON)
				{
					st = cgltf_uv_bake_status_invalid_input; /* degenerate tangent frame */
					goto cleanup;
				}
				il = 1.0f / sqrtf(l2);
				tangents[4 * id + 0] = tx * il;
				tangents[4 * id + 1] = ty * il;
				tangents[4 * id + 2] = tz * il;
				tangents[4 * id + 3] = slot_id == 0 ? 1.0f : -1.0f;
				(void)bacc;
			}
		}
		for (c = 0; c < pp->corner_count; ++c)
			pp->corner_source[c] = c;

		if (pp->split)
		{
			out_indices = (cgltf_size*)ub_alloc(data, pp->corner_count * sizeof(cgltf_size));
			if (!out_indices) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
			for (c = 0; c < pp->corner_count; ++c)
			{
				cgltf_size sv = src_indices[c];
				out_indices[c] = corner_minus[c] ? id_minus[sv] : id_plus[sv];
			}
		}
	}
	else
	{
		pp->out_vcount = n;
	}

	/* emit the baked UV channels */
	uv_sections = (cgltf_size*)ub_alloc(data, mat->group_count * sizeof(cgltf_size));
	if (!uv_sections) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
	for (gi = 0; gi < mat->group_count; ++gi)
	{
		cgltf_size sec;
		if (pp->split)
		{
			float* gathered = (float*)ub_alloc(data, pp->out_vcount * 2 * sizeof(float));
			if (!gathered) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
			for (i = 0; i < pp->out_vcount; ++i)
			{
				cgltf_size sv = pp->vertex_source[i];
				gathered[2 * i + 0] = group_uvs[gi][2 * sv + 0];
				gathered[2 * i + 1] = group_uvs[gi][2 * sv + 1];
			}
			sec = ub_plan_add_section(plan, gathered, pp->out_vcount * 2 * sizeof(float),
				cgltf_component_type_r_32f, cgltf_type_vec2, pp->out_vcount);
			ub_free(data, gathered);
		}
		else
		{
			sec = ub_plan_add_section(plan, group_uvs[gi], n * 2 * sizeof(float),
				cgltf_component_type_r_32f, cgltf_type_vec2, n);
		}
		if (sec == UB_NONE) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		uv_sections[gi] = sec;
	}

	if (pp->rebuild)
	{
		tangent_section = ub_plan_add_section(plan, tangents, pp->out_vcount * 4 * sizeof(float),
			cgltf_component_type_r_32f, cgltf_type_vec4, pp->out_vcount);
		if (tangent_section == UB_NONE) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }

		if (pp->split)
		{
			/* every other per-vertex attribute is copied onto the split vertices */
			rebuilt_sections = (cgltf_size*)ub_alloc(data, prim->attributes_count * sizeof(cgltf_size));
			if (!rebuilt_sections) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
			for (k = 0; k < prim->attributes_count; ++k)
			{
				cgltf_attribute* attr = &prim->attributes[k];
				cgltf_size comps, got;
				float *tmp, *gathered;
				if (attr->type == cgltf_attribute_type_tangent)
				{
					rebuilt_sections[k] = tangent_section;
					continue;
				}
				comps = cgltf_num_components(attr->data->type);
				tmp = (float*)ub_alloc(data, n * comps * sizeof(float));
				gathered = (float*)ub_alloc(data, pp->out_vcount * comps * sizeof(float));
				if (!tmp || !gathered)
				{
					ub_free(data, tmp);
					ub_free(data, gathered);
					st = cgltf_uv_bake_status_out_of_memory;
					goto cleanup;
				}
				got = cgltf_accessor_unpack_floats(attr->data, tmp, n * comps);
				if (got != n * comps)
				{
					ub_free(data, tmp);
					ub_free(data, gathered);
					st = cgltf_uv_bake_status_invalid_input;
					goto cleanup;
				}
				for (i = 0; i < pp->out_vcount; ++i)
					memcpy(gathered + i * comps, tmp + pp->vertex_source[i] * comps, comps * sizeof(float));
				rebuilt_sections[k] = ub_plan_add_section(plan, gathered, pp->out_vcount * comps * sizeof(float),
					cgltf_component_type_r_32f, attr->data->type, pp->out_vcount);
				ub_free(data, tmp);
				ub_free(data, gathered);
				if (rebuilt_sections[k] == UB_NONE) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
			}

			/* new index buffer mapping output corners to output vertices */
			{
				unsigned int* ui = (unsigned int*)ub_alloc(data, pp->corner_count * sizeof(unsigned int));
				if (!ui) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
				for (c = 0; c < pp->corner_count; ++c)
					ui[c] = (unsigned int)out_indices[c];
				pp->indices_section = ub_plan_add_section(plan, ui, pp->corner_count * sizeof(unsigned int),
					cgltf_component_type_r_32u, cgltf_type_scalar, pp->corner_count);
				ub_free(data, ui);
				if (pp->indices_section == UB_NONE) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
			}
		}
	}

	/* assemble the new attribute array */
	old_count = prim->attributes_count;
	for (k = 0; k < old_count; ++k)
	{
		if (prim->attributes[k].type == cgltf_attribute_type_tangent)
		{
			has_tangent = 1;
			tangent_slot = k;
		}
	}
	add_tangent = pp->rebuild && !has_tangent;

	pp->src_attrs_count = old_count;
	pp->new_attrs_count = old_count + mat->group_count + (add_tangent ? 1 : 0);
	pp->new_attrs = (cgltf_attribute*)ub_zalloc(data, pp->new_attrs_count * sizeof(cgltf_attribute));
	pp->attr_sections = (cgltf_size*)ub_alloc(data, pp->new_attrs_count * sizeof(cgltf_size));
	if (!pp->new_attrs || !pp->attr_sections) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
	memcpy(pp->new_attrs, prim->attributes, old_count * sizeof(cgltf_attribute));
	for (k = 0; k < pp->new_attrs_count; ++k)
		pp->attr_sections[k] = UB_NONE;

	if (pp->rebuild)
	{
		if (pp->split)
		{
			for (k = 0; k < old_count; ++k)
				pp->attr_sections[k] = rebuilt_sections[k];
		}
		else if (has_tangent)
		{
			pp->attr_sections[tangent_slot] = tangent_section;
		}
	}

	slot = old_count;
	if (add_tangent)
	{
		cgltf_attribute* attr = &pp->new_attrs[slot];
		attr->name = ub_strdup(data, "TANGENT");
		if (!attr->name) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		attr->type = cgltf_attribute_type_tangent;
		attr->index = 0;
		attr->data = NULL;
		pp->attr_sections[slot] = tangent_section;
		slot++;
	}
	for (gi = 0; gi < mat->group_count; ++gi)
	{
		cgltf_attribute* attr = &pp->new_attrs[slot];
		char name[32];
		snprintf(name, sizeof(name), "TEXCOORD_%d", (int)mat->groups[gi].dst_texcoord);
		attr->name = ub_strdup(data, name);
		if (!attr->name) { st = cgltf_uv_bake_status_out_of_memory; goto cleanup; }
		attr->type = cgltf_attribute_type_texcoord;
		attr->index = mat->groups[gi].dst_texcoord;
		attr->data = NULL;
		pp->attr_sections[slot] = uv_sections[gi];
		slot++;
	}

cleanup:
	ub_free(data, src_indices);
	if (group_uvs)
	{
		for (gi = 0; gi < mat->group_count; ++gi)
			ub_free(data, group_uvs[gi]);
		ub_free(data, group_uvs);
	}
	ub_free(data, positions);
	ub_free(data, normals);
	ub_free(data, t_plus);
	ub_free(data, b_plus);
	ub_free(data, t_minus);
	ub_free(data, b_minus);
	ub_free(data, used_plus);
	ub_free(data, used_minus);
	ub_free(data, corner_minus);
	ub_free(data, id_plus);
	ub_free(data, id_minus);
	ub_free(data, tangents);
	ub_free(data, out_indices);
	ub_free(data, uv_sections);
	ub_free(data, rebuilt_sections);
	return st;
}

/* ------------------------------------------------------------------ */
/* report                                                              */
/* ------------------------------------------------------------------ */

static cgltf_uv_bake_status ub_build_report(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size i, count = 0, w = 0;
	for (i = 0; i < plan->prims_count; ++i)
		if (plan->prims[i].rebuild)
			count++;
	plan->report = (cgltf_uv_bake_report*)ub_zalloc(data, sizeof(cgltf_uv_bake_report));
	if (!plan->report) return cgltf_uv_bake_status_out_of_memory;
	plan->report->primitives_count = count;
	if (count)
	{
		plan->report->primitives = (cgltf_uv_bake_primitive_result*)ub_zalloc(data, count * sizeof(cgltf_uv_bake_primitive_result));
		if (!plan->report->primitives) return cgltf_uv_bake_status_out_of_memory;
	}
	for (i = 0; i < plan->prims_count; ++i)
	{
		ub_prim* pp = &plan->prims[i];
		cgltf_uv_bake_primitive_result* out;
		if (!pp->rebuild)
			continue;
		out = &plan->report->primitives[w++];
		out->mesh_index = pp->mesh_index;
		out->primitive_index = pp->prim_index;
		out->vertex_count = pp->out_vcount;
		out->vertex_source = pp->vertex_source;
		out->corner_count = pp->corner_count;
		out->corner_source = pp->corner_source;
		pp->vertex_source = NULL; /* ownership moves to the report */
		pp->corner_source = NULL;
	}
	return cgltf_uv_bake_status_success;
}

/* ------------------------------------------------------------------ */
/* commit preparation (still allowed to fail)                          */
/* ------------------------------------------------------------------ */

static char* ub_base64_uri(cgltf_data* data, const unsigned char* bytes, cgltf_size size)
{
	static const char prefix[] = "data:application/octet-stream;base64,";
	static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	cgltf_size plen = sizeof(prefix) - 1;
	cgltf_size elen = 4 * ((size + 2) / 3);
	char* out = (char*)ub_alloc(data, plen + elen + 1);
	char* w = out;
	cgltf_size i;
	if (!out) return NULL;
	memcpy(w, prefix, plen);
	w += plen;
	for (i = 0; i < size; i += 3)
	{
		unsigned b0 = bytes[i];
		unsigned b1 = (i + 1 < size) ? bytes[i + 1] : 0;
		unsigned b2 = (i + 2 < size) ? bytes[i + 2] : 0;
		*w++ = tab[b0 >> 2];
		*w++ = tab[((b0 & 3) << 4) | (b1 >> 4)];
		*w++ = (i + 1 < size) ? tab[((b1 & 15) << 2) | (b2 >> 6)] : '=';
		*w++ = (i + 2 < size) ? tab[b2 & 63] : '=';
	}
	*w = 0;
	return out;
}

static cgltf_uv_bake_status ub_prepare_commit(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size ns = plan->sections_count;
	cgltf_size na = data->accessors_count + ns;
	cgltf_size nv = data->buffer_views_count + ns;
	cgltf_size nb = data->buffers_count + (ns ? 1 : 0);
	cgltf_size i;

	if (ns == 0)
		return cgltf_uv_bake_status_success;

	plan->blob_uri = ub_base64_uri(data, plan->blob, plan->blob_size);
	if (!plan->blob_uri)
		return cgltf_uv_bake_status_out_of_memory;

	plan->new_accessors = (cgltf_accessor*)ub_zalloc(data, na * sizeof(cgltf_accessor));
	plan->new_views = (cgltf_buffer_view*)ub_zalloc(data, nv * sizeof(cgltf_buffer_view));
	plan->new_buffers = (cgltf_buffer*)ub_zalloc(data, nb * sizeof(cgltf_buffer));
	if (!plan->new_accessors || !plan->new_views || !plan->new_buffers)
		return cgltf_uv_bake_status_out_of_memory;
	if (data->accessors_count)
		memcpy(plan->new_accessors, data->accessors, data->accessors_count * sizeof(cgltf_accessor));
	if (data->buffer_views_count)
		memcpy(plan->new_views, data->buffer_views, data->buffer_views_count * sizeof(cgltf_buffer_view));
	if (data->buffers_count)
		memcpy(plan->new_buffers, data->buffers, data->buffers_count * sizeof(cgltf_buffer));

	for (i = 0; i < ns; ++i)
	{
		const ub_section* sec = &plan->sections[i];
		cgltf_accessor* acc = &plan->new_accessors[data->accessors_count + i];
		cgltf_buffer_view* view = &plan->new_views[data->buffer_views_count + i];
		acc->component_type = sec->component_type;
		acc->type = sec->type;
		acc->count = sec->count;
		acc->stride = cgltf_calc_size(sec->type, sec->component_type);
		view->offset = sec->offset;
		view->size = sec->size;
		view->type = (sec->component_type == cgltf_component_type_r_32u && sec->type == cgltf_type_scalar)
			? cgltf_buffer_view_type_indices : cgltf_buffer_view_type_vertices;
	}

	{
		cgltf_buffer* buf = &plan->new_buffers[data->buffers_count];
		buf->size = plan->blob_size;
		buf->uri = plan->blob_uri;
		buf->data = plan->blob;
		buf->data_free_method = cgltf_data_free_method_memory_free;
	}

	plan->new_accessors_count = na;
	plan->new_views_count = nv;
	plan->new_buffers_count = nb;
	return cgltf_uv_bake_status_success;
}

/* ------------------------------------------------------------------ */
/* commit (infallible)                                                 */
/* ------------------------------------------------------------------ */

#define UB_FIX_PTR(p, old_arr, old_count, new_arr) \
	do { \
		if ((p) != NULL && (old_arr) != NULL && (p) >= (old_arr) && (p) < (old_arr) + (old_count)) \
			(p) = (new_arr) + ((p) - (old_arr)); \
	} while (0)

static void ub_fixup_accessor_refs(cgltf_data* data, cgltf_accessor* old_arr, cgltf_size old_count, cgltf_accessor* new_arr)
{
	cgltf_size i, j, k, m;
	for (i = 0; i < data->meshes_count; ++i)
	{
		for (j = 0; j < data->meshes[i].primitives_count; ++j)
		{
			cgltf_primitive* prim = &data->meshes[i].primitives[j];
			for (k = 0; k < prim->attributes_count; ++k)
				UB_FIX_PTR(prim->attributes[k].data, old_arr, old_count, new_arr);
			UB_FIX_PTR(prim->indices, old_arr, old_count, new_arr);
			for (k = 0; k < prim->targets_count; ++k)
				for (m = 0; m < prim->targets[k].attributes_count; ++m)
					UB_FIX_PTR(prim->targets[k].attributes[m].data, old_arr, old_count, new_arr);
			if (prim->has_draco_mesh_compression)
				for (k = 0; k < prim->draco_mesh_compression.attributes_count; ++k)
					UB_FIX_PTR(prim->draco_mesh_compression.attributes[k].data, old_arr, old_count, new_arr);
		}
	}
	for (i = 0; i < data->skins_count; ++i)
		UB_FIX_PTR(data->skins[i].inverse_bind_matrices, old_arr, old_count, new_arr);
	for (i = 0; i < data->animations_count; ++i)
	{
		for (j = 0; j < data->animations[i].samplers_count; ++j)
		{
			UB_FIX_PTR(data->animations[i].samplers[j].input, old_arr, old_count, new_arr);
			UB_FIX_PTR(data->animations[i].samplers[j].output, old_arr, old_count, new_arr);
		}
	}
}

static void ub_fixup_buffer_view_refs(cgltf_data* data, cgltf_buffer_view* old_arr, cgltf_size old_count, cgltf_buffer_view* new_arr)
{
	cgltf_size i, j;
	for (i = 0; i < data->accessors_count; ++i)
	{
		UB_FIX_PTR(data->accessors[i].buffer_view, old_arr, old_count, new_arr);
		UB_FIX_PTR(data->accessors[i].sparse.indices_buffer_view, old_arr, old_count, new_arr);
		UB_FIX_PTR(data->accessors[i].sparse.values_buffer_view, old_arr, old_count, new_arr);
	}
	for (i = 0; i < data->images_count; ++i)
		UB_FIX_PTR(data->images[i].buffer_view, old_arr, old_count, new_arr);
	for (i = 0; i < data->meshes_count; ++i)
		for (j = 0; j < data->meshes[i].primitives_count; ++j)
			if (data->meshes[i].primitives[j].has_draco_mesh_compression)
				UB_FIX_PTR(data->meshes[i].primitives[j].draco_mesh_compression.buffer_view, old_arr, old_count, new_arr);
}

static void ub_fixup_buffer_refs(cgltf_data* data, cgltf_buffer* old_arr, cgltf_size old_count, cgltf_buffer* new_arr)
{
	cgltf_size i;
	for (i = 0; i < data->buffer_views_count; ++i)
	{
		UB_FIX_PTR(data->buffer_views[i].buffer, old_arr, old_count, new_arr);
		UB_FIX_PTR(data->buffer_views[i].meshopt_compression.buffer, old_arr, old_count, new_arr);
	}
}

static void ub_commit(ub_plan* plan)
{
	cgltf_data* data = plan->data;
	cgltf_size old_acount = data->accessors_count;
	cgltf_size old_vcount = data->buffer_views_count;
	cgltf_size old_bcount = data->buffers_count;
	cgltf_size ns = plan->sections_count;
	cgltf_size i, k;

	if (ns == 0)
		return;

	/* accessors: swap in the grown array and repair every accessor reference */
	ub_fixup_accessor_refs(data, data->accessors, old_acount, plan->new_accessors);
	for (i = 0; i < plan->prims_count; ++i)
	{
		ub_prim* pp = &plan->prims[i];
		for (k = 0; k < pp->new_attrs_count; ++k)
		{
			if (pp->attr_sections[k] != UB_NONE)
				pp->new_attrs[k].data = plan->new_accessors + old_acount + pp->attr_sections[k];
			else
				UB_FIX_PTR(pp->new_attrs[k].data, data->accessors, old_acount, plan->new_accessors);
		}
	}
	ub_free(data, data->accessors);
	data->accessors = plan->new_accessors;
	data->accessors_count = plan->new_accessors_count;
	plan->new_accessors = NULL;

	/* buffer views */
	ub_fixup_buffer_view_refs(data, data->buffer_views, old_vcount, plan->new_views);
	for (i = 0; i < ns; ++i)
		plan->new_views[old_vcount + i].buffer = NULL; /* linked below */
	ub_free(data, data->buffer_views);
	data->buffer_views = plan->new_views;
	data->buffer_views_count = plan->new_views_count;
	plan->new_views = NULL;
	for (i = 0; i < ns; ++i)
		data->accessors[old_acount + i].buffer_view = &data->buffer_views[old_vcount + i];

	/* buffers */
	ub_fixup_buffer_refs(data, data->buffers, old_bcount, plan->new_buffers);
	ub_free(data, data->buffers);
	data->buffers = plan->new_buffers;
	data->buffers_count = plan->new_buffers_count;
	plan->new_buffers = NULL;
	for (i = 0; i < ns; ++i)
		data->buffer_views[old_vcount + i].buffer = &data->buffers[old_bcount];
	plan->blob = NULL;    /* owned by the new buffer now */
	plan->blob_uri = NULL;

	/* primitives: swap attribute arrays and index accessors */
	for (i = 0; i < plan->prims_count; ++i)
	{
		ub_prim* pp = &plan->prims[i];
		cgltf_primitive* prim = &data->meshes[pp->mesh_index].primitives[pp->prim_index];
		ub_free(data, prim->attributes);
		prim->attributes = pp->new_attrs;
		prim->attributes_count = pp->new_attrs_count;
		pp->new_attrs = NULL;
		if (pp->indices_section != UB_NONE)
			prim->indices = &data->accessors[old_acount + pp->indices_section];
	}

	/* materials: drop the extension from every baked view */
	for (i = 0; i < data->materials_count; ++i)
	{
		ub_mat* mat = &plan->mats[i];
		if (!mat->planned || !mat->use_count)
			continue;
		for (k = 0; k < mat->view_count; ++k)
		{
			cgltf_texture_view* view = mat->views[k].view;
			view->texcoord = mat->groups[mat->views[k].group].dst_texcoord;
			view->has_transform = 0;
			memset(&view->transform, 0, sizeof(view->transform));
		}
	}
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */

cgltf_uv_bake_status cgltf_uv_bake(cgltf_data* data, const cgltf_uv_bake_options* options, cgltf_uv_bake_report** out_report)
{
	ub_plan plan;
	cgltf_uv_bake_status st;
	cgltf_size i, gi;

	if (out_report)
		*out_report = NULL;
	if (!data)
		return cgltf_uv_bake_status_invalid_input;

	memset(&plan, 0, sizeof(plan));
	plan.data = data;
	plan.max_texcoords = (options && options->max_texcoords) ? options->max_texcoords : UB_DEFAULT_MAX_TEXCOORDS;

	if (data->materials_count)
	{
		plan.mats = (ub_mat*)ub_zalloc(data, data->materials_count * sizeof(ub_mat));
		if (!plan.mats) { st = cgltf_uv_bake_status_out_of_memory; goto fail; }
	}
	if (data->meshes_count)
	{
		plan.mesh_skinned = (cgltf_bool*)ub_zalloc(data, data->meshes_count * sizeof(cgltf_bool));
		if (!plan.mesh_skinned) { st = cgltf_uv_bake_status_out_of_memory; goto fail; }
	}

	st = ub_collect_materials(&plan);
	if (st) goto fail;
	st = ub_collect_prims(&plan);
	if (st) goto fail;

	/* materials no primitive uses cannot be baked and keep their transforms */
	for (i = 0; i < data->materials_count; ++i)
	{
		ub_mat* mat = &plan.mats[i];
		if (!mat->planned || !mat->use_count)
		{
			mat->planned = 0;
			continue;
		}
		if (mat->base_channel + mat->group_count > plan.max_texcoords)
		{
			st = cgltf_uv_bake_status_budget_exceeded;
			goto fail;
		}
		for (gi = 0; gi < mat->group_count; ++gi)
			mat->groups[gi].dst_texcoord = (cgltf_int)(mat->base_channel + gi);
	}

	for (i = 0; i < plan.prims_count; ++i)
	{
		st = ub_compute_prim(&plan, &plan.prims[i]);
		if (st) goto fail;
	}

	st = ub_build_report(&plan);
	if (st) goto fail;

	st = ub_prepare_commit(&plan);
	if (st) goto fail;

	ub_commit(&plan);

	if (out_report)
		*out_report = plan.report;
	else
		cgltf_uv_bake_free(data, plan.report);
	plan.report = NULL;

	ub_plan_free(&plan);
	return cgltf_uv_bake_status_success;

fail:
	ub_plan_free(&plan);
	return st;
}
