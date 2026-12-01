/*
 * Regression entry for the KHR_texture_transform -> TEXCOORD bake.
 *
 * One translation unit, no local main(): the shared task_review driver supplies
 * main() and walks task_cases across the normal / boundary / compatibility
 * groups. Every assertion goes through TASK_CHECK.
 */
/* cgltf.h's implementation section is not include-guarded, so it must be
 * pulled in exactly once. cgltf_write.h includes cgltf.h itself, so defining
 * both implementation macros and including only the writer header emits both
 * implementations in a single pass. */
#define CGLTF_IMPLEMENTATION
#define CGLTF_WRITE_IMPLEMENTATION
#include "cgltf_write.h"

/* The build also compiles cgltf_uv_bake.c as its own translation unit, so pull
 * in only the declarations here to avoid duplicate symbol definitions. */
#define CGLTF_UV_BAKE_NO_IMPLEMENTATION
#include "cgltf_uv_bake.c"

#include "task_review/check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ utils */

static int nearly(float a, float b)
{
	float d = fabsf(a - b);
	return d <= 1e-5f + 1e-5f * fabsf(b);
}

static int nearly_v3(const float a[3], const float b[3])
{
	return nearly(a[0], b[0]) && nearly(a[1], b[1]) && nearly(a[2], b[2]);
}

typedef struct
{
	unsigned char* data;
	cgltf_size size;
	cgltf_size cap;
} bin_builder;

static void bin_init(bin_builder* b)
{
	memset(b, 0, sizeof(*b));
}

static void bin_reserve(bin_builder* b, cgltf_size extra)
{
	if (b->size + extra <= b->cap)
	{
		return;
	}
	cgltf_size cap = b->cap ? b->cap : 64;
	while (cap < b->size + extra)
	{
		cap *= 2;
	}
	b->data = (unsigned char*)realloc(b->data, cap);
	b->cap = cap;
}

static void bin_align4(bin_builder* b)
{
	while (b->size & 3u)
	{
		bin_reserve(b, 1);
		b->data[b->size++] = 0;
	}
}

static cgltf_size bin_put(bin_builder* b, const void* p, cgltf_size n)
{
	bin_align4(b);
	cgltf_size off = b->size;
	bin_reserve(b, n);
	memcpy(b->data + off, p, n);
	b->size = off + n;
	return off;
}

static cgltf_size bin_put_floats(bin_builder* b, const float* v, cgltf_size n)
{
	return bin_put(b, v, n * sizeof(float));
}

static cgltf_size bin_put_ushorts(bin_builder* b, const unsigned short* v, cgltf_size n)
{
	return bin_put(b, v, n * sizeof(unsigned short));
}

static cgltf_size bin_put_bytes(bin_builder* b, const signed char* v, cgltf_size n)
{
	/* byte views are packed back-to-back; alignment handled by the next view. */
	cgltf_size off = b->size;
	bin_reserve(b, n);
	memcpy(b->data + off, v, n);
	b->size = off + n;
	return off;
}

/* Assemble a GLB in memory. */
static unsigned char* make_glb(const char* json, cgltf_size json_len,
	const unsigned char* bin, cgltf_size bin_len, cgltf_size* out_len)
{
	cgltf_size jpad = (4 - json_len % 4) % 4;
	cgltf_size bpad = (4 - bin_len % 4) % 4;
	cgltf_size total = 12 + 8 + json_len + jpad + 8 + bin_len + bpad;
	unsigned char* out = (unsigned char*)malloc(total);
	cgltf_size w = 0;
	memcpy(out + w, "glTF", 4); w += 4;
	unsigned int v = 2; memcpy(out + w, &v, 4); w += 4;
	memcpy(out + w, &total, 4); w += 4;
	unsigned int jlen = (unsigned int)(json_len + jpad);
	memcpy(out + w, &jlen, 4); w += 4;
	memcpy(out + w, "JSON", 4); w += 4;
	memcpy(out + w, json, json_len); w += json_len;
	for (cgltf_size i = 0; i < jpad; ++i) out[w++] = ' ';
	unsigned int blen = (unsigned int)(bin_len + bpad);
	memcpy(out + w, &blen, 4); w += 4;
	memcpy(out + w, "BIN\0", 4); w += 4;
	memcpy(out + w, bin, bin_len); w += bin_len;
	for (cgltf_size i = 0; i < bpad; ++i) out[w++] = 0;
	*out_len = total;
	return out;
}

/* In-memory cgltf_parse() aliases the caller's bytes (data->bin points into
 * the GLB buffer); the backing store must outlive the cgltf_data. Each model
 * built here records its bytes in g_backing and the test frees them after
 * cgltf_free(). */
static unsigned char* g_backing = NULL;

static cgltf_data* parse_glb_bytes(const unsigned char* bytes, cgltf_size len)
{
	cgltf_options opt;
	memset(&opt, 0, sizeof(opt));
	/* Keep an owned copy because cgltf aliases the binary chunk. */
	g_backing = (unsigned char*)malloc(len);
	memcpy(g_backing, bytes, len);
	cgltf_data* d = NULL;
	if (cgltf_parse(&opt, g_backing, len, &d) != cgltf_result_success)
	{
		free(g_backing);
		g_backing = NULL;
		return NULL;
	}
	if (cgltf_load_buffers(&opt, d, NULL) != cgltf_result_success)
	{
		cgltf_free(d);
		free(g_backing);
		g_backing = NULL;
		return NULL;
	}
	return d;
}

static cgltf_data* roundtrip_glb(cgltf_data* d, char* pathbuf, cgltf_size pathcap)
{
	const char* tmp = getenv("TMPDIR");
	if (!tmp) tmp = "/tmp";
	snprintf(pathbuf, pathcap, "%s/uvbake_rt_%d.glb", tmp, (int)rand());
	cgltf_options opt;
	memset(&opt, 0, sizeof(opt));
	opt.type = cgltf_file_type_glb;
	if (cgltf_write_file(&opt, pathbuf, d) != cgltf_result_success)
	{
		return NULL;
	}
	cgltf_data* nd = NULL;
	if (cgltf_parse_file(&opt, pathbuf, &nd) != cgltf_result_success)
	{
		return NULL;
	}
	if (cgltf_load_buffers(&opt, nd, pathbuf) != cgltf_result_success)
	{
		cgltf_free(nd);
		return NULL;
	}
	return nd;
}

static const cgltf_accessor* semantic(const cgltf_primitive* p,
	cgltf_attribute_type t, cgltf_int idx)
{
	return cgltf_find_accessor(p, t, idx);
}

/* ------------------------------------------------------------- model build */

/*
 * Two meshes share one material that drives all five core texture slots.
 *
 * Mesh A: four vertices, two CCW triangles sharing vertex 0:
 *   T0 = (0,1,2), T1 = (0,3,2). Its UV1 (normalized BYTE) parameterizes the
 *   two triangles with opposite orientation, so the mirrored normal transform
 *   forces the shared vertex 0 into two output vertices of opposite handedness.
 * Mesh B: one triangle whose TEXCOORD_0 is a sparse-only accessor.
 */
static cgltf_data* build_shared_model(void)
{
	bin_builder bb;
	bin_init(&bb);
	cgltf_size off[12];

	/* Mesh A positions (z=0 plane), normals +Z, colors. */
	float posA[12] = {
		0, 0, 0,   1, 0, 0,   0, 1, 0,   1, 1, 0
	};
	float nrmA[12] = {
		0, 0, 1,   0, 0, 1,   0, 0, 1,   0, 0, 1
	};
	float colA[12] = {
		0.1f, 0.2f, 0.3f,
		0.4f, 0.5f, 0.6f,
		0.7f, 0.8f, 0.9f,
		0.2f, 0.4f, 0.6f
	};
	float uv0A[8] = {
		0.0f, 0.0f,   1.0f, 0.0f,   0.0f, 1.0f,   1.0f, 1.0f
	};
	/* Normalized BYTE UV1: v3 has a negative U so the two source UV triangles
	 * wind in opposite directions. */
	signed char uv1A[8] = {
		0, 0,    64, 0,    0, 64,    -64, 0
	};
	unsigned short idxA[6] = { 0, 1, 2,   0, 3, 2 };

	off[0] = bin_put_floats(&bb, posA, 12);
	off[1] = bin_put_floats(&bb, nrmA, 12);
	off[2] = bin_put_floats(&bb, colA, 12);
	off[3] = bin_put_floats(&bb, uv0A, 8);
	off[4] = bin_put_bytes(&bb, uv1A, 8);
	bin_align4(&bb);
	off[5] = bin_put_ushorts(&bb, idxA, 6);

	/* Mesh B: one triangle. */
	float posB[9] = { 0, 0, 0,   1, 0, 0,   0, 1, 0 };
	float nrmB[9] = { 0, 0, 1,   0, 0, 1,   0, 0, 1 };
	float uv1B[6] = { 0.1f, 0.1f,   0.9f, 0.1f,   0.1f, 0.9f };
	unsigned short sparseIdx[3] = { 0, 1, 2 };
	/* Sparse-only TEXCOORD_0 values (base accessor has no buffer view). */
	float sparseVal[6] = { 0.2f, 0.2f,   0.8f, 0.2f,   0.2f, 0.8f };
	unsigned short idxB[3] = { 0, 1, 2 };

	off[6] = bin_put_floats(&bb, posB, 9);
	off[7] = bin_put_floats(&bb, nrmB, 9);
	off[8] = bin_put_floats(&bb, uv1B, 6);
	off[9] = bin_put_ushorts(&bb, sparseIdx, 3);
	bin_align4(&bb);
	off[10] = bin_put_floats(&bb, sparseVal, 6);
	off[11] = bin_put_ushorts(&bb, idxB, 3);
	bin_align4(&bb);

	char json[4096];
	int n = snprintf(json, sizeof(json),
		"{"
		"\"asset\":{\"version\":\"2.0\"},"
		"\"extensionsUsed\":[\"KHR_texture_transform\"],"
		"\"extensionsRequired\":[\"KHR_texture_transform\"],"
		"\"buffers\":[{\"byteLength\":%zu}],"
		"\"bufferViews\":["
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":48},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":48},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":48},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":32},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":8,\"target\":34962},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":12,\"target\":34963},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":36},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":36},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":24},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":6},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":24},"
		"{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":6,\"target\":34963}"
		"],"
		"\"accessors\":["
		"{\"componentType\":5126,\"type\":\"VEC3\",\"count\":4,\"bufferView\":0,\"byteOffset\":0},"
		"{\"componentType\":5126,\"type\":\"VEC3\",\"count\":4,\"bufferView\":1},"
		"{\"componentType\":5126,\"type\":\"VEC3\",\"count\":4,\"bufferView\":2},"
		"{\"componentType\":5126,\"type\":\"VEC2\",\"count\":4,\"bufferView\":3},"
		"{\"componentType\":5120,\"normalized\":true,\"type\":\"VEC2\",\"count\":4,\"bufferView\":4},"
		"{\"componentType\":5123,\"type\":\"SCALAR\",\"count\":6,\"bufferView\":5},"
		"{\"componentType\":5126,\"type\":\"VEC3\",\"count\":3,\"bufferView\":6},"
		"{\"componentType\":5126,\"type\":\"VEC3\",\"count\":3,\"bufferView\":7},"
		"{\"componentType\":5126,\"type\":\"VEC2\",\"count\":3,\"bufferView\":8},"
		"{\"componentType\":5126,\"type\":\"VEC2\",\"count\":3,\"sparse\":{"
		"\"count\":3,\"indices\":{\"bufferView\":9,\"componentType\":5123},"
		"\"values\":{\"bufferView\":10}}},"
		"{\"componentType\":5123,\"type\":\"SCALAR\",\"count\":3,\"bufferView\":11}"
		"],"
		"\"textures\":[{},{},{},{},{}],"
		"\"materials\":[{"
		"\"pbrMetallicRoughness\":{"
		"\"baseColorTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{"
		"\"KHR_texture_transform\":{\"texCoord\":1,\"offset\":[0.1,0.2],\"scale\":[-1,1]}}},"
		"\"metallicRoughnessTexture\":{\"index\":1,\"texCoord\":0,\"extensions\":{"
		"\"KHR_texture_transform\":{\"texCoord\":1,\"scale\":[2,2]}}}"
		"},"
		"\"occlusionTexture\":{\"index\":2,\"texCoord\":0,\"extensions\":{"
		"\"KHR_texture_transform\":{\"offset\":[0.3,0.3]}}},"
		"\"emissiveTexture\":{\"index\":3,\"texCoord\":0,\"extensions\":{"
		"\"KHR_texture_transform\":{\"offset\":[0.3,0.3]}}},"
		"\"normalTexture\":{\"index\":4,\"texCoord\":0,\"extensions\":{"
		"\"KHR_texture_transform\":{\"texCoord\":1,\"offset\":[0.1,0.2],\"scale\":[-1,1]}}}"
		"}],"
		"\"meshes\":["
		"{\"primitives\":[{\"attributes\":{"
		"\"POSITION\":0,\"NORMAL\":1,\"COLOR_0\":2,\"TEXCOORD_0\":3,\"TEXCOORD_1\":4},"
		"\"indices\":5,\"material\":0}]},"
		"{\"primitives\":[{\"attributes\":{"
		"\"POSITION\":6,\"NORMAL\":7,\"TEXCOORD_0\":9,\"TEXCOORD_1\":8},"
		"\"indices\":10,\"material\":0}]}"
		"],"
		"\"nodes\":[{\"mesh\":0},{\"mesh\":1}],"
		"\"scenes\":[{\"nodes\":[0,1]}],\"scene\":0"
		"}",
		(size_t)bb.size,
		off[0], off[1], off[2], off[3], off[4], off[5],
		off[6], off[7], off[8], off[9], off[10], off[11]);
	(void)n;

	cgltf_size glb_len;
	unsigned char* glb = make_glb(json, (cgltf_size)strlen(json), bb.data, bb.size, &glb_len);
	cgltf_data* d = parse_glb_bytes(glb, glb_len);
	free(glb);
	free(bb.data);
	return d;
}

/* Release a model produced by parse_glb_bytes (backing copy included). */
static void free_model(cgltf_data* d)
{
	cgltf_free(d);
	free(g_backing);
	g_backing = NULL;
}

/* --------------------------------------------------------------- normal */

static int case_normal_bake_and_roundtrip(void)
{
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);
	cgltf_primitive* pa = &d->meshes[0].primitives[0];
	cgltf_primitive* pb = &d->meshes[1].primitives[0];
	TASK_CHECK(pa->material == pb->material);
	cgltf_material* orig_mat = pa->material;

	/* Snapshot source positions/normals/indices for preservation checks. */
	cgltf_size in_index_count = pa->indices->count;
	TASK_CHECK(in_index_count == 6);
	cgltf_size src_idx[6];
	for (cgltf_size i = 0; i < 6; ++i)
	{
		src_idx[i] = cgltf_accessor_read_index(pa->indices, i);
	}
	float src_pos[4][3];
	for (cgltf_size i = 0; i < 4; ++i)
	{
		TASK_CHECK(cgltf_accessor_read_float(semantic(pa, cgltf_attribute_type_position, 0),
			i, src_pos[i], 3));
	}
	/* Snapshot the original normalized-BYTE UV1 before the bake rewrites the
	 * primitive; the post-bake TEXCOORD_1 is a duplicated, output-indexed set. */
	float src_uv1[4][2];
	for (cgltf_size i = 0; i < 4; ++i)
	{
		TASK_CHECK(cgltf_accessor_read_float(semantic(pa, cgltf_attribute_type_texcoord, 1),
			i, src_uv1[i], 2));
	}
	/* Spot-check normalized signed decode: +64 -> ~0.504, -64 -> ~-0.504. */
	TASK_CHECK(nearly(src_uv1[1][0], 64.0f / 127.0f));
	TASK_CHECK(nearly(src_uv1[3][0], -64.0f / 127.0f));

	cgltf_uv_bake_options bo;
	memset(&bo, 0, sizeof(bo));
	cgltf_uv_bake_report* report = NULL;
	bo.report = &report;

	cgltf_uv_bake_result br = cgltf_uv_bake(d, &bo);
	TASK_CHECK(br == cgltf_uv_bake_result_success);
	TASK_CHECK(report != NULL);
	/* The in-memory post-bake document is structurally valid. */
	TASK_CHECK(cgltf_validate(d) == cgltf_result_success);

	/* Each primitive got its own material clone; the shared material did not
	 * get mutated in a way that broke the second primitive. */
	TASK_CHECK(pa->material != pb->material);
	TASK_CHECK(pa->material != orig_mat);
	TASK_CHECK(pb->material != orig_mat);

	/* All transformed views lost the extension and point at fresh channels. */
	cgltf_texture_view* va[5] = {
		&pa->material->pbr_metallic_roughness.base_color_texture,
		&pa->material->pbr_metallic_roughness.metallic_roughness_texture,
		&pa->material->occlusion_texture,
		&pa->material->emissive_texture,
		&pa->material->normal_texture
	};
	for (int i = 0; i < 5; ++i)
	{
		TASK_CHECK(va[i]->has_transform == 0);
		TASK_CHECK(va[i]->texcoord >= 2);
	}
	/* base color and normal share an effective coord+transform -> one channel. */
	TASK_CHECK(va[0]->texcoord == va[4]->texcoord);
	/* occlusion and emissive share as well. */
	TASK_CHECK(va[2]->texcoord == va[3]->texcoord);
	/* metallic-roughness differs -> its own channel. */
	TASK_CHECK(va[1]->texcoord != va[0]->texcoord);
	TASK_CHECK(va[1]->texcoord != va[2]->texcoord);

	/* Original UV sets survive alongside the new channels. */
	TASK_CHECK(semantic(pa, cgltf_attribute_type_texcoord, 0) != NULL);
	TASK_CHECK(semantic(pa, cgltf_attribute_type_texcoord, 1) != NULL);

	/* Triangle count and corner order preserved; provenance is identity. */
	TASK_CHECK(pa->indices->count == in_index_count);
	cgltf_size out_idx[6];
	for (cgltf_size i = 0; i < 6; ++i)
	{
		out_idx[i] = cgltf_accessor_read_index(pa->indices, i);
	}
	TASK_CHECK(report->corner_count >= 6);
	cgltf_size rep_a = 0;
	for (cgltf_size i = 0; i < report->corner_count; ++i)
	{
		if (report->corners[i].mesh_index == 0 &&
			report->corners[i].primitive_index == 0)
		{
			TASK_CHECK(report->corners[i].source_corner == report->corners[i].corner);
			++rep_a;
		}
	}
	TASK_CHECK(rep_a == 6);

	/* Positions and normals are preserved per output corner (same triangle
	 * order and winding, since corner order and geometry are unchanged). */
	const cgltf_accessor* out_pos = semantic(pa, cgltf_attribute_type_position, 0);
	const cgltf_accessor* out_nrm = semantic(pa, cgltf_attribute_type_normal, 0);
	for (cgltf_size i = 0; i < 6; ++i)
	{
		float p[3], n[3];
		TASK_CHECK(cgltf_accessor_read_float(out_pos, out_idx[i], p, 3));
		TASK_CHECK(cgltf_accessor_read_float(out_nrm, out_idx[i], n, 3));
		TASK_CHECK(nearly_v3(p, src_pos[src_idx[i]]));
		TASK_CHECK(nearly_v3(n, (float[3]){ 0, 0, 1 }));
	}

	/* The shared source vertex 0 splits into two output vertices because the
	 * two triangles demand opposite tangent handedness. */
	cgltf_size v0_out[2] = { (cgltf_size)-1, (cgltf_size)-1 };
	int v0_n = 0;
	for (cgltf_size i = 0; i < 6; ++i)
	{
		cgltf_size sv = (cgltf_size)-1;
		for (cgltf_size r = 0; r < report->corner_count; ++r)
		{
			if (report->corners[r].mesh_index == 0 &&
				report->corners[r].primitive_index == 0 &&
				report->corners[r].corner == i)
			{
				sv = report->corners[r].source_vertex;
			}
		}
		if (sv == 0)
		{
			cgltf_size ov = out_idx[i];
			int seen = 0;
			for (int k = 0; k < v0_n; ++k) seen |= (v0_out[k] == ov);
			TASK_CHECK(v0_n < 2 || seen);
			if (!seen)
			{
				TASK_CHECK(v0_n < 2);
				v0_out[v0_n++] = ov;
			}
		}
	}
	TASK_CHECK(v0_n == 2);

	/* The two copies keep identical position/color but opposite tangent w. */
	const cgltf_accessor* out_tan = semantic(pa, cgltf_attribute_type_tangent, 0);
	const cgltf_accessor* out_col = semantic(pa, cgltf_attribute_type_color, 0);
	TASK_CHECK(out_tan != NULL && out_col != NULL);
	float tan0[4], tan1[4], col0[3], col1[3], p0[3], p1[3];
	TASK_CHECK(cgltf_accessor_read_float(out_tan, v0_out[0], tan0, 4));
	TASK_CHECK(cgltf_accessor_read_float(out_tan, v0_out[1], tan1, 4));
	TASK_CHECK(tan0[3] == -tan1[3]);
	TASK_CHECK(tan0[3] == 1.0f || tan0[3] == -1.0f);
	TASK_CHECK(cgltf_accessor_read_float(out_col, v0_out[0], col0, 3));
	TASK_CHECK(cgltf_accessor_read_float(out_col, v0_out[1], col1, 3));
	TASK_CHECK(nearly_v3(col0, col1));
	TASK_CHECK(nearly_v3(col0, (float[3]){ 0.1f, 0.2f, 0.3f }));
	TASK_CHECK(cgltf_accessor_read_float(out_pos, v0_out[0], p0, 3));
	TASK_CHECK(cgltf_accessor_read_float(out_pos, v0_out[1], p1, 3));
	TASK_CHECK(nearly_v3(p0, p1));

	/* The baked normal/baseColor channel equals mirror(offset + M*UV1), where
	 * UV1 is the pre-bake normalized-BYTE snapshot keyed by source vertex. */
	const cgltf_accessor* baked_mirror = semantic(pa,
		cgltf_attribute_type_texcoord, va[4]->texcoord);
	TASK_CHECK(baked_mirror != NULL);
	/* Original UV sets remain available after the bake. */
	TASK_CHECK(semantic(pa, cgltf_attribute_type_texcoord, 1) != NULL);
	for (cgltf_size ov = 0; ov < out_pos->count; ++ov)
	{
		/* Recover the source vertex of this output vertex via the report. */
		cgltf_size sv = (cgltf_size)-1;
		for (cgltf_size r = 0; r < report->corner_count; ++r)
		{
			if (report->corners[r].mesh_index == 0 &&
				report->corners[r].primitive_index == 0 &&
				report->corners[r].output_vertex == ov)
			{
				sv = report->corners[r].source_vertex;
				break;
			}
		}
		TASK_CHECK(sv != (cgltf_size)-1 && sv < 4);
		float got[2];
		TASK_CHECK(cgltf_accessor_read_float(baked_mirror, ov, got, 2));
		TASK_CHECK(nearly(got[0], 0.1f - src_uv1[sv][0]));
		TASK_CHECK(nearly(got[1], 0.2f + src_uv1[sv][1]));
	}

	/* Write back and re-read: extension gone, data still self-consistent. */
	char path[256];
	cgltf_data* rd = roundtrip_glb(d, path, sizeof(path));
	TASK_CHECK(rd != NULL);
	TASK_CHECK(rd->meshes_count == 2);
	/* The re-read document passes cgltf's own structural validation. */
	TASK_CHECK(cgltf_validate(rd) == cgltf_result_success);
	/* The serialized GLB must not mention the extension anywhere. */
	FILE* gf = fopen(path, "rb");
	TASK_CHECK(gf != NULL);
	if (gf)
	{
		fseek(gf, 0, SEEK_END);
		long gsz = ftell(gf);
		fseek(gf, 0, SEEK_SET);
		char* gbuf = (char*)malloc((cgltf_size)gsz + 1);
		TASK_CHECK(gbuf != NULL);
		TASK_CHECK(fread(gbuf, 1, (cgltf_size)gsz, gf) == (cgltf_size)gsz);
		gbuf[gsz] = 0;
		fclose(gf);
		TASK_CHECK(strstr(gbuf, "KHR_texture_transform") == NULL);
		free(gbuf);
	}
	/* The rewritten file no longer declares KHR_texture_transform at all. */
	for (cgltf_size ei = 0; ei < rd->extensions_used_count; ++ei)
	{
		TASK_CHECK(strcmp(rd->extensions_used[ei], "KHR_texture_transform") != 0);
	}
	for (cgltf_size ei = 0; ei < rd->extensions_required_count; ++ei)
	{
		TASK_CHECK(strcmp(rd->extensions_required[ei], "KHR_texture_transform") != 0);
	}
	cgltf_primitive* rpa = &rd->meshes[0].primitives[0];
	cgltf_primitive* rpb = &rd->meshes[1].primitives[0];
	TASK_CHECK(rpa->material != rpb->material);
	cgltf_texture_view* rv[5] = {
		&rpa->material->pbr_metallic_roughness.base_color_texture,
		&rpa->material->pbr_metallic_roughness.metallic_roughness_texture,
		&rpa->material->occlusion_texture,
		&rpa->material->emissive_texture,
		&rpa->material->normal_texture
	};
	for (int i = 0; i < 5; ++i)
	{
		TASK_CHECK(rv[i]->has_transform == 0);
		TASK_CHECK(semantic(rpa, cgltf_attribute_type_texcoord, rv[i]->texcoord) != NULL);
	}
	/* Other (original) UV sets remain available after re-reading. */
	TASK_CHECK(semantic(rpa, cgltf_attribute_type_texcoord, 0) != NULL);
	TASK_CHECK(semantic(rpa, cgltf_attribute_type_texcoord, 1) != NULL);
	TASK_CHECK(semantic(rpb, cgltf_attribute_type_texcoord, 0) != NULL);
	TASK_CHECK(semantic(rpb, cgltf_attribute_type_texcoord, 1) != NULL);
	/* Re-read tangent handedness survived the write/read cycle. */
	const cgltf_accessor* rt = semantic(rpa, cgltf_attribute_type_tangent, 0);
	TASK_CHECK(rt != NULL && rt->count == out_tan->count);
	float rt0[4], rt1[4];
	TASK_CHECK(cgltf_accessor_read_float(rt, v0_out[0], rt0, 4));
	TASK_CHECK(cgltf_accessor_read_float(rt, v0_out[1], rt1, 4));
	TASK_CHECK(rt0[3] == -rt1[3]);
	/* Sparse Mesh B coordinates were materialized: baked occlusion channel
	 * equals offset applied to the sparse UV0 values. */
	cgltf_int occ_ch = rpb->material->occlusion_texture.texcoord;
	const cgltf_accessor* b_occ = semantic(rpb,
		cgltf_attribute_type_texcoord, occ_ch);
	TASK_CHECK(b_occ != NULL);
	float expect_sparse[3][2] = {
		{ 0.2f + 0.3f, 0.2f + 0.3f },
		{ 0.8f + 0.3f, 0.2f + 0.3f },
		{ 0.2f + 0.3f, 0.8f + 0.3f }
	};
	for (cgltf_size i = 0; i < 3; ++i)
	{
		float g[2];
		TASK_CHECK(cgltf_accessor_read_float(b_occ, i, g, 2));
		TASK_CHECK(nearly(g[0], expect_sparse[i][0]));
		TASK_CHECK(nearly(g[1], expect_sparse[i][1]));
	}

	remove(path);
	cgltf_uv_bake_free_report(report);
	cgltf_free(rd);
	free_model(d);
	return 0;
}

/* ------------------------------------------------------------- boundary */

static int case_budget_exhausted(void)
{
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);
	cgltf_primitive* pa = &d->meshes[0].primitives[0];
	cgltf_size old_attrs = pa->attributes_count;
	cgltf_size old_accessors = d->accessors_count;
	TASK_CHECK(pa->material->normal_texture.has_transform == 1);

	cgltf_uv_bake_options bo;
	memset(&bo, 0, sizeof(bo));
	/* Caller can only consume TEXCOORD_0/1, both already present; the bake
	 * needs fresh channels and must report an exceeded budget. */
	bo.max_texcoord_index = 1;
	cgltf_uv_bake_result br = cgltf_uv_bake(d, &bo);
	TASK_CHECK(br == cgltf_uv_bake_result_channel_budget);

	/* Input untouched. */
	TASK_CHECK(pa->attributes_count == old_attrs);
	TASK_CHECK(d->accessors_count == old_accessors);
	TASK_CHECK(pa->material->normal_texture.has_transform == 1);
	free_model(d);
	return 0;
}

static int case_illegal_index(void)
{
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);
	cgltf_primitive* pa = &d->meshes[0].primitives[0];
	cgltf_size old_attrs = pa->attributes_count;
	/* Corrupt an index to point past the vertex domain. */
	cgltf_accessor* idx = pa->indices;
	unsigned short* raw = (unsigned short*)cgltf_buffer_view_data(idx->buffer_view);
	raw[0] = 9999;

	cgltf_uv_bake_result br = cgltf_uv_bake(d, NULL);
	TASK_CHECK(br == cgltf_uv_bake_result_invalid_gltf);
	TASK_CHECK(pa->attributes_count == old_attrs);
	TASK_CHECK(pa->material->normal_texture.has_transform == 1);
	free_model(d);
	return 0;
}

static int case_degenerate_normal(void)
{
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);
	cgltf_primitive* pa = &d->meshes[0].primitives[0];
	cgltf_size old_attrs = pa->attributes_count;
	cgltf_accessor* nrm = (cgltf_accessor*)semantic(pa, cgltf_attribute_type_normal, 0);
	float* raw = (float*)cgltf_buffer_view_data(nrm->buffer_view);
	raw[0] = raw[1] = raw[2] = 0.0f; /* zero-length normal */

	cgltf_uv_bake_result br = cgltf_uv_bake(d, NULL);
	TASK_CHECK(br == cgltf_uv_bake_result_degenerate_geometry);
	TASK_CHECK(pa->attributes_count == old_attrs);
	TASK_CHECK(pa->material->normal_texture.has_transform == 1);
	free_model(d);
	return 0;
}

/* -------------------------------------------------------- compatibility */

static int case_unsupported_morph_targets(void)
{
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);
	cgltf_primitive* pa = &d->meshes[0].primitives[0];
	cgltf_size old_attrs = pa->attributes_count;
	/* Synthesize a morph target; the guard must reject before any mutation. */
	pa->targets_count = 1;
	pa->targets = NULL;

	cgltf_uv_bake_result br = cgltf_uv_bake(d, NULL);
	TASK_CHECK(br == cgltf_uv_bake_result_unsupported_primitive);
	TASK_CHECK(pa->attributes_count == old_attrs);
	TASK_CHECK(pa->material->normal_texture.has_transform == 1);

	pa->targets_count = 0;
	free_model(d);
	return 0;
}

static int case_no_transform_is_noop(void)
{
	/* A material without any texture transform must be left untouched. */
	const char* json =
		"{"
		"\"asset\":{\"version\":\"2.0\"},"
		"\"buffers\":[{\"byteLength\":36}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
		"\"accessors\":[{\"componentType\":5126,\"type\":\"VEC3\",\"count\":3,"
		"\"bufferView\":0}],"
		"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
		"\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
	float bin[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
	cgltf_size glb_len;
	unsigned char* glb = make_glb(json, strlen(json),
		(const unsigned char*)bin, sizeof(bin), &glb_len);
	cgltf_data* d = parse_glb_bytes(glb, glb_len);
	free(glb);
	TASK_CHECK(d != NULL);
	cgltf_size old_accessors = d->accessors_count;

	cgltf_uv_bake_result br = cgltf_uv_bake(d, NULL);
	TASK_CHECK(br == cgltf_uv_bake_result_success);
	TASK_CHECK(d->accessors_count == old_accessors);
	free_model(d);
	return 0;
}

static int case_other_material_and_uv_preserved(void)
{
	/* After baking, a second, untransformed material stays usable. */
	cgltf_data* d = build_shared_model();
	TASK_CHECK(d != NULL);

	/* Add a second, transform-free material. Growing the array can relocate it,
	 * so re-stitch every primitive material pointer to the new block exactly
	 * as a parsed multi-material glTF would reference it. */
	cgltf_material* grown = (cgltf_material*)realloc(d->materials,
		(d->materials_count + 1) * sizeof(cgltf_material));
	TASK_CHECK(grown != NULL);
	d->materials = grown;
	memset(&d->materials[d->materials_count], 0, sizeof(cgltf_material));
	cgltf_size plain_index = d->materials_count;
	d->materials_count += 1;
	/* Every primitive originally referenced material 0. */
	for (cgltf_size mi = 0; mi < d->meshes_count; ++mi)
	{
		for (cgltf_size qi = 0; qi < d->meshes[mi].primitives_count; ++qi)
		{
			d->meshes[mi].primitives[qi].material = &d->materials[0];
		}
	}
	d->meshes[1].primitives[0].material = &d->materials[plain_index];

	cgltf_uv_bake_result br = cgltf_uv_bake(d, NULL);
	TASK_CHECK(br == cgltf_uv_bake_result_success);

	/* The bake may relocate the materials array, so address the plain material
	 * by its stable index (clones are appended after the originals). */
	cgltf_material* plain = &d->materials[plain_index];

	/* Mesh B kept the plain material; mesh A was cloned and rewired. */
	TASK_CHECK(d->meshes[1].primitives[0].material == plain);
	TASK_CHECK(d->meshes[0].primitives[0].material != plain);
	TASK_CHECK(d->meshes[0].primitives[0].material->normal_texture.has_transform == 0);

	char path[256];
	cgltf_data* rd = roundtrip_glb(d, path, sizeof(path));
	TASK_CHECK(rd != NULL);
	TASK_CHECK(rd->materials_count == d->materials_count);
	/* Mesh B still renders with its original UV sets. */
	cgltf_primitive* rpb = &rd->meshes[1].primitives[0];
	TASK_CHECK(semantic(rpb, cgltf_attribute_type_texcoord, 0) != NULL);
	TASK_CHECK(semantic(rpb, cgltf_attribute_type_texcoord, 1) != NULL);
	remove(path);
	cgltf_free(rd);
	free_model(d);
	return 0;
}

/* ---------------------------------------------------------------- registry */

const struct task_case task_cases[] = {
	{ "normal", "bake_roundtrip_shared_material", case_normal_bake_and_roundtrip },
	{ "boundary", "channel_budget_exhausted", case_budget_exhausted },
	{ "boundary", "illegal_index_aborts", case_illegal_index },
	{ "boundary", "degenerate_normal_aborts", case_degenerate_normal },
	{ "compatibility", "morph_targets_unsupported", case_unsupported_morph_targets },
	{ "compatibility", "no_transform_noop", case_no_transform_is_noop },
	{ "compatibility", "other_material_and_uv_preserved", case_other_material_and_uv_preserved },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
