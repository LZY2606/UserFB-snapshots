/*
 * Regression tests for cgltf_uv_bake.c: baking KHR_texture_transform into
 * mesh TEXCOORD channels between cgltf read and write.
 *
 * Assertions use TASK_CHECK from task_review/check.h; cases are registered
 * through task_cases/task_case_count (the driver supplies main()).
 */
#define CGLTF_IMPLEMENTATION
#define CGLTF_WRITE_IMPLEMENTATION
#include "cgltf.h"
#undef CGLTF_IMPLEMENTATION /* cgltf.h's implementation section is outside its include guard */
#include "cgltf_write.h"
#undef CGLTF_WRITE_IMPLEMENTATION
#include "cgltf_uv_bake.h"
#include "task_review/check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* test helpers                                                        */
/* ------------------------------------------------------------------ */

static int feq(float a, float b)
{
	return fabsf(a - b) < 1e-4f;
}

static char* b64_encode(const unsigned char* data, size_t size)
{
	static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t elen = 4 * ((size + 2) / 3);
	char* out = (char*)malloc(elen + 1);
	char* w = out;
	size_t i;
	for (i = 0; i < size; i += 3)
	{
		unsigned b0 = data[i];
		unsigned b1 = (i + 1 < size) ? data[i + 1] : 0;
		unsigned b2 = (i + 2 < size) ? data[i + 2] : 0;
		*w++ = tab[b0 >> 2];
		*w++ = tab[((b0 & 3) << 4) | (b1 >> 4)];
		*w++ = (i + 1 < size) ? tab[((b1 & 15) << 2) | (b2 >> 6)] : '=';
		*w++ = (i + 2 < size) ? tab[b2 & 63] : '=';
	}
	*w = 0;
	return out;
}

typedef struct
{
	unsigned char bin[4096];
	size_t bin_size;
	char bvs[4096];
	size_t bvs_len;
	int bv_count;
	char accs[8192];
	size_t accs_len;
	int acc_count;
} tbuild;

static void tb_init(tbuild* t)
{
	memset(t, 0, sizeof(*t));
}

static int tb_bv(tbuild* t, const void* data, size_t size)
{
	size_t off;
	while (t->bin_size % 4)
		t->bin[t->bin_size++] = 0;
	off = t->bin_size;
	memcpy(t->bin + off, data, size);
	t->bin_size += size;
	t->bvs_len += (size_t)snprintf(t->bvs + t->bvs_len, sizeof(t->bvs) - t->bvs_len,
		"%s{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u}",
		t->bv_count ? "," : "", (unsigned)off, (unsigned)size);
	return t->bv_count++;
}

static int tb_acc(tbuild* t, int bv, int comp, const char* type, int count, int normalized)
{
	t->accs_len += (size_t)snprintf(t->accs + t->accs_len, sizeof(t->accs) - t->accs_len,
		"%s{\"bufferView\":%d,\"componentType\":%d,\"count\":%d,\"type\":\"%s\"%s}",
		t->acc_count ? "," : "", bv, comp, count, type, normalized ? ",\"normalized\":true" : "");
	return t->acc_count++;
}

static int tb_acc_sparse(tbuild* t, int bv, int comp, const char* type, int count, int normalized,
	int ibv, int icomp, int vbv, int scount)
{
	t->accs_len += (size_t)snprintf(t->accs + t->accs_len, sizeof(t->accs) - t->accs_len,
		"%s{\"bufferView\":%d,\"componentType\":%d,\"count\":%d,\"type\":\"%s\"%s,"
		"\"sparse\":{\"count\":%d,\"indices\":{\"bufferView\":%d,\"componentType\":%d},\"values\":{\"bufferView\":%d}}}",
		t->acc_count ? "," : "", bv, comp, count, type, normalized ? ",\"normalized\":true" : "",
		scount, ibv, icomp, vbv);
	return t->acc_count++;
}

static void finish_json(tbuild* t, char* json, size_t cap, const char* tail)
{
	char* uri = b64_encode(t->bin, t->bin_size);
	snprintf(json, cap,
		"{\"asset\":{\"version\":\"2.0\"},"
		"\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,%s\",\"byteLength\":%u}],"
		"\"bufferViews\":[%s],\"accessors\":[%s],%s}",
		uri, (unsigned)t->bin_size, t->bvs, t->accs, tail);
	free(uri);
}

static cgltf_data* parse_json(const char* json)
{
	cgltf_options opts;
	cgltf_data* data = NULL;
	memset(&opts, 0, sizeof(opts));
	if (cgltf_parse(&opts, json, strlen(json), &data) != cgltf_result_success)
		return NULL;
	if (cgltf_load_buffers(&opts, data, "test.gltf") != cgltf_result_success)
	{
		cgltf_free(data);
		return NULL;
	}
	return data;
}

static int check_attr(const cgltf_primitive* prim, cgltf_attribute_type type, cgltf_int index,
	cgltf_size vtx, const float* want, cgltf_size n)
{
	const cgltf_accessor* acc = cgltf_find_accessor(prim, type, index);
	float out[4];
	cgltf_size i;
	if (!acc) return 0;
	if (!cgltf_accessor_read_float(acc, vtx, out, n)) return 0;
	for (i = 0; i < n; ++i)
		if (!feq(out[i], want[i])) return 0;
	return 1;
}

static int check_uv(const cgltf_primitive* prim, cgltf_int channel, cgltf_size vtx, float u, float v)
{
	float want[2];
	want[0] = u;
	want[1] = v;
	return check_attr(prim, cgltf_attribute_type_texcoord, channel, vtx, want, 2);
}

/* ------------------------------------------------------------------ */
/* builders                                                            */
/* ------------------------------------------------------------------ */

/* Two triangle meshes sharing one material; the material bakes into three
 * new channels: base color + metallic-roughness share one (same effective
 * texCoord 0 and same transform), the normal texture uses UV1 with a
 * negative-x scale, occlusion uses UV1 with a 90 degree rotation. */
static void build_shared(char* json, size_t cap)
{
	tbuild t;
	float posA[9] = {0,0,0, 1,0,0, 0,1,0};
	float nrm[9] = {0,0,1, 0,0,1, 0,0,1};
	float uvA[6] = {0,0, 1,0, 0,1};
	float colA[12] = {1,0,0,1, 0,1,0,1, 0,0,1,1};
	unsigned short idx[3] = {0,1,2};
	float posB[9] = {0,0,0, 2,0,0, 0,2,0};
	float uv0B[6] = {0.5f,0.5f, 1,0, 0,1};
	float uv1B[6] = {0.25f,0, 0.5f,0, 0,0.5f};
	static const char tail[] =
		"\"textures\":[{},{},{},{},{}],"
		"\"materials\":[{"
		"\"pbrMetallicRoughness\":{"
		"\"baseColorTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"offset\":[0.5,0.25],\"scale\":[2.0,2.0]}}},"
		"\"metallicRoughnessTexture\":{\"index\":1,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"offset\":[0.5,0.25],\"scale\":[2.0,2.0]}}}},"
		"\"normalTexture\":{\"index\":2,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"texCoord\":1,\"scale\":[-1.0,2.0]}}},"
		"\"occlusionTexture\":{\"index\":3,\"texCoord\":1,\"extensions\":{\"KHR_texture_transform\":{\"rotation\":1.5707963267948966}}},"
		"\"emissiveTexture\":{\"index\":4,\"texCoord\":1}}"
		"],"
		"\"meshes\":["
		"{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"TEXCOORD_1\":3,\"COLOR_0\":4},\"indices\":5,\"material\":0}]},"
		"{\"primitives\":[{\"attributes\":{\"POSITION\":6,\"NORMAL\":7,\"TEXCOORD_0\":8,\"TEXCOORD_1\":9},\"indices\":10,\"material\":0}]}"
		"],"
		"\"nodes\":[{\"mesh\":0},{\"mesh\":1},{\"mesh\":0}],"
		"\"scenes\":[{\"nodes\":[0,1,2]}],\"scene\":0";
	tb_init(&t);
	tb_acc(&t, tb_bv(&t, posA, sizeof posA), 5126, "VEC3", 3, 0);   /* 0 */
	tb_acc(&t, tb_bv(&t, nrm, sizeof nrm), 5126, "VEC3", 3, 0);     /* 1 */
	tb_acc(&t, tb_bv(&t, uvA, sizeof uvA), 5126, "VEC2", 3, 0);     /* 2 */
	tb_acc(&t, tb_bv(&t, uvA, sizeof uvA), 5126, "VEC2", 3, 0);     /* 3 */
	tb_acc(&t, tb_bv(&t, colA, sizeof colA), 5126, "VEC4", 3, 0);   /* 4 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);   /* 5 */
	tb_acc(&t, tb_bv(&t, posB, sizeof posB), 5126, "VEC3", 3, 0);   /* 6 */
	tb_acc(&t, tb_bv(&t, nrm, sizeof nrm), 5126, "VEC3", 3, 0);     /* 7 */
	tb_acc(&t, tb_bv(&t, uv0B, sizeof uv0B), 5126, "VEC2", 3, 0);   /* 8 */
	tb_acc(&t, tb_bv(&t, uv1B, sizeof uv1B), 5126, "VEC2", 3, 0);   /* 9 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);   /* 10 */
	finish_json(&t, json, cap, tail);
}

/* One triangle whose TEXCOORD_0 is a normalized unsigned-short accessor with
 * a sparse override on vertex 1. */
static void build_sparse(char* json, size_t cap)
{
	tbuild t;
	float pos[9] = {0,0,0, 1,0,0, 0,1,0};
	unsigned short uv[6] = {0,0, 32768,16384, 65535,65535};
	unsigned char sidx[1] = {1};
	unsigned short sval[2] = {65535, 0};
	int bv_uv, bv_si, bv_sv;
	static const char tail[] =
		"\"textures\":[{}],"
		"\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,\"texCoord\":0,"
		"\"extensions\":{\"KHR_texture_transform\":{\"offset\":[0.5,-0.25],\"scale\":[0.5,2.0]}}}}}],"
		"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0}]}]";
	tb_init(&t);
	tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 3, 0);          /* 0 */
	bv_uv = tb_bv(&t, uv, sizeof uv);
	bv_si = tb_bv(&t, sidx, sizeof sidx);
	bv_sv = tb_bv(&t, sval, sizeof sval);
	tb_acc_sparse(&t, bv_uv, 5123, "VEC2", 3, 1, bv_si, 5121, bv_sv, 1); /* 1 */
	finish_json(&t, json, cap, tail);
}

/* Three triangles; vertices B and C are shared by triangles whose UV
 * handedness differs, so they must split. Vertex A is shared by two
 * triangles with equal handedness and must not split. */
static void build_split(char* json, size_t cap)
{
	tbuild t;
	float pos[15] = {0,0,0, 1,0,0, 0,1,0, 1,1,0, -1,1,0};
	float nrm[15] = {0,0,1, 0,0,1, 0,0,1, 0,0,1, 0,0,1};
	float uv[10] = {0,0, 1,0, 0,1, 0,0, -1,2};
	float col[15] = {1,0,0, 0.25f,0.5f,0.75f, 0,1,0, 1,1,0, 0,0,1};
	unsigned short idx[9] = {0,1,2, 1,3,2, 0,2,4};
	static const char tail[] =
		"\"textures\":[{}],"
		"\"materials\":[{\"normalTexture\":{\"index\":0,\"texCoord\":0,"
		"\"extensions\":{\"KHR_texture_transform\":{\"offset\":[1.0,2.0]}}}}],"
		"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"COLOR_0\":3},\"indices\":4,\"material\":0}]}]";
	tb_init(&t);
	tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 5, 0);   /* 0 */
	tb_acc(&t, tb_bv(&t, nrm, sizeof nrm), 5126, "VEC3", 5, 0);   /* 1 */
	tb_acc(&t, tb_bv(&t, uv, sizeof uv), 5126, "VEC2", 5, 0);     /* 2 */
	tb_acc(&t, tb_bv(&t, col, sizeof col), 5126, "VEC3", 5, 0);   /* 3 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 9, 0); /* 4 */
	finish_json(&t, json, cap, tail);
}

/* Three meshes: one with a transformed base color, one with an untransformed
 * texture, one without material. */
static void build_multi(char* json, size_t cap)
{
	tbuild t;
	float pos[9] = {0,0,0, 1,0,0, 0,1,0};
	float uv[6] = {0,0, 1,0, 0,1};
	unsigned short idx[3] = {0,1,2};
	static const char tail[] =
		"\"textures\":[{}],"
		"\"materials\":["
		"{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"offset\":[1.0,1.0]}}}}},"
		"{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,\"texCoord\":0}}}"
		"],"
		"\"meshes\":["
		"{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"indices\":2,\"material\":0}]},"
		"{\"primitives\":[{\"attributes\":{\"POSITION\":3,\"TEXCOORD_0\":4},\"indices\":5,\"material\":1}]},"
		"{\"primitives\":[{\"attributes\":{\"POSITION\":6},\"indices\":7}]}"
		"]";
	tb_init(&t);
	tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 3, 0);    /* 0 */
	tb_acc(&t, tb_bv(&t, uv, sizeof uv), 5126, "VEC2", 3, 0);      /* 1 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);  /* 2 */
	tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 3, 0);    /* 3 */
	tb_acc(&t, tb_bv(&t, uv, sizeof uv), 5126, "VEC2", 3, 0);      /* 4 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);  /* 5 */
	tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 3, 0);    /* 6 */
	tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);  /* 7 */
	finish_json(&t, json, cap, tail);
}

typedef struct
{
	const char* material; /* material object JSON */
	int mode;             /* primitive mode; -1 = default (triangles) */
	int normal_zero;      /* zero out the second normal */
	int uv_degenerate;    /* collapse all UVs to the same point */
	int bad_index;        /* emit an out-of-range index */
	int with_targets;     /* add a morph target */
	int with_skin_attrs;  /* add JOINTS_0/WEIGHTS_0 */
} simple_cfg;

static void build_simple(const simple_cfg* cfg, char* json, size_t cap)
{
	tbuild t;
	float pos[9] = {0,0,0, 1,0,0, 0,1,0};
	float nrm[9] = {0,0,1, 0,0,1, 0,0,1};
	float uv[6] = {0,0, 1,0, 0,1};
	unsigned short idx[3] = {0,1,2};
	float tpos[9] = {0,0,0, 0,0,0, 0,0,0};
	unsigned char joints[12] = {0};
	float weights[12] = {1,0,0,0, 1,0,0,0, 1,0,0,0};
	char attrs[256];
	char extra[128] = "";
	char mode_str[32] = "";
	char tgt_str[128] = "";
	char prim[1024];
	char tail[2048];
	int a_pos, a_nrm, a_uv, a_idx, a_tgt = 0, a_j = 0, a_w = 0;

	if (cfg->normal_zero) { nrm[3] = nrm[4] = nrm[5] = 0.0f; }
	if (cfg->uv_degenerate) { uv[2] = uv[3] = uv[4] = uv[5] = 0.0f; }
	if (cfg->bad_index) idx[2] = 5;

	tb_init(&t);
	a_pos = tb_acc(&t, tb_bv(&t, pos, sizeof pos), 5126, "VEC3", 3, 0);
	a_nrm = tb_acc(&t, tb_bv(&t, nrm, sizeof nrm), 5126, "VEC3", 3, 0);
	a_uv = tb_acc(&t, tb_bv(&t, uv, sizeof uv), 5126, "VEC2", 3, 0);
	a_idx = tb_acc(&t, tb_bv(&t, idx, sizeof idx), 5123, "SCALAR", 3, 0);
	if (cfg->with_targets)
		a_tgt = tb_acc(&t, tb_bv(&t, tpos, sizeof tpos), 5126, "VEC3", 3, 0);
	if (cfg->with_skin_attrs)
	{
		a_j = tb_acc(&t, tb_bv(&t, joints, sizeof joints), 5121, "VEC4", 3, 0);
		a_w = tb_acc(&t, tb_bv(&t, weights, sizeof weights), 5126, "VEC4", 3, 0);
	}

	if (cfg->with_skin_attrs)
		snprintf(extra, sizeof extra, ",\"JOINTS_0\":%d,\"WEIGHTS_0\":%d", a_j, a_w);
	snprintf(attrs, sizeof attrs, "\"POSITION\":%d,\"NORMAL\":%d,\"TEXCOORD_0\":%d%s", a_pos, a_nrm, a_uv, extra);
	if (cfg->mode >= 0)
		snprintf(mode_str, sizeof mode_str, ",\"mode\":%d", cfg->mode);
	if (cfg->with_targets)
		snprintf(tgt_str, sizeof tgt_str, ",\"targets\":[{\"POSITION\":%d}]", a_tgt);
	snprintf(prim, sizeof prim, "{\"attributes\":{%s},\"indices\":%d,\"material\":0%s%s}", attrs, a_idx, mode_str, tgt_str);
	snprintf(tail, sizeof tail, "\"textures\":[{}],\"materials\":[%s],\"meshes\":[{\"primitives\":[%s]}]", cfg->material, prim);
	finish_json(&t, json, cap, tail);
}

/* ------------------------------------------------------------------ */
/* normal group                                                        */
/* ------------------------------------------------------------------ */

static int case_shared_material(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_report* report = NULL;
	const cgltf_material* m;
	const cgltf_primitive* pA;
	const cgltf_primitive* pB;
	cgltf_size old_acount, old_vcount, old_bcount, i, j;
	static const float want_tan[4] = {-1,0,0,-1};
	static const float want_col[4] = {0,1,0,1};
	static const float want_pos[3] = {1,0,0};

	build_shared(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	TASK_CHECK(data->materials[0].normal_texture.transform.has_texcoord);
	old_acount = data->accessors_count;
	old_vcount = data->buffer_views_count;
	old_bcount = data->buffers_count;

	TASK_CHECK(cgltf_uv_bake(data, NULL, &report) == cgltf_uv_bake_status_success);

	m = &data->materials[0];
	pA = &data->meshes[0].primitives[0];
	pB = &data->meshes[1].primitives[0];

	/* views sharing the effective coordinate and transform share a channel;
	 * different transforms get their own channels, consistently for both meshes */
	TASK_CHECK(!m->pbr_metallic_roughness.base_color_texture.has_transform);
	TASK_CHECK(m->pbr_metallic_roughness.base_color_texture.texcoord == 2);
	TASK_CHECK(m->pbr_metallic_roughness.metallic_roughness_texture.texcoord == 2);
	TASK_CHECK(!m->pbr_metallic_roughness.metallic_roughness_texture.has_transform);
	TASK_CHECK(!m->normal_texture.has_transform && m->normal_texture.texcoord == 4);
	TASK_CHECK(!m->occlusion_texture.has_transform && m->occlusion_texture.texcoord == 3);
	TASK_CHECK(!m->emissive_texture.has_transform && m->emissive_texture.texcoord == 1);

	/* baked coordinates on both primitives that share the material */
	TASK_CHECK(check_uv(pA, 2, 0, 0.5f, 0.25f));
	TASK_CHECK(check_uv(pA, 2, 1, 2.5f, 0.25f));
	TASK_CHECK(check_uv(pA, 2, 2, 0.5f, 2.25f));
	TASK_CHECK(check_uv(pA, 4, 1, -1.0f, 0.0f));
	TASK_CHECK(check_uv(pA, 4, 2, 0.0f, 2.0f));
	TASK_CHECK(check_uv(pA, 3, 1, 0.0f, 1.0f));
	TASK_CHECK(check_uv(pA, 3, 2, -1.0f, 0.0f));
	TASK_CHECK(check_uv(pB, 2, 0, 1.5f, 1.25f));
	TASK_CHECK(check_uv(pB, 2, 1, 2.5f, 0.25f));
	TASK_CHECK(check_uv(pB, 4, 2, 0.0f, 1.0f));
	TASK_CHECK(check_uv(pB, 3, 0, 0.0f, 0.25f));

	/* negative scale on the normal texture flips tangent handedness */
	TASK_CHECK(check_attr(pA, cgltf_attribute_type_tangent, 0, 0, want_tan, 4));
	TASK_CHECK(check_attr(pA, cgltf_attribute_type_tangent, 0, 2, want_tan, 4));
	TASK_CHECK(check_attr(pB, cgltf_attribute_type_tangent, 0, 1, want_tan, 4));

	/* original UVs and other attributes are untouched */
	TASK_CHECK(check_uv(pA, 0, 1, 1.0f, 0.0f));
	TASK_CHECK(check_uv(pA, 1, 2, 0.0f, 1.0f));
	TASK_CHECK(check_uv(pB, 0, 0, 0.5f, 0.5f));
	TASK_CHECK(check_attr(pA, cgltf_attribute_type_color, 0, 1, want_col, 4));
	TASK_CHECK(check_attr(pA, cgltf_attribute_type_position, 0, 1, want_pos, 3));
	TASK_CHECK(pA->indices && pA->indices->count == 3);
	TASK_CHECK(cgltf_accessor_read_index(pA->indices, 0) == 0);
	TASK_CHECK(cgltf_accessor_read_index(pA->indices, 2) == 2);

	/* new channels were appended, nothing was reallocated in place */
	TASK_CHECK(data->accessors_count == old_acount + 8);
	TASK_CHECK(data->buffer_views_count == old_vcount + 8);
	TASK_CHECK(data->buffers_count == old_bcount + 1);
	TASK_CHECK(cgltf_validate(data) == cgltf_result_success);

	/* both primitives rebuilt tangents without splits */
	TASK_CHECK(report != NULL);
	TASK_CHECK(report->primitives_count == 2);
	for (i = 0; i < report->primitives_count; ++i)
	{
		const cgltf_uv_bake_primitive_result* pr = &report->primitives[i];
		TASK_CHECK(pr->mesh_index == i && pr->primitive_index == 0);
		TASK_CHECK(pr->vertex_count == 3 && pr->corner_count == 3);
		for (j = 0; j < 3; ++j)
		{
			TASK_CHECK(pr->vertex_source[j] == j);
			TASK_CHECK(pr->corner_source[j] == j);
		}
	}

	cgltf_uv_bake_free(data, report);
	cgltf_free(data);
	return 0;
}

static int case_sparse_normalized_uv(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_report* report = NULL;
	const cgltf_primitive* prim;
	const cgltf_accessor* src;

	build_sparse(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);

	TASK_CHECK(cgltf_uv_bake(data, NULL, &report) == cgltf_uv_bake_status_success);
	prim = &data->meshes[0].primitives[0];

	/* de-normalized, sparse override applied, then transformed */
	TASK_CHECK(check_uv(prim, 1, 0, 0.5f, -0.25f));
	TASK_CHECK(check_uv(prim, 1, 1, 1.0f, -0.25f));
	TASK_CHECK(check_uv(prim, 1, 2, 1.0f, 1.75f));

	/* the normalized sparse source accessor is untouched */
	src = cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, 0);
	TASK_CHECK(src != NULL);
	TASK_CHECK(src->component_type == cgltf_component_type_r_16u);
	TASK_CHECK(src->normalized);
	TASK_CHECK(src->is_sparse);

	/* no normal texture: no tangents, no topology report */
	TASK_CHECK(cgltf_find_accessor(prim, cgltf_attribute_type_tangent, 0) == NULL);
	TASK_CHECK(prim->attributes_count == 3);
	TASK_CHECK(report != NULL && report->primitives_count == 0);
	TASK_CHECK(!data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.texcoord == 1);
	TASK_CHECK(cgltf_validate(data) == cgltf_result_success);

	cgltf_uv_bake_free(data, report);
	cgltf_free(data);
	return 0;
}

static int case_tangent_split_mirror(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_report* report = NULL;
	const cgltf_primitive* prim;
	const cgltf_uv_bake_primitive_result* pr;
	static const cgltf_size src_exp[9] = {0,1,2, 1,3,2, 0,2,4};
	static const float nrm_z[3] = {0,0,1};
	static const float pos_in[15] = {0,0,0, 1,0,0, 0,1,0, 1,1,0, -1,1,0};
	static const float uv_in[10] = {0,0, 1,0, 0,1, 0,0, -1,2};
	static const float col_in[15] = {1,0,0, 0.25f,0.5f,0.75f, 0,1,0, 1,1,0, 0,0,1};
	cgltf_size i, c, k;
	cgltf_size copies[8];
	cgltf_size n_copies;
	float out[4];
	const cgltf_accessor* idx_acc;
	int plus = -1, minus = -1;

	build_split(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);

	TASK_CHECK(cgltf_uv_bake(data, NULL, &report) == cgltf_uv_bake_status_success);
	prim = &data->meshes[0].primitives[0];

	TASK_CHECK(report != NULL && report->primitives_count == 1);
	pr = &report->primitives[0];
	/* five input vertices, B and C split by handedness: 7 output vertices */
	TASK_CHECK(pr->vertex_count == 7);
	TASK_CHECK(pr->corner_count == 9);

	/* every output corner maps back to its input corner */
	for (c = 0; c < pr->corner_count; ++c)
		TASK_CHECK(pr->corner_source[c] == c);

	/* vertex A is shared by two triangles with the same handedness: no split */
	n_copies = 0;
	for (i = 0; i < pr->vertex_count; ++i)
		if (pr->vertex_source[i] == 0)
			copies[n_copies++] = i;
	TASK_CHECK(n_copies == 1);

	/* vertex B (with COLOR_0) is used by faces of opposite handedness: split */
	n_copies = 0;
	for (i = 0; i < pr->vertex_count; ++i)
		if (pr->vertex_source[i] == 1)
			copies[n_copies++] = i;
	TASK_CHECK(n_copies == 2);

	/* triangle count, corner order and winding are preserved */
	idx_acc = prim->indices;
	TASK_CHECK(idx_acc != NULL && idx_acc->count == 9);
	TASK_CHECK(idx_acc->component_type == cgltf_component_type_r_32u);
	for (c = 0; c < 9; ++c)
	{
		cgltf_size ov = cgltf_accessor_read_index(idx_acc, c);
		TASK_CHECK(ov < pr->vertex_count);
		TASK_CHECK(pr->vertex_source[ov] == src_exp[c]);
	}

	/* positions, normals, colors and original UVs follow the source vertex */
	for (i = 0; i < pr->vertex_count; ++i)
	{
		cgltf_size sv = pr->vertex_source[i];
		TASK_CHECK(check_attr(prim, cgltf_attribute_type_position, 0, i, pos_in + 3 * sv, 3));
		TASK_CHECK(check_attr(prim, cgltf_attribute_type_normal, 0, i, nrm_z, 3));
		TASK_CHECK(check_attr(prim, cgltf_attribute_type_color, 0, i, col_in + 3 * sv, 3));
		TASK_CHECK(check_uv(prim, 0, i, uv_in[2 * sv], uv_in[2 * sv + 1]));
		TASK_CHECK(check_uv(prim, 1, i, uv_in[2 * sv] + 1.0f, uv_in[2 * sv + 1] + 2.0f));
	}
	for (k = 0; k < prim->attributes_count; ++k)
		TASK_CHECK(prim->attributes[k].data->count == 7);

	/* the two copies of B carry opposite tangent handedness but equal
	 * positions, normals and colors */
	for (k = 0; k < 2; ++k)
	{
		const cgltf_accessor* tan = cgltf_find_accessor(prim, cgltf_attribute_type_tangent, 0);
		TASK_CHECK(tan != NULL);
		TASK_CHECK(cgltf_accessor_read_float(tan, copies[k], out, 4));
		if (out[3] > 0.0f)
		{
			plus = (int)k;
			TASK_CHECK(feq(out[0], 1.0f) && feq(out[1], 0.0f) && feq(out[2], 0.0f));
		}
		else
		{
			minus = (int)k;
			TASK_CHECK(feq(out[0], 0.0f) && feq(out[1], -1.0f) && feq(out[2], 0.0f));
		}
	}
	TASK_CHECK(plus >= 0 && minus >= 0);
	TASK_CHECK(check_attr(prim, cgltf_attribute_type_color, 0, copies[0], col_in + 3, 3));
	TASK_CHECK(check_attr(prim, cgltf_attribute_type_color, 0, copies[1], col_in + 3, 3));
	TASK_CHECK(check_uv(prim, 1, copies[0], 2.0f, 2.0f));
	TASK_CHECK(check_uv(prim, 1, copies[1], 2.0f, 2.0f));

	TASK_CHECK(!data->materials[0].normal_texture.has_transform);
	TASK_CHECK(data->materials[0].normal_texture.texcoord == 1);
	TASK_CHECK(cgltf_validate(data) == cgltf_result_success);

	cgltf_uv_bake_free(data, report);
	cgltf_free(data);
	return 0;
}

/* ------------------------------------------------------------------ */
/* boundary group                                                      */
/* ------------------------------------------------------------------ */

static int case_budget_exceeded(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_options opts;
	cgltf_size old_acount, old_attrs;

	build_shared(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	old_attrs = data->meshes[0].primitives[0].attributes_count;

	/* the material needs channels 2..4, a budget of 3 must fail cleanly */
	memset(&opts, 0, sizeof opts);
	opts.max_texcoords = 3;
	TASK_CHECK(cgltf_uv_bake(data, &opts, NULL) == cgltf_uv_bake_status_budget_exceeded);

	/* input is unmodified */
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->meshes[0].primitives[0].attributes_count == old_attrs);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	TASK_CHECK(cgltf_find_accessor(&data->meshes[0].primitives[0], cgltf_attribute_type_texcoord, 2) == NULL);

	/* and the same data still bakes when the budget allows it */
	memset(&opts, 0, sizeof opts);
	TASK_CHECK(cgltf_uv_bake(data, &opts, NULL) == cgltf_uv_bake_status_success);
	TASK_CHECK(!data->materials[0].normal_texture.has_transform);
	TASK_CHECK(cgltf_find_accessor(&data->meshes[0].primitives[0], cgltf_attribute_type_texcoord, 4) != NULL);

	cgltf_free(data);
	return 0;
}

static int case_invalid_inputs(void)
{
	static const char mat_bad_coord[] =
		"{\"normalTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"texCoord\":2,\"scale\":[2.0,2.0]}}}}";
	static const char mat_normal[] =
		"{\"normalTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"scale\":[2.0,2.0]}}}}";
	char json[32768];
	cgltf_data* data;
	cgltf_size old_acount, old_attrs;
	simple_cfg cfg;

	/* transform points at a TEXCOORD channel the primitive does not have */
	memset(&cfg, 0, sizeof cfg);
	cfg.mode = -1;
	cfg.material = mat_bad_coord;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	old_attrs = data->meshes[0].primitives[0].attributes_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_invalid_input);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->meshes[0].primitives[0].attributes_count == old_attrs);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	cgltf_free(data);

	/* index buffer references a vertex that does not exist */
	memset(&cfg, 0, sizeof cfg);
	cfg.mode = -1;
	cfg.material = mat_normal;
	cfg.bad_index = 1;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_invalid_input);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	cgltf_free(data);

	/* degenerate input normal */
	memset(&cfg, 0, sizeof cfg);
	cfg.mode = -1;
	cfg.material = mat_normal;
	cfg.normal_zero = 1;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_invalid_input);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	cgltf_free(data);

	/* degenerate normal texture coordinates (zero UV area) */
	memset(&cfg, 0, sizeof cfg);
	cfg.mode = -1;
	cfg.material = mat_normal;
	cfg.uv_degenerate = 1;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_invalid_input);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].normal_texture.has_transform);
	cgltf_free(data);

	return 0;
}

static int case_unsupported_types(void)
{
	static const char mat_base[] =
		"{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,\"texCoord\":0,\"extensions\":{\"KHR_texture_transform\":{\"offset\":[1.0,1.0]}}}}}";
	char json[32768];
	cgltf_data* data;
	cgltf_size old_acount;
	simple_cfg cfg;

	/* non-triangle primitive */
	memset(&cfg, 0, sizeof cfg);
	cfg.material = mat_base;
	cfg.mode = 0; /* points */
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_unsupported);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	cgltf_free(data);

	/* morph targets */
	memset(&cfg, 0, sizeof cfg);
	cfg.material = mat_base;
	cfg.mode = -1;
	cfg.with_targets = 1;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_unsupported);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	cgltf_free(data);

	/* skinned mesh */
	memset(&cfg, 0, sizeof cfg);
	cfg.material = mat_base;
	cfg.mode = -1;
	cfg.with_skin_attrs = 1;
	build_simple(&cfg, json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	old_acount = data->accessors_count;
	TASK_CHECK(cgltf_uv_bake(data, NULL, NULL) == cgltf_uv_bake_status_unsupported);
	TASK_CHECK(data->accessors_count == old_acount);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	cgltf_free(data);

	return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility group                                                 */
/* ------------------------------------------------------------------ */

static int case_roundtrip_write_read(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_report* report = NULL;
	cgltf_options opts;
	const char* path = "task_material_uv_bake_roundtrip.gltf";
	static const float want_tan[4] = {-1,0,0,-1};
	static const float want_col[4] = {0,1,0,1};

	build_shared(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	TASK_CHECK(cgltf_uv_bake(data, NULL, &report) == cgltf_uv_bake_status_success);
	TASK_CHECK(report != NULL && report->primitives_count == 2);
	cgltf_uv_bake_free(data, report);
	TASK_CHECK(cgltf_validate(data) == cgltf_result_success);

	/* the serialized form no longer mentions the extension */
	{
		cgltf_size size = cgltf_write(NULL, NULL, 0, data);
		char* out = (char*)malloc(size);
		TASK_CHECK(out != NULL);
		TASK_CHECK(cgltf_write(NULL, out, size, data) == size);
		TASK_CHECK(strstr(out, "KHR_texture_transform") == NULL);
		free(out);
	}

	/* actual write-back, then read again */
	remove(path);
	memset(&opts, 0, sizeof opts);
	TASK_CHECK(cgltf_write_file(&opts, path, data) == cgltf_result_success);
	{
		cgltf_data* re = NULL;
		const cgltf_material* m;
		const cgltf_primitive* pA;
		const cgltf_primitive* pB;
		TASK_CHECK(cgltf_parse_file(&opts, path, &re) == cgltf_result_success);
		TASK_CHECK(cgltf_load_buffers(&opts, re, path) == cgltf_result_success);
		TASK_CHECK(cgltf_validate(re) == cgltf_result_success);

		m = &re->materials[0];
		pA = &re->meshes[0].primitives[0];
		pB = &re->meshes[1].primitives[0];

		/* the textures no longer depend on KHR_texture_transform */
		TASK_CHECK(!m->pbr_metallic_roughness.base_color_texture.has_transform);
		TASK_CHECK(m->pbr_metallic_roughness.base_color_texture.texcoord == 2);
		TASK_CHECK(m->pbr_metallic_roughness.metallic_roughness_texture.texcoord == 2);
		TASK_CHECK(!m->normal_texture.has_transform && m->normal_texture.texcoord == 4);
		TASK_CHECK(!m->occlusion_texture.has_transform && m->occlusion_texture.texcoord == 3);
		TASK_CHECK(!m->emissive_texture.has_transform && m->emissive_texture.texcoord == 1);

		/* baked channels survived the round trip on both meshes */
		TASK_CHECK(check_uv(pA, 2, 1, 2.5f, 0.25f));
		TASK_CHECK(check_uv(pA, 4, 1, -1.0f, 0.0f));
		TASK_CHECK(check_uv(pA, 3, 2, -1.0f, 0.0f));
		TASK_CHECK(check_uv(pB, 2, 0, 1.5f, 1.25f));
		TASK_CHECK(check_uv(pB, 4, 2, 0.0f, 1.0f));
		TASK_CHECK(check_attr(pA, cgltf_attribute_type_tangent, 0, 0, want_tan, 4));
		TASK_CHECK(check_attr(pB, cgltf_attribute_type_tangent, 0, 2, want_tan, 4));

		/* pre-existing UVs and attributes are still usable */
		TASK_CHECK(check_uv(pA, 0, 1, 1.0f, 0.0f));
		TASK_CHECK(check_uv(pA, 1, 2, 0.0f, 1.0f));
		TASK_CHECK(check_attr(pA, cgltf_attribute_type_color, 0, 1, want_col, 4));
		TASK_CHECK(pA->indices && pA->indices->count == 3);
		TASK_CHECK(cgltf_accessor_read_index(pA->indices, 1) == 1);
		TASK_CHECK(re->nodes_count == 3);
		TASK_CHECK(re->textures_count == 5);

		cgltf_free(re);
	}
	remove(path);
	cgltf_free(data);
	return 0;
}

static int case_preserves_untouched(void)
{
	char json[32768];
	cgltf_data* data;
	cgltf_uv_bake_report* report = NULL;
	const cgltf_primitive* p0;
	const cgltf_primitive* p1;
	const cgltf_primitive* p2;
	cgltf_size uv0_index, uv1_index;

	build_multi(json, sizeof json);
	data = parse_json(json);
	TASK_CHECK(data != NULL);
	p0 = &data->meshes[0].primitives[0];
	p1 = &data->meshes[1].primitives[0];
	p2 = &data->meshes[2].primitives[0];
	TASK_CHECK(data->accessors_count == 8);
	uv0_index = cgltf_accessor_index(data, cgltf_find_accessor(p0, cgltf_attribute_type_texcoord, 0));
	uv1_index = cgltf_accessor_index(data, cgltf_find_accessor(p1, cgltf_attribute_type_texcoord, 0));

	TASK_CHECK(cgltf_uv_bake(data, NULL, &report) == cgltf_uv_bake_status_success);

	/* exactly one new channel was appended for the transformed material */
	TASK_CHECK(data->accessors_count == 9);
	TASK_CHECK(data->buffer_views_count == 9);
	TASK_CHECK(data->buffers_count == 2);
	TASK_CHECK(check_uv(p0, 1, 1, 2.0f, 1.0f));

	/* the pre-existing UV accessors keep their slots and values */
	TASK_CHECK(cgltf_accessor_index(data, cgltf_find_accessor(p0, cgltf_attribute_type_texcoord, 0)) == uv0_index);
	TASK_CHECK(cgltf_accessor_index(data, cgltf_find_accessor(p1, cgltf_attribute_type_texcoord, 0)) == uv1_index);
	TASK_CHECK(check_uv(p0, 0, 1, 1.0f, 0.0f));
	TASK_CHECK(check_uv(p1, 0, 2, 0.0f, 1.0f));

	/* the other material and the other primitives are untouched */
	TASK_CHECK(p1->attributes_count == 2);
	TASK_CHECK(p2->attributes_count == 1);
	TASK_CHECK(data->materials[0].pbr_metallic_roughness.base_color_texture.texcoord == 1);
	TASK_CHECK(!data->materials[0].pbr_metallic_roughness.base_color_texture.has_transform);
	TASK_CHECK(data->materials[1].pbr_metallic_roughness.base_color_texture.texcoord == 0);
	TASK_CHECK(!data->materials[1].pbr_metallic_roughness.base_color_texture.has_transform);
	TASK_CHECK(p1->indices && p1->indices->count == 3);
	TASK_CHECK(cgltf_accessor_read_index(p1->indices, 2) == 2);

	TASK_CHECK(report != NULL && report->primitives_count == 0);
	TASK_CHECK(cgltf_validate(data) == cgltf_result_success);

	cgltf_uv_bake_free(data, report);
	cgltf_free(data);
	return 0;
}

/* ------------------------------------------------------------------ */
/* registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{"normal", "shared_material", case_shared_material},
	{"normal", "sparse_normalized_uv", case_sparse_normalized_uv},
	{"normal", "tangent_split_mirror", case_tangent_split_mirror},
	{"boundary", "budget_exceeded", case_budget_exceeded},
	{"boundary", "invalid_inputs", case_invalid_inputs},
	{"boundary", "unsupported_types", case_unsupported_types},
	{"compatibility", "roundtrip_write_read", case_roundtrip_write_read},
	{"compatibility", "preserves_untouched", case_preserves_untouched},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
