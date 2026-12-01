/*
 * cgltf_uv_bake - bake KHR_texture_transform of the core PBR texture slots
 * (base color, metallic-roughness, occlusion, emissive, normal) into new
 * TEXCOORD attributes on the meshes that reference each material.
 *
 * The offline previewer only honours the TEXCOORD attribute and cannot apply
 * KHR_texture_transform on the material side. After a successful bake every
 * affected texture view points at a freshly written VEC2/FLOAT attribute whose
 * values already contain the transformed (and, for the normal texture,
 * possibly mirrored) coordinates, and the extension is removed from the view.
 *
 * Transactional design:
 *  - Phase 1 ("plan") performs every allocation and all geometry work in
 *    scratch memory. cgltf_data is not touched, so any error leaves the input
 *    exactly as it was on entry.
 *  - Phase 2 ("commit") allocates the replacement cgltf arrays up front (the
 *    last fallible step), then swaps pointers and stitches the object graph
 *    back together using index snapshots taken before the swap.
 *  - All output bytes live in one consolidated GLB-backed buffer; data->bin is
 *    repointed at it so cgltf_write_file() emits a self-contained GLB.
 *  - Materials are cloned per primitive before they are edited, so a material
 *    shared by several primitives / nodes keeps its other references intact.
 *  - A primitive is split only when the normal texture changes UV space, so
 *    tangents and the mirrored handedness can be rebuilt. Corners sharing the
 *    same (source vertex, tangent frame group) reuse one output vertex.
 *
 * First version: unskinned triangle meshes without morph targets only.
 */
#ifndef CGLTF_UV_BAKE_H_INCLUDED__
#define CGLTF_UV_BAKE_H_INCLUDED__

/* cgltf.h's implementation section lives outside its include guard, so when
 * this file is combined into a translation unit that already pulled in cgltf
 * (via cgltf_write.h, for example), re-including it would duplicate the whole
 * parser. Standalone compilation has not seen the guard yet and includes it
 * normally for the declarations. */
#ifndef CGLTF_H_INCLUDED__
#include "cgltf.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum cgltf_uv_bake_result
{
	cgltf_uv_bake_result_success = 0,
	cgltf_uv_bake_result_invalid_argument,
	cgltf_uv_bake_result_unsupported_primitive, /* skins, morph targets, non-triangles ... */
	cgltf_uv_bake_result_invalid_gltf,          /* illegal indices / missing attributes ... */
	cgltf_uv_bake_result_degenerate_geometry,   /* degenerate normals or normal-texture UVs */
	cgltf_uv_bake_result_channel_budget,        /* caller TEXCOORD budget exhausted */
	cgltf_uv_bake_result_out_of_memory,
	cgltf_uv_bake_result_data_error
} cgltf_uv_bake_result;

/* One row of the bake audit trail: output corner -> source corner. */
typedef struct cgltf_uv_bake_corner
{
	cgltf_size mesh_index;
	cgltf_size primitive_index;
	cgltf_size corner;          /* output corner index inside the primitive */
	cgltf_size source_corner;   /* primitive-local source corner index */
	cgltf_size output_vertex;   /* output vertex the corner references */
	cgltf_size source_vertex;   /* source vertex it was copied from */
} cgltf_uv_bake_corner;

typedef struct cgltf_uv_bake_report
{
	cgltf_uv_bake_corner* corners;
	cgltf_size corner_count;
} cgltf_uv_bake_report;

typedef struct cgltf_uv_bake_options
{
	/* Highest TEXCOORD set index the caller can consume (inclusive). A value
	 * <= 0 selects the built-in default (CGLTF_UV_BAKE_MAX_TEXCOORD), which
	 * keeps a zero-initialized options struct on the safe default. */
	cgltf_int max_texcoord_index;
	/* Optional audit trail. When non-NULL a report is allocated on success and
	 * must be released with cgltf_uv_bake_free_report(). */
	cgltf_uv_bake_report** report;
} cgltf_uv_bake_options;

/*
 * Rewrites data in place. On success the transformed texture views no longer
 * carry KHR_texture_transform; new accessors / buffer views / buffer bytes are
 * appended to data. On failure data is unmodified and an error code is
 * returned. Options may be NULL for default behaviour.
 */
cgltf_uv_bake_result cgltf_uv_bake(cgltf_data* data, const cgltf_uv_bake_options* options);

void cgltf_uv_bake_free_report(cgltf_uv_bake_report* report);

#ifdef __cplusplus
}
#endif

#endif /* CGLTF_UV_BAKE_H_INCLUDED__ */

/* ------------------------------------------------------------------------- */

/* Compiled standalone (the default in the build) the implementation follows
 * immediately; a translation unit that only wants the declarations defines
 * CGLTF_UV_BAKE_NO_IMPLEMENTATION before including this file. */
#ifndef CGLTF_UV_BAKE_NO_IMPLEMENTATION
#ifndef CGLTF_UV_BAKE_IMPLEMENTATION
#define CGLTF_UV_BAKE_IMPLEMENTATION
#endif
#endif

#ifdef CGLTF_UV_BAKE_IMPLEMENTATION

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CGLTF_UV_BAKE_MAX_TEXCOORD
#define CGLTF_UV_BAKE_MAX_TEXCOORD 63
#endif

typedef struct
{
	void* (*alloc_func)(void* user, cgltf_size size);
	void (*free_func)(void* user, void* ptr);
	void* user_data;
} bake_allocator;

static void* bake_default_alloc(void* user, cgltf_size size)
{
	(void)user;
	return malloc(size);
}

static void bake_default_free(void* user, void* ptr)
{
	(void)user;
	free(ptr);
}

static void* bake_alloc(bake_allocator* a, cgltf_size size)
{
	if (size == 0)
	{
		return NULL;
	}
	return a->alloc_func(a->user_data, size);
}

static char* bake_strdup(bake_allocator* a, const char* s)
{
	if (!s)
	{
		return NULL;
	}
	cgltf_size n = strlen(s) + 1;
	char* p = (char*)bake_alloc(a, n);
	if (p)
	{
		memcpy(p, s, n);
	}
	return p;
}

/* Scratch allocations. Entries whose ownership transfers to cgltf_data at
 * commit time are removed with owned_discard(); on failure every remaining
 * entry is released, leaving the input untouched. */
typedef struct bake_owned
{
	void** items;
	cgltf_size count;
	cgltf_size capacity;
	bake_allocator* allocator;
} bake_owned;

static cgltf_uv_bake_result owned_init(bake_owned* o, bake_allocator* a)
{
	memset(o, 0, sizeof(*o));
	o->allocator = a;
	o->capacity = 32;
	o->items = (void**)bake_alloc(a, o->capacity * sizeof(void*));
	return o->items ? cgltf_uv_bake_result_success : cgltf_uv_bake_result_out_of_memory;
}

static cgltf_uv_bake_result owned_add(bake_owned* o, void* ptr)
{
	if (!ptr)
	{
		return cgltf_uv_bake_result_out_of_memory;
	}
	if (o->count == o->capacity)
	{
		cgltf_size ncap = o->capacity * 2;
		void** nitems = (void**)bake_alloc(o->allocator, ncap * sizeof(void*));
		if (!nitems)
		{
			return cgltf_uv_bake_result_out_of_memory;
		}
		memcpy(nitems, o->items, o->count * sizeof(void*));
		o->allocator->free_func(o->allocator->user_data, o->items);
		o->items = nitems;
		o->capacity = ncap;
	}
	o->items[o->count++] = ptr;
	return cgltf_uv_bake_result_success;
}

static void owned_discard(bake_owned* o, void* ptr)
{
	for (cgltf_size i = 0; i < o->count; ++i)
	{
		if (o->items[i] == ptr)
		{
			o->items[i] = o->items[o->count - 1];
			--o->count;
			return;
		}
	}
}

static void owned_release_all(bake_owned* o)
{
	for (cgltf_size i = 0; i < o->count; ++i)
	{
		o->allocator->free_func(o->allocator->user_data, o->items[i]);
	}
	o->allocator->free_func(o->allocator->user_data, o->items);
}

/* Duplicate a string and track it as scratch memory; ownership transfers to
 * cgltf_data at commit via owned_discard(). */
static cgltf_uv_bake_result bake_owned_strdup(bake_owned* o, const char* s, char** out)
{
	*out = NULL;
	if (!s)
	{
		return cgltf_uv_bake_result_success;
	}
	char* p = bake_strdup(o->allocator, s);
	cgltf_uv_bake_result r = owned_add(o, p);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	*out = p;
	return cgltf_uv_bake_result_success;
}

/* Growable byte blob that backs every newly written buffer view. It is freed
 * explicitly on failure and handed to the new cgltf_buffer on success. */
typedef struct
{
	unsigned char* data;
	cgltf_size size;
	cgltf_size capacity;
} bake_blob;

static cgltf_uv_bake_result blob_append(bake_blob* blob, bake_allocator* a,
	const void* payload, cgltf_size size, cgltf_size alignment, cgltf_size* out_offset)
{
	cgltf_size aligned = (blob->size + alignment - 1) & ~(alignment - 1);
	cgltf_size need = aligned + size;
	if (need > blob->capacity)
	{
		cgltf_size cap = blob->capacity ? blob->capacity : 64;
		while (cap < need)
		{
			cap *= 2;
		}
		unsigned char* nd = (unsigned char*)bake_alloc(a, cap);
		if (!nd)
		{
			return cgltf_uv_bake_result_out_of_memory;
		}
		if (blob->size)
		{
			memcpy(nd, blob->data, blob->size);
		}
		a->free_func(a->user_data, blob->data);
		blob->data = nd;
		blob->capacity = cap;
	}
	memset(blob->data + blob->size, 0, aligned - blob->size);
	if (size)
	{
		memcpy(blob->data + aligned, payload, size);
	}
	blob->size = need;
	*out_offset = aligned;
	return cgltf_uv_bake_result_success;
}

/* ---- 2x3 affine texture transform --------------------------------------- */

typedef struct
{
	float a, b, c, d, e, f; /* (u',v') = M*(u,v) + t */
} bake_xform;

static void bake_xform_from_view(const cgltf_texture_transform* t, bake_xform* out)
{
	float cr = cosf(t->rotation);
	float sr = sinf(t->rotation);
	/* glTF column-major 2x2: R(rotation) * diag(scale) */
	out->a = cr * t->scale[0];
	out->b = -sr * t->scale[1];
	out->c = sr * t->scale[0];
	out->d = cr * t->scale[1];
	out->e = t->offset[0];
	out->f = t->offset[1];
}

static int bake_xform_equal(const bake_xform* x, const bake_xform* y)
{
	return x->a == y->a && x->b == y->b && x->c == y->c &&
		x->d == y->d && x->e == y->e && x->f == y->f;
}

static void bake_xform_apply(const bake_xform* x, const float uv[2], float out[2])
{
	out[0] = x->a * uv[0] + x->b * uv[1] + x->e;
	out[1] = x->c * uv[0] + x->d * uv[1] + x->f;
}

/* ---- texture slot collection -------------------------------------------- */

enum
{
	BAKE_SLOT_BASE_COLOR = 0,
	BAKE_SLOT_METALLIC_ROUGHNESS,
	BAKE_SLOT_OCCLUSION,
	BAKE_SLOT_EMISSIVE,
	BAKE_SLOT_NORMAL,
	BAKE_SLOT_COUNT
};

typedef struct
{
	int kind;               /* BAKE_SLOT_* */
	cgltf_int src_texcoord; /* effective source set after texCoord override */
	bake_xform xform;
	int is_normal;
} bake_slot;

static void bake_collect_slots(const cgltf_material* m, bake_slot* slots, cgltf_size* count)
{
	cgltf_size n = 0;
	const cgltf_texture_view* views[BAKE_SLOT_COUNT];
	if (m->has_pbr_metallic_roughness)
	{
		views[BAKE_SLOT_BASE_COLOR] = &m->pbr_metallic_roughness.base_color_texture;
		views[BAKE_SLOT_METALLIC_ROUGHNESS] = &m->pbr_metallic_roughness.metallic_roughness_texture;
	}
	else
	{
		views[BAKE_SLOT_BASE_COLOR] = NULL;
		views[BAKE_SLOT_METALLIC_ROUGHNESS] = NULL;
	}
	views[BAKE_SLOT_OCCLUSION] = &m->occlusion_texture;
	views[BAKE_SLOT_EMISSIVE] = &m->emissive_texture;
	views[BAKE_SLOT_NORMAL] = &m->normal_texture;

	for (int i = 0; i < BAKE_SLOT_COUNT; ++i)
	{
		const cgltf_texture_view* v = views[i];
		if (!v || !v->texture || !v->has_transform)
		{
			continue;
		}
		bake_slot* s = &slots[n++];
		s->kind = i;
		s->src_texcoord = v->transform.has_texcoord ? v->transform.texcoord : v->texcoord;
		bake_xform_from_view(&v->transform, &s->xform);
		s->is_normal = (i == BAKE_SLOT_NORMAL);
	}
	*count = n;
}

static cgltf_accessor* bake_find_attr(cgltf_primitive* prim,
	cgltf_attribute_type type, cgltf_int index)
{
	for (cgltf_size i = 0; i < prim->attributes_count; ++i)
	{
		cgltf_attribute* attr = &prim->attributes[i];
		if (attr->type == type && attr->index == index)
		{
			return attr->data;
		}
	}
	return NULL;
}

static int bake_texcoord_used(cgltf_primitive* prim, cgltf_int index)
{
	for (cgltf_size i = 0; i < prim->attributes_count; ++i)
	{
		if (prim->attributes[i].type == cgltf_attribute_type_texcoord &&
			prim->attributes[i].index == index)
		{
			return 1;
		}
	}
	return 0;
}

/* ---- small vector math --------------------------------------------------- */

static void bake_v3_sub(float out[3], const float a[3], const float b[3])
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static void bake_v3_cross(float out[3], const float a[3], const float b[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float bake_v3_dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void bake_v3_normalize(float v[3])
{
	float l = sqrtf(bake_v3_dot(v, v));
	if (l > 0.0f)
	{
		v[0] /= l;
		v[1] /= l;
		v[2] /= l;
	}
}

/*
 * Tangent frame for one triangle from positions, the corner normal and the
 * normal-texture UVs. Mirrored UVs (determinant < 0) produce w = -1.
 * Returns 0 on degenerate parameterization or geometry.
 */
static int bake_compute_tangent(const float p0[3], const float p1[3], const float p2[3],
	const float n[3], const float uv0[2], const float uv1[2], const float uv2[2],
	float out_t[3], float* out_w)
{
	float e1[3], e2[3];
	bake_v3_sub(e1, p1, p0);
	bake_v3_sub(e2, p2, p0);

	float du1 = uv1[0] - uv0[0];
	float dv1 = uv1[1] - uv0[1];
	float du2 = uv2[0] - uv0[0];
	float dv2 = uv2[1] - uv0[1];

	float det = du1 * dv2 - du2 * dv1;
	if (det == 0.0f || !isfinite(det))
	{
		return 0;
	}
	float r = 1.0f / det;

	float t[3];
	t[0] = (dv2 * e1[0] - dv1 * e2[0]) * r;
	t[1] = (dv2 * e1[1] - dv1 * e2[1]) * r;
	t[2] = (dv2 * e1[2] - dv1 * e2[2]) * r;

	float ndott = bake_v3_dot(n, t);
	float to[3];
	to[0] = t[0] - n[0] * ndott;
	to[1] = t[1] - n[1] * ndott;
	to[2] = t[2] - n[2] * ndott;
	bake_v3_normalize(to);
	if (!isfinite(to[0]) || !isfinite(to[1]) || !isfinite(to[2]) ||
		bake_v3_dot(to, to) == 0.0f)
	{
		return 0;
	}

	float b[3];
	bake_v3_cross(b, n, to);
	float sdir[3];
	sdir[0] = (-du2 * e1[0] + du1 * e2[0]) * r;
	sdir[1] = (-du2 * e1[1] + du1 * e2[1]) * r;
	sdir[2] = (-du2 * e1[2] + du1 * e2[2]) * r;
	float w = bake_v3_dot(b, sdir) < 0.0f ? -1.0f : 1.0f;

	out_t[0] = to[0];
	out_t[1] = to[1];
	out_t[2] = to[2];
	*out_w = w;
	return 1;
}

/* ---- typed element encode for sparse materialization --------------------- */

static void bake_clamp_float(float* v, float lo, float hi)
{
	if (*v < lo) *v = lo;
	if (*v > hi) *v = hi;
}

static cgltf_uv_bake_result bake_encode_component(unsigned char* dst,
	cgltf_component_type ct, cgltf_bool normalized, float v)
{
	switch (ct)
	{
		case cgltf_component_type_r_32f:
			memcpy(dst, &v, sizeof(float));
			return cgltf_uv_bake_result_success;
		case cgltf_component_type_r_8u:
		{
			if (normalized) { bake_clamp_float(&v, 0.0f, 1.0f); v = v * 255.0f + 0.5f; }
			uint32_t q = (uint32_t)v;
			if (q > 255u) q = 255u;
			dst[0] = (unsigned char)q;
			return cgltf_uv_bake_result_success;
		}
		case cgltf_component_type_r_8:
		{
			if (normalized) { bake_clamp_float(&v, -1.0f, 1.0f); v = v * 127.0f + (v < 0 ? -0.5f : 0.5f); }
			int q = (int)v;
			if (q < -128) q = -128;
			if (q > 127) q = 127;
			dst[0] = (unsigned char)q;
			return cgltf_uv_bake_result_success;
		}
		case cgltf_component_type_r_16u:
		{
			if (normalized) { bake_clamp_float(&v, 0.0f, 1.0f); v = v * 65535.0f + 0.5f; }
			uint32_t q = (uint32_t)v;
			if (q > 65535u) q = 65535u;
			dst[0] = (unsigned char)(q & 0xff);
			dst[1] = (unsigned char)(q >> 8);
			return cgltf_uv_bake_result_success;
		}
		case cgltf_component_type_r_16:
		{
			if (normalized) { bake_clamp_float(&v, -1.0f, 1.0f); v = v * 32767.0f + (v < 0 ? -0.5f : 0.5f); }
			int q = (int)v;
			if (q < -32768) q = -32768;
			if (q > 32767) q = 32767;
			dst[0] = (unsigned char)(q & 0xff);
			dst[1] = (unsigned char)((q >> 8) & 0xff);
			return cgltf_uv_bake_result_success;
		}
		default:
			return cgltf_uv_bake_result_unsupported_primitive;
	}
}

/* ---- planning structures ------------------------------------------------- */

typedef struct
{
	cgltf_size data_index;   /* final cgltf_data accessor index */
	cgltf_size view_index;   /* final cgltf_data buffer view index */
	cgltf_size blob_offset;  /* offset inside the consolidated blob */
	cgltf_size size;
	cgltf_size stride;
	cgltf_type type;
	cgltf_component_type component_type;
	cgltf_bool normalized;
	cgltf_size count;
	cgltf_buffer_view_type view_type;
} bake_new_accessor;

typedef struct
{
	cgltf_attribute_type type;
	cgltf_int index;
	char* name; /* transferred to cgltf at commit */
	cgltf_size accessor_data_index;
} bake_new_attribute;

typedef struct
{
	int kind;
	cgltf_int dst_texcoord;
} bake_view_edit;

typedef struct
{
	cgltf_mesh* mesh;
	cgltf_primitive* prim;
	cgltf_size mesh_index;
	cgltf_size primitive_index;
	cgltf_size material_data_index; /* final index of the cloned material */
	cgltf_material material;        /* scratch clone */
	bake_new_attribute* attributes;
	cgltf_size attributes_count;
	bake_view_edit view_edits[BAKE_SLOT_COUNT];
	cgltf_size view_edit_count;
	cgltf_size index_accessor_data_index;
	cgltf_size corner_count;
	cgltf_size* source_vertex;      /* per output corner */
	cgltf_size* output_vertex;      /* per output corner */
} bake_prim_plan;

typedef struct
{
	bake_allocator* alloc;
	bake_owned* owned;
	cgltf_data* data;
	cgltf_int max_texcoord;

	cgltf_size add_views;
	cgltf_size add_accessors;
	cgltf_size add_materials;

	bake_new_accessor* new_accessors;
	cgltf_size new_accessor_count;
	cgltf_size new_accessor_cap;

	bake_prim_plan* prim_plans;
	cgltf_size prim_plan_count;
	cgltf_size prim_plan_cap;

	bake_blob blob;
} bake_plan;

static cgltf_uv_bake_result plan_register_accessor(bake_plan* p, const void* payload,
	cgltf_size payload_size, cgltf_size stride, cgltf_type type,
	cgltf_component_type ct, cgltf_bool normalized, cgltf_size count,
	cgltf_buffer_view_type view_type, cgltf_size* out_data_index)
{
	if (p->new_accessor_count == p->new_accessor_cap)
	{
		cgltf_size cap = p->new_accessor_cap ? p->new_accessor_cap * 2 : 16;
		bake_new_accessor* n = (bake_new_accessor*)bake_alloc(p->alloc,
			cap * sizeof(bake_new_accessor));
		if (!n)
		{
			return cgltf_uv_bake_result_out_of_memory;
		}
		if (p->new_accessor_count)
		{
			memcpy(n, p->new_accessors, p->new_accessor_count * sizeof(bake_new_accessor));
		}
		p->alloc->free_func(p->alloc->user_data, p->new_accessors);
		p->new_accessors = n;
		p->new_accessor_cap = cap;
	}

	cgltf_size offset;
	cgltf_uv_bake_result r = blob_append(&p->blob, p->alloc, payload,
		payload_size, 4, &offset);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}

	bake_new_accessor* na = &p->new_accessors[p->new_accessor_count];
	memset(na, 0, sizeof(*na));
	na->data_index = p->data->accessors_count + p->add_accessors;
	na->view_index = p->data->buffer_views_count + p->add_views;
	na->blob_offset = offset;
	na->size = payload_size;
	na->stride = stride;
	na->type = type;
	na->component_type = ct;
	na->normalized = normalized;
	na->count = count;
	na->view_type = view_type;

	*out_data_index = na->data_index;
	++p->new_accessor_count;
	++p->add_accessors;
	++p->add_views;
	return cgltf_uv_bake_result_success;
}

/* ---- per-primitive planning ---------------------------------------------- */

typedef struct
{
	float tangent[3];
	float w;
} bake_frame;

typedef struct
{
	cgltf_size src_vertex;
	int frame_group;
} bake_vkey;

static int bake_vkey_equal(const bake_vkey* x, const bake_vkey* y)
{
	return x->src_vertex == y->src_vertex && x->frame_group == y->frame_group;
}

static int bake_frame_equal(const bake_frame* x, const bake_frame* y)
{
	if (x->w != y->w)
	{
		return 0;
	}
	return bake_v3_dot(x->tangent, y->tangent) > 0.9999f;
}

static cgltf_uv_bake_result bake_plan_primitive(bake_plan* plan, cgltf_mesh* mesh,
	cgltf_primitive* prim, cgltf_size mesh_index, cgltf_size prim_index,
	const bake_slot* slots, cgltf_size slot_count)
{
	bake_allocator* a = plan->alloc;
	bake_owned* owned = plan->owned;

	if (prim->type != cgltf_primitive_type_triangles)
	{
		return cgltf_uv_bake_result_unsupported_primitive;
	}
	if (prim->targets_count != 0 || prim->has_draco_mesh_compression)
	{
		return cgltf_uv_bake_result_unsupported_primitive;
	}

	/* Merge slots sharing (source set, transform). */
	bake_xform group_xform[8];
	cgltf_int group_src[8];
	int group_normal[8];
	cgltf_size slot_group[8];
	cgltf_size group_count = 0;
	if (slot_count > 8)
	{
		return cgltf_uv_bake_result_invalid_argument;
	}
	int has_normal = 0;
	for (cgltf_size s = 0; s < slot_count; ++s)
	{
		cgltf_size g = 0;
		for (; g < group_count; ++g)
		{
			if (group_src[g] == slots[s].src_texcoord &&
				bake_xform_equal(&group_xform[g], &slots[s].xform))
			{
				break;
			}
		}
		if (g == group_count)
		{
			group_src[g] = slots[s].src_texcoord;
			group_xform[g] = slots[s].xform;
			group_normal[g] = slots[s].is_normal;
			++group_count;
		}
		else
		{
			group_normal[g] = group_normal[g] || slots[s].is_normal;
		}
		slot_group[s] = g;
		if (slots[s].is_normal)
		{
			has_normal = 1;
		}
	}

	cgltf_accessor* pos_acc = bake_find_attr(prim, cgltf_attribute_type_position, 0);
	if (!pos_acc || pos_acc->type != cgltf_type_vec3)
	{
		return cgltf_uv_bake_result_invalid_gltf;
	}
	if (pos_acc->buffer_view && !cgltf_buffer_view_data(pos_acc->buffer_view))
	{
		return cgltf_uv_bake_result_data_error;
	}
	cgltf_size vertex_count = pos_acc->count;

	for (cgltf_size g = 0; g < group_count; ++g)
	{
		cgltf_accessor* uv = bake_find_attr(prim, cgltf_attribute_type_texcoord, group_src[g]);
		if (!uv || uv->type != cgltf_type_vec2)
		{
			return cgltf_uv_bake_result_invalid_gltf;
		}
		if (uv->buffer_view && !cgltf_buffer_view_data(uv->buffer_view))
		{
			return cgltf_uv_bake_result_data_error;
		}
	}

	/* Resolve indices (implicit 0..N-1 when the primitive has no indices). */
	cgltf_size index_count = prim->indices ? prim->indices->count : vertex_count;
	if (prim->indices && prim->indices->type != cgltf_type_scalar)
	{
		return cgltf_uv_bake_result_invalid_gltf;
	}
	if (index_count % 3 != 0)
	{
		return cgltf_uv_bake_result_invalid_gltf;
	}
	cgltf_size tri_count = index_count / 3;

	cgltf_size* indices = (cgltf_size*)bake_alloc(a, index_count * sizeof(cgltf_size));
	cgltf_uv_bake_result r = owned_add(owned, indices);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	for (cgltf_size i = 0; i < index_count; ++i)
	{
		cgltf_size idx = prim->indices ? cgltf_accessor_read_index(prim->indices, i) : i;
		if (idx >= vertex_count)
		{
			return cgltf_uv_bake_result_invalid_gltf;
		}
		indices[i] = idx;
	}

	/* Destination TEXCOORD channels, honouring the caller budget. */
	cgltf_int dst_texcoord[8];
	int picked[CGLTF_UV_BAKE_MAX_TEXCOORD + 1] = { 0 };
	for (cgltf_size g = 0; g < group_count; ++g)
	{
		cgltf_int pick = -1;
		for (cgltf_int cand = 0; cand <= plan->max_texcoord; ++cand)
		{
			if (!bake_texcoord_used(prim, cand) && !picked[cand])
			{
				pick = cand;
				break;
			}
		}
		if (pick < 0)
		{
			return cgltf_uv_bake_result_channel_budget;
		}
		picked[pick] = 1;
		dst_texcoord[g] = pick;
	}

	cgltf_accessor* nrm_acc = bake_find_attr(prim, cgltf_attribute_type_normal, 0);
	if (has_normal && (!nrm_acc || nrm_acc->type != cgltf_type_vec3))
	{
		return cgltf_uv_bake_result_degenerate_geometry;
	}
	if (has_normal && nrm_acc->buffer_view &&
		!cgltf_buffer_view_data(nrm_acc->buffer_view))
	{
		return cgltf_uv_bake_result_data_error;
	}

	/* Per-triangle tangent frames in the baked normal-texture UV space. */
	bake_frame* tri_frames = NULL;
	int* frame_group_of_tri = NULL;
	bake_frame* group_frames = NULL;
	cgltf_size frame_group_count = 0;
	if (has_normal)
	{
		cgltf_size ng = 0;
		for (; ng < group_count; ++ng)
		{
			if (group_normal[ng])
			{
				break;
			}
		}
		cgltf_accessor* normal_uv = bake_find_attr(prim,
			cgltf_attribute_type_texcoord, group_src[ng]);

		tri_frames = (bake_frame*)bake_alloc(a, tri_count * sizeof(bake_frame));
		frame_group_of_tri = (int*)bake_alloc(a, tri_count * sizeof(int));
		group_frames = (bake_frame*)bake_alloc(a, tri_count * sizeof(bake_frame));
		r = owned_add(owned, tri_frames);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		r = owned_add(owned, frame_group_of_tri);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		r = owned_add(owned, group_frames);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}

		for (cgltf_size t = 0; t < tri_count; ++t)
		{
			cgltf_size c0 = indices[3 * t];
			cgltf_size c1 = indices[3 * t + 1];
			cgltf_size c2 = indices[3 * t + 2];

			float p0[3], p1[3], p2[3], n0[3];
			float suv[3][2], uv[3][2];
			if (!cgltf_accessor_read_float(pos_acc, c0, p0, 3) ||
				!cgltf_accessor_read_float(pos_acc, c1, p1, 3) ||
				!cgltf_accessor_read_float(pos_acc, c2, p2, 3) ||
				!cgltf_accessor_read_float(nrm_acc, c0, n0, 3) ||
				!cgltf_accessor_read_float(normal_uv, c0, suv[0], 2) ||
				!cgltf_accessor_read_float(normal_uv, c1, suv[1], 2) ||
				!cgltf_accessor_read_float(normal_uv, c2, suv[2], 2))
			{
				return cgltf_uv_bake_result_data_error;
			}

			/* Every input corner normal must be finite and non-degenerate. */
			for (int k = 0; k < 3; ++k)
			{
				float nv[3];
				if (!cgltf_accessor_read_float(nrm_acc,
					k == 0 ? c0 : (k == 1 ? c1 : c2), nv, 3))
				{
					return cgltf_uv_bake_result_data_error;
				}
				if (!isfinite(nv[0]) || !isfinite(nv[1]) || !isfinite(nv[2]) ||
					bake_v3_dot(nv, nv) == 0.0f)
				{
					return cgltf_uv_bake_result_degenerate_geometry;
				}
			}

			for (int k = 0; k < 3; ++k)
			{
				bake_xform_apply(&group_xform[ng], suv[k], uv[k]);
			}

			float fn[3] = { n0[0], n0[1], n0[2] };
			bake_v3_normalize(fn);
			bake_frame fr;
			if (!bake_compute_tangent(p0, p1, p2, fn, uv[0], uv[1], uv[2],
				fr.tangent, &fr.w))
			{
				return cgltf_uv_bake_result_degenerate_geometry;
			}

			cgltf_size fg = 0;
			for (; fg < frame_group_count; ++fg)
			{
				if (bake_frame_equal(&group_frames[fg], &fr))
				{
					break;
				}
			}
			if (fg == frame_group_count)
			{
				group_frames[frame_group_count] = fr;
				++frame_group_count;
			}
			frame_group_of_tri[t] = (int)fg;
			tri_frames[t] = fr;
		}
	}

	/* Assign output vertices: key = (source vertex, tangent frame group). */
	bake_vkey* vkeys = (bake_vkey*)bake_alloc(a, index_count * sizeof(bake_vkey));
	cgltf_size* corner_out = (cgltf_size*)bake_alloc(a, index_count * sizeof(cgltf_size));
	r = owned_add(owned, vkeys);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	r = owned_add(owned, corner_out);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}

	cgltf_size out_vertex_count = 0;
	for (cgltf_size i = 0; i < index_count; ++i)
	{
		bake_vkey key;
		key.src_vertex = indices[i];
		key.frame_group = has_normal ? frame_group_of_tri[i / 3] : -1;

		cgltf_size found = out_vertex_count;
		for (cgltf_size j = 0; j < out_vertex_count; ++j)
		{
			if (bake_vkey_equal(&vkeys[j], &key))
			{
				found = j;
				break;
			}
		}
		if (found == out_vertex_count)
		{
			vkeys[out_vertex_count++] = key;
		}
		corner_out[i] = found;
	}

	/* Grow plan storage for this primitive. */
	if (plan->prim_plan_count == plan->prim_plan_cap)
	{
		cgltf_size cap = plan->prim_plan_cap ? plan->prim_plan_cap * 2 : 8;
		bake_prim_plan* n = (bake_prim_plan*)bake_alloc(a, cap * sizeof(bake_prim_plan));
		if (!n)
		{
			return cgltf_uv_bake_result_out_of_memory;
		}
		if (plan->prim_plan_count)
		{
			memcpy(n, plan->prim_plans, plan->prim_plan_count * sizeof(bake_prim_plan));
		}
		plan->alloc->free_func(plan->alloc->user_data, plan->prim_plans);
		plan->prim_plans = n;
		plan->prim_plan_cap = cap;
	}

	bake_prim_plan* pp = &plan->prim_plans[plan->prim_plan_count];
	memset(pp, 0, sizeof(*pp));
	pp->mesh = mesh;
	pp->prim = prim;
	pp->mesh_index = mesh_index;
	pp->primitive_index = prim_index;
	pp->corner_count = index_count;
	pp->source_vertex = indices;
	pp->output_vertex = corner_out;

	/* Clone the material so shared references stay valid. Strings/extensions
	 * of the clone are owned independently; extras stay empty because they
	 * reference JSON bytes owned by the source material. */
	cgltf_material* src_mat = prim->material;
	if (!src_mat)
	{
		return cgltf_uv_bake_result_invalid_gltf;
	}
	pp->material = *src_mat;
	r = bake_owned_strdup(owned, src_mat->name, &pp->material.name);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	memset(&pp->material.extras, 0, sizeof(pp->material.extras));
	pp->material.extensions = NULL;
	pp->material.extensions_count = 0;
	pp->material_data_index = plan->data->materials_count + plan->add_materials;
	++plan->add_materials;

	/* New index accessor (dense UNSIGNED_INT after splitting). */
	cgltf_uint* index_payload = (cgltf_uint*)bake_alloc(a,
		index_count * sizeof(cgltf_uint));
	r = owned_add(owned, index_payload);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	for (cgltf_size i = 0; i < index_count; ++i)
	{
		index_payload[i] = (cgltf_uint)corner_out[i];
	}
	r = plan_register_accessor(plan, index_payload,
		index_count * sizeof(cgltf_uint), sizeof(cgltf_uint),
		cgltf_type_scalar, cgltf_component_type_r_32u, 0, index_count,
		cgltf_buffer_view_type_indices, &pp->index_accessor_data_index);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}

	/* Duplicate every per-vertex attribute (tangent is rebuilt when needed). */
	cgltf_size attr_cap = prim->attributes_count + group_count + 1;
	bake_new_attribute* out_attrs = (bake_new_attribute*)bake_alloc(a,
		attr_cap * sizeof(bake_new_attribute));
	r = owned_add(owned, out_attrs);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}
	cgltf_size out_attr_count = 0;

	for (cgltf_size ai = 0; ai < prim->attributes_count; ++ai)
	{
		cgltf_attribute* src_attr = &prim->attributes[ai];
		cgltf_accessor* src_acc = src_attr->data;
		if (has_normal && src_attr->type == cgltf_attribute_type_tangent)
		{
			continue;
		}
		cgltf_size packed = cgltf_calc_size(src_acc->type, src_acc->component_type);
		if (src_acc->buffer_view && src_acc->stride < packed)
		{
			return cgltf_uv_bake_result_invalid_gltf;
		}
		/* A sparse-only accessor has no base buffer view; every element is
		 * materialized through the float path (zeros plus sparse overrides). */
		int materialize_via_floats = src_acc->is_sparse || !src_acc->buffer_view;
		if (src_acc->buffer_view && !cgltf_buffer_view_data(src_acc->buffer_view))
		{
			return cgltf_uv_bake_result_data_error;
		}
		cgltf_size elem_bytes = src_acc->stride >= packed ? src_acc->stride : packed;
		cgltf_size total = out_vertex_count * elem_bytes;
		char* payload = (char*)bake_alloc(a, total ? total : 1);
		r = owned_add(owned, payload);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}

		if (!materialize_via_floats)
		{
			/* Dense: copy raw element bytes verbatim so normalized integers,
			 * colors and padding survive byte-for-byte. */
			const uint8_t* base = cgltf_buffer_view_data(src_acc->buffer_view);
			for (cgltf_size ov = 0; ov < out_vertex_count; ++ov)
			{
				const uint8_t* src_el = base + src_acc->offset +
					src_acc->stride * vkeys[ov].src_vertex;
				memcpy(payload + ov * elem_bytes, src_el, elem_bytes);
			}
		}
		else
		{
			/* Sparse / sparse-only: unpack to floats and re-encode with the
			 * original type (cgltf_accessor_read_float applies sparse values
			 * and returns zeros where no base element exists). */
			cgltf_size comps = cgltf_num_components(src_acc->type);
			if (comps > 4)
			{
				return cgltf_uv_bake_result_unsupported_primitive;
			}
			float* tmp = (float*)bake_alloc(a, comps * sizeof(float));
			r = owned_add(owned, tmp);
			if (r != cgltf_uv_bake_result_success)
			{
				return r;
			}
			cgltf_size comp_size = cgltf_component_size(src_acc->component_type);
			for (cgltf_size ov = 0; ov < out_vertex_count; ++ov)
			{
				if (!cgltf_accessor_read_float(src_acc, vkeys[ov].src_vertex,
					tmp, comps))
				{
					return cgltf_uv_bake_result_data_error;
				}
				unsigned char* dst = (unsigned char*)(payload + ov * elem_bytes);
				for (cgltf_size k = 0; k < comps; ++k)
				{
					r = bake_encode_component(dst + k * comp_size,
						src_acc->component_type, src_acc->normalized, tmp[k]);
					if (r != cgltf_uv_bake_result_success)
					{
						return r;
					}
				}
				if (packed < elem_bytes)
				{
					memset(dst + packed, 0, elem_bytes - packed);
				}
			}
		}

		cgltf_size acc_idx;
		r = plan_register_accessor(plan, payload, total, elem_bytes,
			src_acc->type, src_acc->component_type, src_acc->normalized,
			out_vertex_count, cgltf_buffer_view_type_vertices, &acc_idx);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}

		bake_new_attribute* na = &out_attrs[out_attr_count++];
		na->type = src_attr->type;
		na->index = src_attr->index;
		na->accessor_data_index = acc_idx;
		r = bake_owned_strdup(owned, src_attr->name, &na->name);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
	}

	/* One baked VEC2/FLOAT UV accessor per transform group. */
	for (cgltf_size g = 0; g < group_count; ++g)
	{
		cgltf_accessor* src_uv = bake_find_attr(prim,
			cgltf_attribute_type_texcoord, group_src[g]);
		float* payload = (float*)bake_alloc(a, out_vertex_count * 2 * sizeof(float));
		r = owned_add(owned, payload);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		for (cgltf_size ov = 0; ov < out_vertex_count; ++ov)
		{
			float suv[2], dst[2];
			if (!cgltf_accessor_read_float(src_uv, vkeys[ov].src_vertex, suv, 2))
			{
				return cgltf_uv_bake_result_data_error;
			}
			bake_xform_apply(&group_xform[g], suv, dst);
			payload[2 * ov] = dst[0];
			payload[2 * ov + 1] = dst[1];
		}
		cgltf_size acc_idx;
		r = plan_register_accessor(plan, payload,
			out_vertex_count * 2 * sizeof(float), 2 * sizeof(float),
			cgltf_type_vec2, cgltf_component_type_r_32f, 0,
			out_vertex_count, cgltf_buffer_view_type_vertices, &acc_idx);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		bake_new_attribute* na = &out_attrs[out_attr_count++];
		na->type = cgltf_attribute_type_texcoord;
		na->index = dst_texcoord[g];
		na->accessor_data_index = acc_idx;
		char name[24];
		snprintf(name, sizeof(name), "TEXCOORD_%d", (int)dst_texcoord[g]);
		r = bake_owned_strdup(owned, name, &na->name);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
	}

	/* Rebuilt tangent with mirrored handedness. */
	if (has_normal)
	{
		float* payload = (float*)bake_alloc(a, out_vertex_count * 4 * sizeof(float));
		r = owned_add(owned, payload);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		for (cgltf_size ov = 0; ov < out_vertex_count; ++ov)
		{
			int fg = vkeys[ov].frame_group;
			const bake_frame* fr = &group_frames[fg];
			payload[4 * ov + 0] = fr->tangent[0];
			payload[4 * ov + 1] = fr->tangent[1];
			payload[4 * ov + 2] = fr->tangent[2];
			payload[4 * ov + 3] = fr->w;
		}
		cgltf_size acc_idx;
		r = plan_register_accessor(plan, payload,
			out_vertex_count * 4 * sizeof(float), 4 * sizeof(float),
			cgltf_type_vec4, cgltf_component_type_r_32f, 0,
			out_vertex_count, cgltf_buffer_view_type_vertices, &acc_idx);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
		bake_new_attribute* na = &out_attrs[out_attr_count++];
		na->type = cgltf_attribute_type_tangent;
		na->index = 0;
		na->accessor_data_index = acc_idx;
		r = bake_owned_strdup(owned, "TANGENT", &na->name);
		if (r != cgltf_uv_bake_result_success)
		{
			return r;
		}
	}

	pp->attributes = out_attrs;
	pp->attributes_count = out_attr_count;

	for (cgltf_size s = 0; s < slot_count; ++s)
	{
		bake_view_edit* e = &pp->view_edits[pp->view_edit_count++];
		e->kind = slots[s].kind;
		e->dst_texcoord = dst_texcoord[slot_group[s]];
	}

	++plan->prim_plan_count;
	return cgltf_uv_bake_result_success;
}

/* ---- material view lookup by slot kind ---------------------------------- */

static cgltf_texture_view* bake_material_view(cgltf_material* m, int kind)
{
	switch (kind)
	{
		case BAKE_SLOT_BASE_COLOR:
			return m->has_pbr_metallic_roughness
				? &m->pbr_metallic_roughness.base_color_texture : NULL;
		case BAKE_SLOT_METALLIC_ROUGHNESS:
			return m->has_pbr_metallic_roughness
				? &m->pbr_metallic_roughness.metallic_roughness_texture : NULL;
		case BAKE_SLOT_OCCLUSION:
			return &m->occlusion_texture;
		case BAKE_SLOT_EMISSIVE:
			return &m->emissive_texture;
		case BAKE_SLOT_NORMAL:
			return &m->normal_texture;
		default:
			return NULL;
	}
}

/* Index snapshots of every cross-array pointer, taken while the old cgltf
 * arrays are still alive. Appended-only indices stay valid after the swap. */
typedef struct
{
	/* per primitive */
	cgltf_size prim_indices_acc;
	cgltf_size* prim_attr_acc;
	cgltf_size prim_attr_count;
	cgltf_size prim_material;
	cgltf_size* target_acc;          /* flattened morph target accessor indices */
	cgltf_size target_acc_count;
	cgltf_size* draco_acc;           /* draco attribute accessor indices */
	cgltf_size draco_acc_count;
	cgltf_size draco_view;
	cgltf_size* mapping_material;    /* material variant indices */
	cgltf_size mapping_count;
	/* node instancing */
	cgltf_size* node_inst_acc;
	cgltf_size node_inst_count;
	/* skins */
	cgltf_size skin_ibm;
	/* animation samplers */
	cgltf_size anim_input;
	cgltf_size anim_output;
	/* accessor level */
	cgltf_size acc_view;
	cgltf_size acc_sparse_idx_view;
	cgltf_size acc_sparse_val_view;
	/* view / image level */
	cgltf_size view_buffer;
	cgltf_size image_view;
} bake_snapshot;

typedef struct
{
	bake_snapshot* prims;   /* one per primitive, mesh order */
	bake_snapshot* nodes;
	bake_snapshot* skins;
	bake_snapshot* anims;
	cgltf_size* acc_views;
	cgltf_size* acc_sparse_idx;
	cgltf_size* acc_sparse_val;
	cgltf_size* view_buffers;
	cgltf_size* image_views;
} bake_snapshots;

static cgltf_uv_bake_result bake_take_snapshots(bake_plan* plan, bake_snapshots* sn)
{
	bake_allocator* a = plan->alloc;
	cgltf_data* data = plan->data;
	memset(sn, 0, sizeof(*sn));

	cgltf_size prim_total = 0, node_total = 0, skin_total = 0, anim_total = 0;
	for (cgltf_size i = 0; i < data->meshes_count; ++i)
	{
		prim_total += data->meshes[i].primitives_count;
	}
	for (cgltf_size i = 0; i < data->nodes_count; ++i)
	{
		if (data->nodes[i].has_mesh_gpu_instancing)
		{
			node_total += data->nodes[i].mesh_gpu_instancing.attributes_count;
		}
	}
	skin_total = data->skins_count;
	for (cgltf_size i = 0; i < data->animations_count; ++i)
	{
		anim_total += data->animations[i].samplers_count;
	}

	sn->prims = (bake_snapshot*)bake_alloc(a, (prim_total ? prim_total : 1) * sizeof(bake_snapshot));
	sn->nodes = (bake_snapshot*)bake_alloc(a, (node_total ? node_total : 1) * sizeof(bake_snapshot));
	sn->skins = (bake_snapshot*)bake_alloc(a, (skin_total ? skin_total : 1) * sizeof(bake_snapshot));
	sn->anims = (bake_snapshot*)bake_alloc(a, (anim_total ? anim_total : 1) * sizeof(bake_snapshot));
	sn->acc_views = (cgltf_size*)bake_alloc(a, (data->accessors_count ? data->accessors_count : 1) * sizeof(cgltf_size));
	sn->acc_sparse_idx = (cgltf_size*)bake_alloc(a, (data->accessors_count ? data->accessors_count : 1) * sizeof(cgltf_size));
	sn->acc_sparse_val = (cgltf_size*)bake_alloc(a, (data->accessors_count ? data->accessors_count : 1) * sizeof(cgltf_size));
	sn->view_buffers = (cgltf_size*)bake_alloc(a, (data->buffer_views_count ? data->buffer_views_count : 1) * sizeof(cgltf_size));
	sn->image_views = (cgltf_size*)bake_alloc(a, (data->images_count ? data->images_count : 1) * sizeof(cgltf_size));
	if (!sn->prims || !sn->nodes || !sn->skins || !sn->anims ||
		!sn->acc_views || !sn->acc_sparse_idx || !sn->acc_sparse_val ||
		!sn->view_buffers || !sn->image_views)
	{
		return cgltf_uv_bake_result_out_of_memory;
	}

	for (cgltf_size i = 0; i < data->accessors_count; ++i)
	{
		cgltf_accessor* ac = &data->accessors[i];
		sn->acc_views[i] = ac->buffer_view
			? cgltf_buffer_view_index(data, ac->buffer_view) : (cgltf_size)-1;
		sn->acc_sparse_idx[i] = ac->is_sparse && ac->sparse.indices_buffer_view
			? cgltf_buffer_view_index(data, ac->sparse.indices_buffer_view) : (cgltf_size)-1;
		sn->acc_sparse_val[i] = ac->is_sparse && ac->sparse.values_buffer_view
			? cgltf_buffer_view_index(data, ac->sparse.values_buffer_view) : (cgltf_size)-1;
	}
	for (cgltf_size i = 0; i < data->buffer_views_count; ++i)
	{
		sn->view_buffers[i] = data->buffer_views[i].buffer
			? cgltf_buffer_index(data, data->buffer_views[i].buffer) : (cgltf_size)-1;
	}
	for (cgltf_size i = 0; i < data->images_count; ++i)
	{
		sn->image_views[i] = data->images[i].buffer_view
			? cgltf_buffer_view_index(data, data->images[i].buffer_view) : (cgltf_size)-1;
	}

	cgltf_size pi = 0;
	for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
	{
		for (cgltf_size q = 0; q < data->meshes[mi].primitives_count; ++q, ++pi)
		{
			cgltf_primitive* prim = &data->meshes[mi].primitives[q];
			bake_snapshot* s = &sn->prims[pi];
			memset(s, 0, sizeof(*s));
			s->prim_indices_acc = prim->indices
				? cgltf_accessor_index(data, prim->indices) : (cgltf_size)-1;
			s->prim_material = prim->material
				? cgltf_material_index(data, prim->material) : (cgltf_size)-1;
			s->prim_attr_count = prim->attributes_count;
			s->prim_attr_acc = (cgltf_size*)bake_alloc(a,
				(prim->attributes_count ? prim->attributes_count : 1) * sizeof(cgltf_size));
			if (!s->prim_attr_acc)
			{
				return cgltf_uv_bake_result_out_of_memory;
			}
			for (cgltf_size k = 0; k < prim->attributes_count; ++k)
			{
				s->prim_attr_acc[k] = cgltf_accessor_index(data,
					prim->attributes[k].data);
			}

			cgltf_size flat = 0;
			for (cgltf_size t = 0; t < prim->targets_count; ++t)
			{
				flat += prim->targets[t].attributes_count;
			}
			s->target_acc_count = flat;
			s->target_acc = (cgltf_size*)bake_alloc(a, (flat ? flat : 1) * sizeof(cgltf_size));
			if (!s->target_acc)
			{
				return cgltf_uv_bake_result_out_of_memory;
			}
			flat = 0;
			for (cgltf_size t = 0; t < prim->targets_count; ++t)
			{
				for (cgltf_size k = 0; k < prim->targets[t].attributes_count; ++k)
				{
					s->target_acc[flat++] = cgltf_accessor_index(data,
						prim->targets[t].attributes[k].data);
				}
			}

			s->draco_acc_count = prim->has_draco_mesh_compression
				? prim->draco_mesh_compression.attributes_count : 0;
			s->draco_acc = (cgltf_size*)bake_alloc(a,
				(s->draco_acc_count ? s->draco_acc_count : 1) * sizeof(cgltf_size));
			if (!s->draco_acc)
			{
				return cgltf_uv_bake_result_out_of_memory;
			}
			for (cgltf_size k = 0; k < s->draco_acc_count; ++k)
			{
				s->draco_acc[k] = cgltf_accessor_index(data,
					prim->draco_mesh_compression.attributes[k].data);
			}
			s->draco_view = (prim->has_draco_mesh_compression &&
				prim->draco_mesh_compression.buffer_view)
				? cgltf_buffer_view_index(data, prim->draco_mesh_compression.buffer_view)
				: (cgltf_size)-1;

			s->mapping_count = prim->mappings_count;
			s->mapping_material = (cgltf_size*)bake_alloc(a,
				(prim->mappings_count ? prim->mappings_count : 1) * sizeof(cgltf_size));
			if (!s->mapping_material)
			{
				return cgltf_uv_bake_result_out_of_memory;
			}
			for (cgltf_size k = 0; k < prim->mappings_count; ++k)
			{
				s->mapping_material[k] = prim->mappings[k].material
					? cgltf_material_index(data, prim->mappings[k].material) : (cgltf_size)-1;
			}
		}
	}

	cgltf_size ni = 0;
	for (cgltf_size i = 0; i < data->nodes_count; ++i)
	{
		cgltf_node* node = &data->nodes[i];
		if (!node->has_mesh_gpu_instancing)
		{
			continue;
		}
		bake_snapshot* s = &sn->nodes[ni++];
		memset(s, 0, sizeof(*s));
		s->node_inst_count = node->mesh_gpu_instancing.attributes_count;
		s->node_inst_acc = (cgltf_size*)bake_alloc(a,
			(s->node_inst_count ? s->node_inst_count : 1) * sizeof(cgltf_size));
		if (!s->node_inst_acc)
		{
			return cgltf_uv_bake_result_out_of_memory;
		}
		for (cgltf_size k = 0; k < s->node_inst_count; ++k)
		{
			s->node_inst_acc[k] = cgltf_accessor_index(data,
				node->mesh_gpu_instancing.attributes[k].data);
		}
	}

	for (cgltf_size i = 0; i < data->skins_count; ++i)
	{
		sn->skins[i].skin_ibm = data->skins[i].inverse_bind_matrices
			? cgltf_accessor_index(data, data->skins[i].inverse_bind_matrices) : (cgltf_size)-1;
	}
	cgltf_size ai = 0;
	for (cgltf_size i = 0; i < data->animations_count; ++i)
	{
		for (cgltf_size k = 0; k < data->animations[i].samplers_count; ++k, ++ai)
		{
			cgltf_animation_sampler* sm = &data->animations[i].samplers[k];
			sn->anims[ai].anim_input = sm->input
				? cgltf_accessor_index(data, sm->input) : (cgltf_size)-1;
			sn->anims[ai].anim_output = sm->output
				? cgltf_accessor_index(data, sm->output) : (cgltf_size)-1;
		}
	}
	return cgltf_uv_bake_result_success;
}

static void bake_free_snapshots(bake_allocator* a, cgltf_data* data, bake_snapshots* sn)
{
	cgltf_size pi = 0;
	for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
	{
		for (cgltf_size q = 0; q < data->meshes[mi].primitives_count; ++q, ++pi)
		{
			a->free_func(a->user_data, sn->prims[pi].prim_attr_acc);
			a->free_func(a->user_data, sn->prims[pi].target_acc);
			a->free_func(a->user_data, sn->prims[pi].draco_acc);
			a->free_func(a->user_data, sn->prims[pi].mapping_material);
		}
	}
	cgltf_size ni = 0;
	for (cgltf_size i = 0; i < data->nodes_count; ++i)
	{
		if (data->nodes[i].has_mesh_gpu_instancing)
		{
			a->free_func(a->user_data, sn->nodes[ni++].node_inst_acc);
		}
	}
	a->free_func(a->user_data, sn->prims);
	a->free_func(a->user_data, sn->nodes);
	a->free_func(a->user_data, sn->skins);
	a->free_func(a->user_data, sn->anims);
	a->free_func(a->user_data, sn->acc_views);
	a->free_func(a->user_data, sn->acc_sparse_idx);
	a->free_func(a->user_data, sn->acc_sparse_val);
	a->free_func(a->user_data, sn->view_buffers);
	a->free_func(a->user_data, sn->image_views);
}

/* ---- commit -------------------------------------------------------------- */

static cgltf_uv_bake_result bake_commit(bake_plan* plan, bake_snapshots* sn)
{
	bake_allocator* a = plan->alloc;
	bake_owned* owned = plan->owned;
	cgltf_data* data = plan->data;

	cgltf_size old_buf_count = data->buffers_count;
	cgltf_size old_view_count = data->buffer_views_count;
	cgltf_size old_acc_count = data->accessors_count;
	cgltf_size old_mat_count = data->materials_count;
	cgltf_size prim_total = 0;
	for (cgltf_size i = 0; i < data->meshes_count; ++i)
	{
		prim_total += data->meshes[i].primitives_count;
	}

	/* Layout: old view payloads (4-byte aligned) then the planned blob. */
	cgltf_size* old_offsets = (cgltf_size*)bake_alloc(a,
		(old_view_count ? old_view_count : 1) * sizeof(cgltf_size));
	cgltf_size total = 0;
	for (cgltf_size i = 0; i < old_view_count; ++i)
	{
		total = (total + 3u) & ~(cgltf_size)3u;
		old_offsets[i] = total;
		total += data->buffer_views[i].size;
	}
	cgltf_size new_region = (total + 3u) & ~(cgltf_size)3u;
	total = new_region + plan->blob.size;

	char* blob = (char*)bake_alloc(a, total ? total : 1);

	/* Replacement cgltf arrays. */
	cgltf_buffer* new_buffers = (cgltf_buffer*)bake_alloc(a,
		(old_buf_count + 1) * sizeof(cgltf_buffer));
	cgltf_buffer_view* new_views = (cgltf_buffer_view*)bake_alloc(a,
		(old_view_count + plan->add_views) * sizeof(cgltf_buffer_view));
	cgltf_accessor* new_accs = (cgltf_accessor*)bake_alloc(a,
		(old_acc_count + plan->add_accessors) * sizeof(cgltf_accessor));
	cgltf_material* new_mats = (cgltf_material*)bake_alloc(a,
		(old_mat_count + plan->add_materials) * sizeof(cgltf_material));

	/* Per-prim replacement attribute arrays (allocated up front so commit
	 * itself never fails). */
	cgltf_attribute** prim_attr_arrays = (cgltf_attribute**)bake_alloc(a,
		(prim_total ? prim_total : 1) * sizeof(cgltf_attribute*));

	if (!old_offsets || !blob || !new_buffers || !new_views || !new_accs ||
		!new_mats || !prim_attr_arrays)
	{
		a->free_func(a->user_data, old_offsets);
		a->free_func(a->user_data, blob);
		a->free_func(a->user_data, new_buffers);
		a->free_func(a->user_data, new_views);
		a->free_func(a->user_data, new_accs);
		a->free_func(a->user_data, new_mats);
		a->free_func(a->user_data, prim_attr_arrays);
		return cgltf_uv_bake_result_out_of_memory;
	}

	/* Copy old view payloads into the consolidated blob. */
	cgltf_size cursor = 0;
	for (cgltf_size i = 0; i < old_view_count; ++i)
	{
		cgltf_buffer_view* bv = &data->buffer_views[i];
		cursor = (cursor + 3u) & ~(cgltf_size)3u;
		const uint8_t* src = cgltf_buffer_view_data(bv);
		if (!src)
		{
			a->free_func(a->user_data, old_offsets);
			a->free_func(a->user_data, blob);
			a->free_func(a->user_data, new_buffers);
			a->free_func(a->user_data, new_views);
			a->free_func(a->user_data, new_accs);
			a->free_func(a->user_data, new_mats);
			a->free_func(a->user_data, prim_attr_arrays);
			return cgltf_uv_bake_result_data_error;
		}
		memcpy(blob + cursor, src, bv->size);
		cursor += bv->size;
	}
	memset(blob + cursor, 0, new_region - cursor);
	if (plan->blob.size)
	{
		memcpy(blob + new_region, plan->blob.data, plan->blob.size);
	}

	/* Allocate the output attribute arrays. */
	for (cgltf_size pi = 0; pi < plan->prim_plan_count; ++pi)
	{
		bake_prim_plan* pp = &plan->prim_plans[pi];
		prim_attr_arrays[pi] = (cgltf_attribute*)bake_alloc(a,
			(pp->attributes_count ? pp->attributes_count : 1) * sizeof(cgltf_attribute));
		if (!prim_attr_arrays[pi])
		{
			for (cgltf_size k = 0; k < pi; ++k)
			{
				a->free_func(a->user_data, prim_attr_arrays[k]);
			}
			a->free_func(a->user_data, old_offsets);
			a->free_func(a->user_data, blob);
			a->free_func(a->user_data, new_buffers);
			a->free_func(a->user_data, new_views);
			a->free_func(a->user_data, new_accs);
			a->free_func(a->user_data, new_mats);
			a->free_func(a->user_data, prim_attr_arrays);
			return cgltf_uv_bake_result_out_of_memory;
		}
	}

	/* ================= commit point: no failure beyond here ============== */

	/* Buffers: consolidated blob first, original buffers shifted by one. */
	memset(&new_buffers[0], 0, sizeof(cgltf_buffer));
	new_buffers[0].size = total;
	new_buffers[0].data = blob;
	new_buffers[0].data_free_method = cgltf_data_free_method_memory_free;
	memcpy(new_buffers + 1, data->buffers, old_buf_count * sizeof(cgltf_buffer));

	/* Buffer views. */
	memcpy(new_views, data->buffer_views, old_view_count * sizeof(cgltf_buffer_view));
	for (cgltf_size i = 0; i < old_view_count; ++i)
	{
		new_views[i].offset = old_offsets[i];
	}
	for (cgltf_size i = 0; i < plan->new_accessor_count; ++i)
	{
		bake_new_accessor* na = &plan->new_accessors[i];
		cgltf_buffer_view* dst = &new_views[na->view_index];
		memset(dst, 0, sizeof(*dst));
		dst->offset = new_region + na->blob_offset;
		dst->size = na->size;
		dst->stride = na->stride;
		dst->type = na->view_type;
	}

	/* Accessors. */
	memcpy(new_accs, data->accessors, old_acc_count * sizeof(cgltf_accessor));
	for (cgltf_size i = 0; i < plan->new_accessor_count; ++i)
	{
		bake_new_accessor* na = &plan->new_accessors[i];
		cgltf_accessor* dst = &new_accs[na->data_index];
		memset(dst, 0, sizeof(*dst));
		dst->component_type = na->component_type;
		dst->type = na->type;
		dst->normalized = na->normalized;
		dst->offset = 0;
		dst->count = na->count;
		dst->stride = na->stride;
	}

	/* Materials (clones appended). */
	memcpy(new_mats, data->materials, old_mat_count * sizeof(cgltf_material));
	for (cgltf_size i = 0; i < plan->prim_plan_count; ++i)
	{
		new_mats[plan->prim_plans[i].material_data_index] = plan->prim_plans[i].material;
	}

	a->free_func(a->user_data, data->buffers);
	a->free_func(a->user_data, data->buffer_views);
	a->free_func(a->user_data, data->accessors);
	a->free_func(a->user_data, data->materials);
	data->buffers = new_buffers;
	data->buffer_views = new_views;
	data->accessors = new_accs;
	data->materials = new_mats;
	data->buffers_count = old_buf_count + 1;
	data->buffer_views_count = old_view_count + plan->add_views;
	data->accessors_count = old_acc_count + plan->add_accessors;
	data->materials_count = old_mat_count + plan->add_materials;
	data->bin = blob;
	data->bin_size = total;

	/* Every view's payload now lives in the single consolidated blob, so all
	 * views (old and new) reference buffer 0. Old buffer objects are kept in
	 * the array purely so cgltf_free still releases their backing storage. */
	for (cgltf_size i = 0; i < old_view_count; ++i)
	{
		cgltf_buffer_view* bv = &data->buffer_views[i];
		bv->buffer = &data->buffers[0];
		if (bv->has_meshopt_compression)
		{
			bv->meshopt_compression.buffer = &data->buffers[0];
		}
	}
	for (cgltf_size i = 0; i < plan->new_accessor_count; ++i)
	{
		data->buffer_views[plan->new_accessors[i].view_index].buffer =
			&data->buffers[0];
	}

	/* Accessor -> buffer view pointers (indices unchanged for old accessors). */
	for (cgltf_size i = 0; i < old_acc_count; ++i)
	{
		cgltf_accessor* ac = &data->accessors[i];
		ac->buffer_view = sn->acc_views[i] == (cgltf_size)-1 ? NULL
			: &data->buffer_views[sn->acc_views[i]];
		if (ac->is_sparse)
		{
			ac->sparse.indices_buffer_view = sn->acc_sparse_idx[i] == (cgltf_size)-1 ? NULL
				: &data->buffer_views[sn->acc_sparse_idx[i]];
			ac->sparse.values_buffer_view = sn->acc_sparse_val[i] == (cgltf_size)-1 ? NULL
				: &data->buffer_views[sn->acc_sparse_val[i]];
		}
	}
	for (cgltf_size i = 0; i < plan->new_accessor_count; ++i)
	{
		bake_new_accessor* na = &plan->new_accessors[i];
		data->accessors[na->data_index].buffer_view =
			&data->buffer_views[na->view_index];
	}

	/* Images. */
	for (cgltf_size i = 0; i < data->images_count; ++i)
	{
		data->images[i].buffer_view = sn->image_views[i] == (cgltf_size)-1 ? NULL
			: &data->buffer_views[sn->image_views[i]];
	}

	/* Re-stitch every accessor / material pointer held outside the arrays.
	 * All indices were snapshotted while the old arrays were still alive. */
	cgltf_size pi = 0;
	for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
	{
		cgltf_mesh* mesh = &data->meshes[mi];
		for (cgltf_size q = 0; q < mesh->primitives_count; ++q, ++pi)
		{
			cgltf_primitive* prim = &mesh->primitives[q];
			bake_snapshot* s = &sn->prims[pi];
			if (s->prim_indices_acc != (cgltf_size)-1)
			{
				prim->indices = &data->accessors[s->prim_indices_acc];
			}
			for (cgltf_size k = 0; k < s->prim_attr_count; ++k)
			{
				prim->attributes[k].data = &data->accessors[s->prim_attr_acc[k]];
			}
			if (s->prim_material != (cgltf_size)-1)
			{
				prim->material = &data->materials[s->prim_material];
			}
			cgltf_size flat = 0;
			for (cgltf_size t = 0; t < prim->targets_count; ++t)
			{
				for (cgltf_size m = 0; m < prim->targets[t].attributes_count; ++m, ++flat)
				{
					prim->targets[t].attributes[m].data =
						&data->accessors[s->target_acc[flat]];
				}
			}
			if (prim->has_draco_mesh_compression)
			{
				for (cgltf_size m = 0; m < s->draco_acc_count; ++m)
				{
					prim->draco_mesh_compression.attributes[m].data =
						&data->accessors[s->draco_acc[m]];
				}
				if (s->draco_view != (cgltf_size)-1)
				{
					prim->draco_mesh_compression.buffer_view =
						&data->buffer_views[s->draco_view];
				}
			}
			for (cgltf_size k = 0; k < s->mapping_count; ++k)
			{
				if (s->mapping_material[k] != (cgltf_size)-1)
				{
					prim->mappings[k].material =
						&data->materials[s->mapping_material[k]];
				}
			}
		}
	}

	cgltf_size ni = 0;
	for (cgltf_size i = 0; i < data->nodes_count; ++i)
	{
		cgltf_node* node = &data->nodes[i];
		if (!node->has_mesh_gpu_instancing)
		{
			continue;
		}
		bake_snapshot* s = &sn->nodes[ni++];
		for (cgltf_size k = 0; k < s->node_inst_count; ++k)
		{
			node->mesh_gpu_instancing.attributes[k].data =
				&data->accessors[s->node_inst_acc[k]];
		}
	}
	for (cgltf_size i = 0; i < data->skins_count; ++i)
	{
		if (sn->skins[i].skin_ibm != (cgltf_size)-1)
		{
			data->skins[i].inverse_bind_matrices =
				&data->accessors[sn->skins[i].skin_ibm];
		}
	}
	cgltf_size ai = 0;
	for (cgltf_size i = 0; i < data->animations_count; ++i)
	{
		for (cgltf_size k = 0; k < data->animations[i].samplers_count; ++k, ++ai)
		{
			cgltf_animation_sampler* sm = &data->animations[i].samplers[k];
			if (sn->anims[ai].anim_input != (cgltf_size)-1)
			{
				sm->input = &data->accessors[sn->anims[ai].anim_input];
			}
			if (sn->anims[ai].anim_output != (cgltf_size)-1)
			{
				sm->output = &data->accessors[sn->anims[ai].anim_output];
			}
		}
	}

	/* Apply the primitive edits. */
	for (cgltf_size pi2 = 0; pi2 < plan->prim_plan_count; ++pi2)
	{
		bake_prim_plan* pp = &plan->prim_plans[pi2];
		cgltf_primitive* prim = pp->prim;

		cgltf_attribute* attrs = prim_attr_arrays[pi2];
		for (cgltf_size i = 0; i < pp->attributes_count; ++i)
		{
			attrs[i].type = pp->attributes[i].type;
			attrs[i].index = pp->attributes[i].index;
			attrs[i].name = pp->attributes[i].name;
			attrs[i].data = &data->accessors[pp->attributes[i].accessor_data_index];
		}
		for (cgltf_size i = 0; i < prim->attributes_count; ++i)
		{
			a->free_func(a->user_data, prim->attributes[i].name);
		}
		a->free_func(a->user_data, prim->attributes);
		prim->attributes = attrs;
		prim->attributes_count = pp->attributes_count;
		prim->indices = &data->accessors[pp->index_accessor_data_index];
		prim->material = &data->materials[pp->material_data_index];

		for (cgltf_size e = 0; e < pp->view_edit_count; ++e)
		{
			cgltf_texture_view* v = bake_material_view(prim->material,
				pp->view_edits[e].kind);
			if (v)
			{
				v->texcoord = pp->view_edits[e].dst_texcoord;
				v->has_transform = 0;
				memset(&v->transform, 0, sizeof(v->transform));
			}
		}

		/* Names and the material clone name now belong to cgltf_data. */
		for (cgltf_size i = 0; i < pp->attributes_count; ++i)
		{
			owned_discard(owned, pp->attributes[i].name);
		}
		owned_discard(owned, pp->material.name);
	}

	/* The consolidated blob now belongs to the new cgltf_buffer. */
	owned_discard(owned, plan->blob.data);
	a->free_func(a->user_data, old_offsets);

	/* Original materials are now orphaned (every primitive that referenced one
	 * was switched to its per-primitive clone). Strip the transform extension
	 * from them as well so the rewritten file no longer mentions
	 * KHR_texture_transform anywhere; the source UV sets still exist. */
	for (cgltf_size mi = 0; mi < old_mat_count; ++mi)
	{
		cgltf_material* m = &data->materials[mi];
		cgltf_texture_view* views[BAKE_SLOT_COUNT];
		if (m->has_pbr_metallic_roughness)
		{
			views[0] = &m->pbr_metallic_roughness.base_color_texture;
			views[1] = &m->pbr_metallic_roughness.metallic_roughness_texture;
		}
		else
		{
			views[0] = NULL;
			views[1] = NULL;
		}
		views[2] = &m->occlusion_texture;
		views[3] = &m->emissive_texture;
		views[4] = &m->normal_texture;
		for (int k = 0; k < BAKE_SLOT_COUNT; ++k)
		{
			if (views[k] && views[k]->has_transform)
			{
				if (views[k]->transform.has_texcoord)
				{
					views[k]->texcoord = views[k]->transform.texcoord;
				}
				views[k]->has_transform = 0;
				memset(&views[k]->transform, 0, sizeof(views[k]->transform));
			}
		}
	}
	return cgltf_uv_bake_result_success;
}

/* ---- driver -------------------------------------------------------------- */

cgltf_uv_bake_result cgltf_uv_bake(cgltf_data* data, const cgltf_uv_bake_options* options)
{
	if (!data)
	{
		return cgltf_uv_bake_result_invalid_argument;
	}

	bake_allocator alloc;
	if (!data->memory.alloc_func || !data->memory.free_func)
	{
		alloc.alloc_func = bake_default_alloc;
		alloc.free_func = bake_default_free;
		alloc.user_data = NULL;
	}
	else
	{
		alloc.alloc_func = data->memory.alloc_func;
		alloc.free_func = data->memory.free_func;
		alloc.user_data = data->memory.user_data;
	}

	bake_owned owned;
	cgltf_uv_bake_result r = owned_init(&owned, &alloc);
	if (r != cgltf_uv_bake_result_success)
	{
		return r;
	}

	bake_plan plan;
	memset(&plan, 0, sizeof(plan));
	plan.alloc = &alloc;
	plan.owned = &owned;
	plan.data = data;
	plan.max_texcoord = options && options->max_texcoord_index > 0
		? options->max_texcoord_index : CGLTF_UV_BAKE_MAX_TEXCOORD;
	if (plan.max_texcoord > CGLTF_UV_BAKE_MAX_TEXCOORD)
	{
		plan.max_texcoord = CGLTF_UV_BAKE_MAX_TEXCOORD;
	}

	/* Meshes referenced by a skinned node are out of scope. */
	cgltf_bool* skinned_mesh = (cgltf_bool*)bake_alloc(&alloc,
		(data->meshes_count ? data->meshes_count : 1) * sizeof(cgltf_bool));
	if (!skinned_mesh)
	{
		owned_release_all(&owned);
		return cgltf_uv_bake_result_out_of_memory;
	}
	memset(skinned_mesh, 0, data->meshes_count * sizeof(cgltf_bool));
	r = owned_add(&owned, skinned_mesh);
	if (r != cgltf_uv_bake_result_success)
	{
		owned_release_all(&owned);
		return r;
	}
	for (cgltf_size ni = 0; ni < data->nodes_count; ++ni)
	{
		cgltf_node* node = &data->nodes[ni];
		if (node->skin && node->mesh)
		{
			for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
			{
				if (&data->meshes[mi] == node->mesh)
				{
					skinned_mesh[mi] = 1;
				}
			}
		}
	}

	/* Only original materials are candidates; clones are appended later. */
	cgltf_size original_materials = data->materials_count;
	for (cgltf_size mi = 0; mi < original_materials; ++mi)
	{
		cgltf_material* mat = &data->materials[mi];
		bake_slot slots[8];
		cgltf_size slot_count = 0;
		bake_collect_slots(mat, slots, &slot_count);
		if (slot_count == 0)
		{
			continue;
		}

		for (cgltf_size mesh_i = 0; mesh_i < data->meshes_count; ++mesh_i)
		{
			cgltf_mesh* mesh = &data->meshes[mesh_i];
			if (skinned_mesh[mesh_i])
			{
				owned_release_all(&owned);
				return cgltf_uv_bake_result_unsupported_primitive;
			}
			for (cgltf_size pi = 0; pi < mesh->primitives_count; ++pi)
			{
				cgltf_primitive* prim = &mesh->primitives[pi];
				if (prim->material != mat)
				{
					continue;
				}
				r = bake_plan_primitive(&plan, mesh, prim, mesh_i, pi,
					slots, slot_count);
				if (r != cgltf_uv_bake_result_success)
				{
					alloc.free_func(alloc.user_data, plan.blob.data);
					owned_release_all(&owned);
					return r;
				}
			}
		}
	}

	if (plan.prim_plan_count == 0)
	{
		alloc.free_func(alloc.user_data, plan.blob.data);
		owned_release_all(&owned);
		return cgltf_uv_bake_result_success;
	}

	bake_snapshots snapshots;
	r = bake_take_snapshots(&plan, &snapshots);
	if (r != cgltf_uv_bake_result_success)
	{
		alloc.free_func(alloc.user_data, plan.blob.data);
		owned_release_all(&owned);
		return r;
	}

	/* Build the optional report before the commit point so even an allocation
	 * failure here leaves the input untouched. It is handed to the caller only
	 * after a successful commit. */
	cgltf_uv_bake_report* report = NULL;
	if (options && options->report)
	{
		cgltf_size total_corners = 0;
		for (cgltf_size i = 0; i < plan.prim_plan_count; ++i)
		{
			total_corners += plan.prim_plans[i].corner_count;
		}
		report = (cgltf_uv_bake_report*)malloc(sizeof(cgltf_uv_bake_report));
		cgltf_uv_bake_corner* rows = report ? (cgltf_uv_bake_corner*)malloc(
			(total_corners ? total_corners : 1) * sizeof(cgltf_uv_bake_corner)) : NULL;
		if (!report || !rows)
		{
			free(report);
			free(rows);
			bake_free_snapshots(&alloc, data, &snapshots);
			alloc.free_func(alloc.user_data, plan.blob.data);
			owned_release_all(&owned);
			return cgltf_uv_bake_result_out_of_memory;
		}
		report->corners = rows;
		report->corner_count = total_corners;
		cgltf_size w = 0;
		for (cgltf_size i = 0; i < plan.prim_plan_count; ++i)
		{
			bake_prim_plan* pp = &plan.prim_plans[i];
			for (cgltf_size c = 0; c < pp->corner_count; ++c, ++w)
			{
				rows[w].mesh_index = pp->mesh_index;
				rows[w].primitive_index = pp->primitive_index;
				rows[w].corner = c;
				rows[w].source_corner = c;
				rows[w].output_vertex = pp->output_vertex[c];
				rows[w].source_vertex = pp->source_vertex[c];
			}
		}
	}

	r = bake_commit(&plan, &snapshots);
	if (r == cgltf_uv_bake_result_success)
	{
		data->file_type = cgltf_file_type_glb;
		if (options && options->report)
		{
			*options->report = report;
		}
		else
		{
			cgltf_uv_bake_free_report(report);
		}
	}
	else
	{
		cgltf_uv_bake_free_report(report);
	}

	bake_free_snapshots(&alloc, data, &snapshots);
	alloc.free_func(alloc.user_data, plan.blob.data);
	owned_release_all(&owned);
	return r;
}

void cgltf_uv_bake_free_report(cgltf_uv_bake_report* report)
{
	if (!report)
	{
		return;
	}
	free(report->corners);
	free(report);
}

#endif /* CGLTF_UV_BAKE_IMPLEMENTATION */
