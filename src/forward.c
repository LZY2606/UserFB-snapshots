/*
 * spvm/forward.c - optional forward-mode directional derivatives for the
 * SPIR-V VM.
 *
 * Design: the primal values are computed exclusively by the existing opcode
 * executors. This module keeps a shadow tangent vector (one per requested
 * direction, 1..4) for every float32 leaf spvm_member slot. The VM's own
 * aliasing model is identity-based: access chains and function parameters
 * repoint result->members at the same spvm_member slots the variable tree
 * owns, while loads/copies/composites copy between distinct slot trees.
 * Keying the shadow store by the address of the leaf spvm_member therefore
 * gives pointer aliasing and value-copy independence for free, and mirrors
 * the exact data movement the primal executors perform.
 */

#include <spvm/forward.h>
#include <spvm/state.h>
#include <spvm/result.h>
#include <spvm/value.h>
#include <spvm/spirv.h>
#include "ext/GLSL.std.450.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <math.h>

#define FWD_DIRS_MAX SPVM_FWD_MAX_DIRECTIONS

typedef struct fwd_entry {
	const spvm_member* key; /* float32 leaf spvm_member address */
	float d[FWD_DIRS_MAX];
	struct fwd_entry* next;
} fwd_entry;

typedef struct {
	fwd_entry** buckets;
	size_t bucket_count;
	size_t entry_count;
} fwd_map;

struct spvm_forward {
	spvm_state_t state;
	unsigned dirs;

	int failed;
	spvm_word fail_opcode;
	spvm_word fail_instruction;
	spvm_word fail_line;
	char fail_text[128];

	fwd_map map;
};

/* ------------------------------------------------------------------ map -- */

static size_t fwd_hash_ptr(const void* p)
{
	uintptr_t x = (uintptr_t)p;
	x ^= x >> 33;
	x *= (uint64_t)0xff51afd7ed558ccdULL;
	x ^= x >> 33;
	x *= (uint64_t)0xc4ceb9fe1a85ec53ULL;
	x ^= x >> 33;
	return (size_t)x;
}

static fwd_entry* fwd_map_find(const fwd_map* m, const spvm_member* key)
{
	if (!m->buckets || m->bucket_count == 0)
		return NULL;
	size_t h = fwd_hash_ptr(key) % m->bucket_count;
	for (fwd_entry* e = m->buckets[h]; e; e = e->next)
		if (e->key == key)
			return e;
	return NULL;
}

static fwd_entry* fwd_map_get_or_create(spvm_forward_t fw, const spvm_member* key)
{
	fwd_entry* e = fwd_map_find(&fw->map, key);
	if (e)
		return e;

	if (fw->map.entry_count + 1 > fw->map.bucket_count * 3 / 4) {
		size_t nb = fw->map.bucket_count * 2;
		fwd_entry** nbuckets = (fwd_entry**)calloc(nb, sizeof(fwd_entry*));
		if (nbuckets) {
			for (size_t i = 0; i < fw->map.bucket_count; i++) {
				fwd_entry* cur = fw->map.buckets[i];
				while (cur) {
					fwd_entry* nxt = cur->next;
					size_t h = fwd_hash_ptr(cur->key) % nb;
					cur->next = nbuckets[h];
					nbuckets[h] = cur;
					cur = nxt;
				}
			}
			free(fw->map.buckets);
			fw->map.buckets = nbuckets;
			fw->map.bucket_count = nb;
		}
	}

	e = (fwd_entry*)calloc(1, sizeof(fwd_entry));
	e->key = key;
	size_t h = fwd_hash_ptr(key) % fw->map.bucket_count;
	e->next = fw->map.buckets[h];
	fw->map.buckets[h] = e;
	fw->map.entry_count++;
	return e;
}

static void fwd_map_reset(fwd_map* m)
{
	if (!m->buckets)
		return;
	for (size_t i = 0; i < m->bucket_count; i++) {
		fwd_entry* e = m->buckets[i];
		while (e) {
			fwd_entry* nxt = e->next;
			free(e);
			e = nxt;
		}
		m->buckets[i] = NULL;
	}
	m->entry_count = 0;
}

/* ------------------------------------------------------------- leaf i/o -- */

static int fwd_is_float32_leaf(spvm_state_t st, const spvm_member* m)
{
	if (!m || m->member_count != 0)
		return 0;
	spvm_word t = m->type;
	if (t < 0 || t > (spvm_word)st->owner->bound)
		return 0;
	spvm_result_t ti = spvm_state_get_type_info(st->results, &st->results[t]);
	return ti && ti->value_type == spvm_value_type_float && ti->value_bitcount == 32;
}

/* Locate the float32 leaf addressed by result id + member index path. */
static int fwd_locate(spvm_state_t st, spvm_word id,
	const spvm_word* path, spvm_word path_len,
	int variable_only, spvm_member_t* out_leaf)
{
	if (!st)
		return SPVM_FWD_ERR_NULL;
	if (id < 0 || id > (spvm_word)st->owner->bound)
		return SPVM_FWD_ERR_ID;

	spvm_result_t r = &st->results[id];
	if (variable_only && r->type != spvm_result_type_variable)
		return SPVM_FWD_ERR_CONSTANT;
	if (!r->members)
		return SPVM_FWD_ERR_PATH;

	spvm_member_t node;
	if (path_len == 0) {
		if (r->member_count == 1 && r->members[0].member_count == 0)
			node = &r->members[0];
		else
			return SPVM_FWD_ERR_PATH;
	} else {
		if (!path)
			return SPVM_FWD_ERR_PATH;
		if (path[0] < 0 || path[0] >= r->member_count)
			return SPVM_FWD_ERR_PATH;
		node = &r->members[path[0]];
		for (spvm_word i = 1; i < path_len; i++) {
			if (node->member_count == 0)
				return SPVM_FWD_ERR_PATH;
			if (path[i] < 0 || path[i] >= node->member_count)
				return SPVM_FWD_ERR_PATH;
			node = &node->members[path[i]];
		}
	}

	if (node->member_count != 0)
		return SPVM_FWD_ERR_LEAF;
	if (!fwd_is_float32_leaf(st, node))
		return SPVM_FWD_ERR_LEAF;

	*out_leaf = node;
	return SPVM_FWD_OK;
}

static void fwd_leaf_read(spvm_forward_t fw, const spvm_member* m, float out[FWD_DIRS_MAX])
{
	const fwd_entry* e = fwd_map_find(&fw->map, m);
	for (unsigned d = 0; d < fw->dirs; d++)
		out[d] = e ? e->d[d] : 0.0f;
}

static void fwd_leaf_write(spvm_forward_t fw, spvm_member* m, const float* v)
{
	fwd_entry* e = fwd_map_get_or_create(fw, m);
	for (unsigned d = 0; d < fw->dirs; d++)
		e->d[d] = v[d];
	for (unsigned d = fw->dirs; d < FWD_DIRS_MAX; d++)
		e->d[d] = 0.0f;
}

/*
 * Shadow equivalent of spvm_member_memcpy(): copies tangent vectors along the
 * same recursive member tree. Leaf identity is the spvm_member slot address,
 * so aliased destinations/share storage and copied values get independent
 * slots.
 */
static void fwd_copy_region(spvm_forward_t fw, spvm_member_t dst,
	spvm_member_t src, spvm_word count)
{
	for (spvm_word i = 0; i < count; i++) {
		if (src[i].member_count == 0) {
			float tmp[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &src[i], tmp);
			fwd_leaf_write(fw, &dst[i], tmp);
		} else {
			fwd_copy_region(fw, dst[i].members, src[i].members, dst[i].member_count);
		}
	}
}

static void fwd_fail(spvm_forward_t fw, spvm_word opcode, const char* fmt, ...)
{
	if (fw->failed)
		return;
	fw->failed = SPVM_FWD_UNSUPPORTED_FLOAT;
	fw->fail_opcode = opcode;
	fw->fail_instruction = fw->state->instruction_count;
	fw->fail_line = fw->state->current_line;

	va_list ap;
	va_start(ap, fmt);
	vsnprintf(fw->fail_text, sizeof(fw->fail_text), fmt, ap);
	va_end(ap);
}

/* ------------------------------------------------------------- type query -- */

static spvm_result_t fwd_resolve_type(spvm_state_t st, spvm_word type_id)
{
	if (type_id < 0 || type_id > (spvm_word)st->owner->bound)
		return NULL;
	return spvm_state_get_type_info(st->results, &st->results[type_id]);
}

/* True when a type id denotes float32 scalar/vector (or a composite of them). */
static int fwd_type_has_f32(spvm_result* results, spvm_word tid, int depth)
{
	if (depth > 16 || tid < 0)
		return 0;
	spvm_result_t t = spvm_state_get_type_info(results, &results[tid]);
	if (!t)
		return 0;

	switch (t->value_type) {
	case spvm_value_type_float:
		return t->value_bitcount == 32;
	case spvm_value_type_vector:
	case spvm_value_type_matrix:
	case spvm_value_type_array:
	case spvm_value_type_runtime_array:
		return fwd_type_has_f32(results, t->pointer, depth + 1);
	case spvm_value_type_struct:
		for (spvm_word i = 0; i < t->member_count; i++)
			if (fwd_type_has_f32(results, t->params[i], depth + 1))
				return 1;
		return 0;
	default:
		return 0;
	}
}

static int fwd_result_is_f32_vec(spvm_forward_t fw, spvm_word type_id, spvm_word opcode)
{
	spvm_result_t ti = fwd_resolve_type(fw->state, type_id);
	if (ti && (ti->value_type == spvm_value_type_float ||
		ti->value_type == spvm_value_type_vector)) {
		if (fwd_type_has_f32(fw->state->results, type_id, 0))
			return 1;
	}
	fwd_fail(fw, opcode, "differentiation only supports float32 scalar/vector results");
	return 0;
}

/* ----------------------------------------------------------- operand read -- */

typedef const spvm_word* fwd_cursor;

static spvm_word fwd_rd(fwd_cursor* p)
{
	return *(*p)++;
}

#define FWD_RES(fw, id) (&(fw)->state->results[(id)])

/* ------------------------------------------------------------- arithmetic -- */

static void fwd_h_fnegate(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word type = fwd_rd(&p);
	spvm_word id = fwd_rd(&p);
	spvm_word x = fwd_rd(&p);
	if (!fwd_result_is_f32_vec(fw, type, SpvOpFNegate))
		return;

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t X = FWD_RES(fw, x);
	for (spvm_word i = 0; i < R->member_count; i++) {
		float dx[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &X->members[i], dx);
		for (unsigned d = 0; d < fw->dirs; d++)
			dr[d] = -dx[d];
		fwd_leaf_write(fw, &R->members[i], dr);
	}
}

static void fwd_h_binop(spvm_forward_t fw, spvm_word opcode, fwd_cursor p)
{
	spvm_word type = fwd_rd(&p);
	spvm_word id = fwd_rd(&p);
	spvm_word a = fwd_rd(&p);
	spvm_word b = fwd_rd(&p);
	if (!fwd_result_is_f32_vec(fw, type, opcode))
		return;

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t A = FWD_RES(fw, a);
	spvm_result_t B = FWD_RES(fw, b);

	for (spvm_word i = 0; i < R->member_count; i++) {
		float da[FWD_DIRS_MAX], db[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &A->members[i], da);
		fwd_leaf_read(fw, &B->members[i], db);
		float ai = A->members[i].value.f;
		float bi = B->members[i].value.f;

		for (unsigned d = 0; d < fw->dirs; d++) {
			switch (opcode) {
			case SpvOpFAdd:
				dr[d] = da[d] + db[d];
				break;
			case SpvOpFSub:
				dr[d] = da[d] - db[d];
				break;
			case SpvOpFMul:
				dr[d] = ai * db[d] + bi * da[d];
				break;
			case SpvOpFDiv:
				dr[d] = (da[d] * bi - ai * db[d]) / (bi * bi);
				break;
			default:
				dr[d] = 0.0f;
				break;
			}
		}
		fwd_leaf_write(fw, &R->members[i], dr);
	}
}

static void fwd_h_vector_times_scalar(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word type = fwd_rd(&p);
	spvm_word id = fwd_rd(&p);
	spvm_word vec = fwd_rd(&p);
	spvm_word scalar = fwd_rd(&p);
	if (!fwd_result_is_f32_vec(fw, type, SpvOpVectorTimesScalar))
		return;

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t V = FWD_RES(fw, vec);
	spvm_result_t S = FWD_RES(fw, scalar);

	float s = S->members[0].value.f;
	float ds[FWD_DIRS_MAX];
	fwd_leaf_read(fw, &S->members[0], ds);

	/* Every component shares the same scalar tangent: the components must not
	 * be treated as independent. */
	for (spvm_word i = 0; i < R->member_count; i++) {
		float dv[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &V->members[i], dv);
		float vi = V->members[i].value.f;
		for (unsigned d = 0; d < fw->dirs; d++)
			dr[d] = vi * ds[d] + s * dv[d];
		fwd_leaf_write(fw, &R->members[i], dr);
	}
}

static void fwd_h_dot(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word type = fwd_rd(&p);
	spvm_word id = fwd_rd(&p);
	spvm_word v1 = fwd_rd(&p);
	spvm_word v2 = fwd_rd(&p);
	if (!fwd_result_is_f32_vec(fw, type, SpvOpDot))
		return;

	spvm_result_t V1 = FWD_RES(fw, v1);
	spvm_result_t V2 = FWD_RES(fw, v2);
	spvm_result_t R = FWD_RES(fw, id);

	float dr[FWD_DIRS_MAX];
	for (unsigned d = 0; d < fw->dirs; d++)
		dr[d] = 0.0f;

	for (spvm_word i = 0; i < V1->member_count; i++) {
		float d1[FWD_DIRS_MAX], d2[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &V1->members[i], d1);
		fwd_leaf_read(fw, &V2->members[i], d2);
		float x = V1->members[i].value.f;
		float y = V2->members[i].value.f;
		for (unsigned d = 0; d < fw->dirs; d++)
			dr[d] += x * d2[d] + y * d1[d];
	}
	fwd_leaf_write(fw, &R->members[0], dr);
}

/* ------------------------------------------------------------- GLSL ext -- */

static void fwd_h_extinst(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word type = fwd_rd(&p);
	spvm_word id = fwd_rd(&p);
	spvm_word set_id = fwd_rd(&p);
	spvm_word inst = fwd_rd(&p);
	(void)set_id;

	spvm_result_t R = FWD_RES(fw, id);

	switch (inst) {
	case GLSLstd450FAbs: {
		spvm_word x = fwd_rd(&p);
		if (!fwd_result_is_f32_vec(fw, type, SpvOpExtInst))
			return;
		spvm_result_t X = FWD_RES(fw, x);
		for (spvm_word i = 0; i < R->member_count; i++) {
			float dx[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float xi = X->members[i].value.f;
			/* Piecewise convention: the derivative of |x| at x == 0 is 0. */
			float sgn = (xi > 0.0f) ? 1.0f : ((xi < 0.0f) ? -1.0f : 0.0f);
			for (unsigned d = 0; d < fw->dirs; d++)
				dr[d] = sgn * dx[d];
			fwd_leaf_write(fw, &R->members[i], dr);
		}
		break;
	}
	case GLSLstd450Sin:
	case GLSLstd450Cos: {
		spvm_word x = fwd_rd(&p);
		if (!fwd_result_is_f32_vec(fw, type, SpvOpExtInst))
			return;
		spvm_result_t X = FWD_RES(fw, x);
		for (spvm_word i = 0; i < R->member_count; i++) {
			float dx[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float xi = X->members[i].value.f;
			for (unsigned d = 0; d < fw->dirs; d++) {
				if (inst == GLSLstd450Sin)
					dr[d] = cosf(xi) * dx[d];
				else
					dr[d] = -sinf(xi) * dx[d];
			}
			fwd_leaf_write(fw, &R->members[i], dr);
		}
		break;
	}
	case GLSLstd450Sqrt: {
		spvm_word x = fwd_rd(&p);
		if (!fwd_result_is_f32_vec(fw, type, SpvOpExtInst))
			return;
		spvm_result_t X = FWD_RES(fw, x);
		for (spvm_word i = 0; i < R->member_count; i++) {
			float dx[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float ri = R->members[i].value.f; /* sqrt(xi), xi guaranteed > 0 */
			for (unsigned d = 0; d < fw->dirs; d++)
				dr[d] = dx[d] / (2.0f * ri);
			fwd_leaf_write(fw, &R->members[i], dr);
		}
		break;
	}
	case GLSLstd450Length: {
		spvm_word x = fwd_rd(&p);
		if (!fwd_result_is_f32_vec(fw, type, SpvOpExtInst))
			return;
		spvm_result_t X = FWD_RES(fw, x);
		spvm_word n = X->member_count;
		float sum = 0.0f;
		for (spvm_word i = 0; i < n; i++) {
			float xi = X->members[i].value.f;
			sum += xi * xi;
		}
		float len = sqrtf(sum); /* nonzero vector guaranteed */

		float dlen[FWD_DIRS_MAX];
		for (unsigned d = 0; d < fw->dirs; d++)
			dlen[d] = 0.0f;
		for (spvm_word i = 0; i < n; i++) {
			float dx[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float xi = X->members[i].value.f;
			for (unsigned d = 0; d < fw->dirs; d++)
				dlen[d] += xi * dx[d] / len;
		}
		fwd_leaf_write(fw, &R->members[0], dlen);
		break;
	}
	case GLSLstd450Normalize: {
		spvm_word x = fwd_rd(&p);
		if (!fwd_result_is_f32_vec(fw, type, SpvOpExtInst))
			return;
		spvm_result_t X = FWD_RES(fw, x);
		spvm_word n = X->member_count;
		float sum = 0.0f;
		for (spvm_word i = 0; i < n; i++) {
			float xi = X->members[i].value.f;
			sum += xi * xi;
		}
		float len = sqrtf(sum); /* nonzero vector guaranteed */

		float dlen[FWD_DIRS_MAX];
		for (unsigned d = 0; d < fw->dirs; d++)
			dlen[d] = 0.0f;
		for (spvm_word i = 0; i < n; i++) {
			float dx[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float xi = X->members[i].value.f;
			for (unsigned d = 0; d < fw->dirs; d++)
				dlen[d] += xi * dx[d] / len;
		}

		/* n_i = x_i / L; dn_i = (dx_i - n_i * dL) / L. The shared dL couples
		 * all components, so they are never differentiated independently. */
		for (spvm_word i = 0; i < R->member_count; i++) {
			float dx[FWD_DIRS_MAX], dr[FWD_DIRS_MAX];
			fwd_leaf_read(fw, &X->members[i], dx);
			float ni = R->members[i].value.f;
			for (unsigned d = 0; d < fw->dirs; d++)
				dr[d] = (dx[d] - ni * dlen[d]) / len;
			fwd_leaf_write(fw, &R->members[i], dr);
		}
		break;
	}
	default:
		fwd_fail(fw, SpvOpExtInst, "GLSL.std.450 instruction %d is not differentiated", (int)inst);
		break;
	}
}

/* ------------------------------------------------------- data movement --- */

static void fwd_h_store(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word ptr_id = fwd_rd(&p);
	spvm_word val_id = fwd_rd(&p);
	spvm_result_t P = FWD_RES(fw, ptr_id);
	spvm_result_t V = FWD_RES(fw, val_id);
	fwd_copy_region(fw, P->members, V->members, P->member_count);
}

static void fwd_h_load(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word ptr_id = fwd_rd(&p);
	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t P = FWD_RES(fw, ptr_id);
	fwd_copy_region(fw, R->members, P->members, P->member_count);
}

static void fwd_h_copy_memory(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word target = fwd_rd(&p);
	spvm_word source = fwd_rd(&p);
	spvm_result_t T = FWD_RES(fw, target);
	spvm_result_t S = FWD_RES(fw, source);
	fwd_copy_region(fw, T->members, S->members, T->member_count);
}

static void fwd_h_copy_object(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word op = fwd_rd(&p);
	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t O = FWD_RES(fw, op);
	fwd_copy_region(fw, R->members, O->members, O->member_count);
}

static void fwd_h_phi(spvm_forward_t fw, spvm_word word_count, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word pairs = (word_count - 2) / 2;

	spvm_state_t st = fw->state;
	spvm_word parent = st->function_stack_cfg_parent[st->function_stack_current];
	spvm_word selected = -1;

	for (spvm_word i = 0; i < pairs; i++) {
		spvm_word variable = fwd_rd(&p);
		spvm_word pred_parent = fwd_rd(&p);
		if (pred_parent == parent)
			selected = variable;
	}

	if (selected < 0) {
		fwd_fail(fw, SpvOpPhi, "OpPhi predecessor does not match the primal control-flow state");
		return;
	}

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t S = FWD_RES(fw, selected);
	/* OpPhi copies the values of the actually selected predecessor. */
	fwd_copy_region(fw, R->members, S->members, R->member_count);
}

static void fwd_h_select(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word cond = fwd_rd(&p);
	spvm_word obj1 = fwd_rd(&p);
	spvm_word obj2 = fwd_rd(&p);

	spvm_byte cond_value = FWD_RES(fw, cond)->members[0].value.b;
	spvm_word chosen = cond_value ? obj1 : obj2;

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t S = FWD_RES(fw, chosen);
	fwd_copy_region(fw, R->members, S->members, R->member_count);
}

static void fwd_h_composite_construct(spvm_forward_t fw, spvm_word word_count, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word count = word_count - 2; /* constituent ids */

	spvm_result_t R = FWD_RES(fw, id);
	spvm_member_t out = R->members;

	/* Mirror spvm_execute_OpCompositeConstruct() placement exactly. */
	for (spvm_word k = 0; k < count; k++) {
		spvm_word cid = fwd_rd(&p);
		spvm_result_t C = FWD_RES(fw, cid);

		if (R->type == spvm_value_type_vector && C->type == spvm_value_type_vector) {
			for (spvm_word j = 0; j < C->member_count; j++) {
				float tmp[FWD_DIRS_MAX];
				fwd_leaf_read(fw, &C->members[j], tmp);
				fwd_leaf_write(fw, &out[j], tmp);
			}
			out += C->member_count;
		} else {
			if (out->member_count == 0) {
				float tmp[FWD_DIRS_MAX];
				fwd_leaf_read(fw, &C->members[0], tmp);
				fwd_leaf_write(fw, out, tmp);
			} else {
				fwd_copy_region(fw, out->members, C->members, C->member_count);
			}
			out++;
		}
	}
}

static void fwd_h_composite_extract(spvm_forward_t fw, spvm_word word_count, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word value = fwd_rd(&p);
	spvm_word index_count = word_count - 4;

	spvm_word idx = fwd_rd(&p);
	spvm_member_t node = FWD_RES(fw, value)->members + idx;
	for (spvm_word k = 1; k < index_count; k++) {
		idx = fwd_rd(&p);
		node = node->members + idx;
	}

	spvm_result_t R = FWD_RES(fw, id);
	if (node->member_count != 0)
		fwd_copy_region(fw, R->members, node->members, node->member_count);
	else
		fwd_copy_region(fw, R->members, node, 1);
}

static void fwd_h_composite_insert(spvm_forward_t fw, spvm_word word_count, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	/*
	 * This VM's OpCompositeInsert executor reads the third operand as the
	 * inserted object and the fourth as the base composite (its copy order
	 * is the reverse of the textual SPIR-V operand order). Mirror the exact
	 * primal movement so tangents follow the values the VM actually stores.
	 */
	spvm_word object_id = fwd_rd(&p);
	spvm_word value_id = fwd_rd(&p);
	spvm_word index_count = word_count - 5;

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t Base = FWD_RES(fw, value_id);
	spvm_result_t Obj = FWD_RES(fw, object_id);

	/* First primal copy: result <- base composite. */
	fwd_copy_region(fw, R->members, Base->members, Base->member_count);

	spvm_word idx = fwd_rd(&p);
	spvm_member_t node = R->members + idx;
	for (spvm_word k = 1; k < index_count; k++) {
		idx = fwd_rd(&p);
		node = node->members + idx;
	}

	/* Second primal copy: insert the object at the indexed node. */
	fwd_copy_region(fw, node, Obj->members, Obj->member_count);
}

static void fwd_h_vector_shuffle(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word v1_id = fwd_rd(&p);
	spvm_word v2_id = fwd_rd(&p);

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t V1 = FWD_RES(fw, v1_id);
	spvm_result_t V2 = FWD_RES(fw, v2_id);

	for (spvm_word i = 0; i < R->member_count; i++) {
		spvm_word lit = fwd_rd(&p);
		const spvm_member* src;
		if (lit >= V1->member_count)
			src = &V2->members[lit - V1->member_count];
		else
			src = &V1->members[lit];

		float tmp[FWD_DIRS_MAX];
		fwd_leaf_read(fw, src, tmp);
		fwd_leaf_write(fw, &R->members[i], tmp);
	}
}

static void fwd_h_vector_extract_dynamic(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word vec_id = fwd_rd(&p);
	spvm_word index_id = fwd_rd(&p);

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t V = FWD_RES(fw, vec_id);
	spvm_word index = (spvm_word)FWD_RES(fw, index_id)->members[0].value.u64;

	if (!(index < 0 || index >= V->member_count)) {
		float tmp[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &V->members[index], tmp);
		fwd_leaf_write(fw, &R->members[0], tmp);
	}
}

static void fwd_h_vector_insert_dynamic(spvm_forward_t fw, fwd_cursor p)
{
	fwd_rd(&p); /* result type */
	spvm_word id = fwd_rd(&p);
	spvm_word vec_id = fwd_rd(&p);
	spvm_word comp_id = fwd_rd(&p);
	spvm_word index_id = fwd_rd(&p);

	spvm_result_t R = FWD_RES(fw, id);
	spvm_result_t V = FWD_RES(fw, vec_id);
	spvm_result_t C = FWD_RES(fw, comp_id);
	spvm_word index = (spvm_word)FWD_RES(fw, index_id)->members[0].value.u64;

	fwd_copy_region(fw, R->members, V->members, R->member_count);
	if (!(index < 0 || index >= R->member_count)) {
		float tmp[FWD_DIRS_MAX];
		fwd_leaf_read(fw, &C->members[0], tmp);
		fwd_leaf_write(fw, &R->members[index], tmp);
	}
}

static void fwd_h_return_value(spvm_forward_t fw, fwd_cursor p)
{
	spvm_word value_id = fwd_rd(&p);
	spvm_state_t st = fw->state;

	/* The OpReturnValue executor already copied the return value into the
	 * call result slot (function_stack_returns[callee frame]) and popped the
	 * frame, so the callee index is current+1 now. */
	spvm_word cur = st->function_stack_current;
	if (cur >= 0 && st->function_stack_returns &&
		cur + 1 < (spvm_word)st->function_stack_count) {
		spvm_word store_id = st->function_stack_returns[cur + 1];
		if (store_id >= 0 && store_id <= (spvm_word)st->owner->bound) {
			spvm_result_t S = FWD_RES(fw, store_id);
			spvm_result_t V = FWD_RES(fw, value_id);
			fwd_copy_region(fw, S->members, V->members, S->member_count);
		}
	}
}

/* ---------------------------------------------------------------- dispatch */

void spvm_forward_note(struct spvm_state* state, spvm_word opcode,
	spvm_word word_count, spvm_source operands)
{
	if (!state)
		return;
	spvm_forward_t fw = state->forward;
	if (!fw || fw->failed)
		return;

	fwd_cursor p = operands;

	switch (opcode) {
	/* Differentiated floating-point arithmetic. */
	case SpvOpFNegate:
		fwd_h_fnegate(fw, p);
		break;
	case SpvOpFAdd:
	case SpvOpFSub:
	case SpvOpFMul:
	case SpvOpFDiv:
		fwd_h_binop(fw, opcode, p);
		break;
	case SpvOpVectorTimesScalar:
		fwd_h_vector_times_scalar(fw, p);
		break;
	case SpvOpDot:
		fwd_h_dot(fw, p);
		break;
	case SpvOpExtInst:
		fwd_h_extinst(fw, p);
		break;

	/* Memory / aliasing / aggregates / control data flow. */
	case SpvOpStore:
		fwd_h_store(fw, p);
		break;
	case SpvOpLoad:
		fwd_h_load(fw, p);
		break;
	case SpvOpCopyMemory:
		fwd_h_copy_memory(fw, p);
		break;
	case SpvOpCopyObject:
		fwd_h_copy_object(fw, p);
		break;
	case SpvOpAccessChain:
		/* Repoints result->members at existing slots; the address-keyed
		 * shadow store follows automatically. */
		break;
	case SpvOpCompositeConstruct:
		fwd_h_composite_construct(fw, word_count, p);
		break;
	case SpvOpCompositeExtract:
		fwd_h_composite_extract(fw, word_count, p);
		break;
	case SpvOpCompositeInsert:
		fwd_h_composite_insert(fw, word_count, p);
		break;
	case SpvOpVectorShuffle:
		fwd_h_vector_shuffle(fw, p);
		break;
	case SpvOpVectorExtractDynamic:
		fwd_h_vector_extract_dynamic(fw, p);
		break;
	case SpvOpVectorInsertDynamic:
		fwd_h_vector_insert_dynamic(fw, p);
		break;
	case SpvOpPhi:
		fwd_h_phi(fw, word_count, p);
		break;
	case SpvOpSelect:
		fwd_h_select(fw, p);
		break;
	case SpvOpReturnValue:
		fwd_h_return_value(fw, p);
		break;
	case SpvOpFunctionCall:
	case SpvOpReturn:
	case SpvOpLabel:
	case SpvOpBranch:
	case SpvOpBranchConditional:
	case SpvOpSwitch:
	case SpvOpKill:
	case SpvOpPtrEqual:
	case SpvOpPtrNotEqual:
	case SpvOpLine:
	case SpvOpNoLine:
		/* No tangent data: calls rebind member pointers (handled by slot
		 * identity), control flow follows the primal path, debug/predicate
		 * results have zero tangent. */
		break;

	/* Integer / bit / logical / comparison / int<->float conversions: their
	 * tangents are zero by convention (indices, counters, predicates). */
	case SpvOpSNegate:
	case SpvOpIAdd:
	case SpvOpISub:
	case SpvOpIMul:
	case SpvOpUDiv:
	case SpvOpSDiv:
	case SpvOpUMod:
	case SpvOpSMod:
	case SpvOpShiftRightLogical:
	case SpvOpShiftRightArithmetic:
	case SpvOpShiftLeftLogical:
	case SpvOpBitwiseOr:
	case SpvOpBitwiseAnd:
	case SpvOpBitwiseXor:
	case SpvOpNot:
	case SpvOpAny:
	case SpvOpAll:
	case SpvOpIsNan:
	case SpvOpIsInf:
	case SpvOpLogicalEqual:
	case SpvOpLogicalNotEqual:
	case SpvOpLogicalAnd:
	case SpvOpLogicalOr:
	case SpvOpLogicalNot:
	case SpvOpIEqual:
	case SpvOpINotEqual:
	case SpvOpUGreaterThan:
	case SpvOpSGreaterThan:
	case SpvOpUGreaterThanEqual:
	case SpvOpSGreaterThanEqual:
	case SpvOpULessThan:
	case SpvOpSLessThan:
	case SpvOpULessThanEqual:
	case SpvOpSLessThanEqual:
	case SpvOpFOrdEqual:
	case SpvOpFOrdNotEqual:
	case SpvOpFOrdLessThan:
	case SpvOpFOrdGreaterThan:
	case SpvOpFOrdLessThanEqual:
	case SpvOpFOrdGreaterThanEqual:
	case SpvOpFUnordEqual:
	case SpvOpFUnordNotEqual:
	case SpvOpFUnordLessThan:
	case SpvOpFUnordGreaterThan:
	case SpvOpFUnordLessThanEqual:
	case SpvOpFUnordGreaterThanEqual:
	case SpvOpConvertFToU:
	case SpvOpConvertFToS:
	case SpvOpConvertUToF:
	case SpvOpConvertSToF:
	case SpvOpUConvert:
	case SpvOpSConvert:
	case SpvOpEmitVertex:
	case SpvOpEndPrimitive:
	case SpvOpEmitStreamVertex:
	case SpvOpEndStreamPrimitive:
	case SpvOpControlBarrier:
		break;

	default:
		/* Unknown / out-of-scope opcode: flag it only when it actually
		 * produces float32-bearing values, so non-float instructions stay
		 * silent. The primal executor has already run untouched. */
		if (word_count >= 2 && fwd_type_has_f32(state->results, operands[0], 0))
			fwd_fail(fw, opcode, "unsupported floating-point opcode %d", (int)opcode);
		break;
	}
}

/* ------------------------------------------------------------- public API -- */

int spvm_forward_create(struct spvm_state* state, unsigned directions, spvm_forward_t* out)
{
	if (!state || !out)
		return SPVM_FWD_ERR_NULL;
	if (directions < 1 || directions > SPVM_FWD_MAX_DIRECTIONS)
		return SPVM_FWD_ERR_DIRECTIONS;
	if (state->forward)
		return SPVM_FWD_ERR_BOUND;

	spvm_forward_t fw = (spvm_forward_t)calloc(1, sizeof(struct spvm_forward));
	if (!fw)
		return SPVM_FWD_ERR_NULL;

	fw->state = state;
	fw->dirs = directions;
	fw->failed = SPVM_FWD_NO_FAILURE;
	fw->fail_opcode = -1;
	fw->fail_instruction = -1;
	fw->fail_line = -1;
	fw->map.bucket_count = 256;
	fw->map.buckets = (fwd_entry**)calloc(fw->map.bucket_count, sizeof(fwd_entry*));
	if (!fw->map.buckets) {
		free(fw);
		return SPVM_FWD_ERR_NULL;
	}

	state->forward = fw;
	*out = fw;
	return SPVM_FWD_OK;
}

void spvm_forward_destroy(spvm_forward_t fw)
{
	if (!fw)
		return;
	fwd_map_reset(&fw->map);
	free(fw->map.buckets);
	if (fw->state && fw->state->forward == fw)
		fw->state->forward = NULL;
	free(fw);
}

int spvm_forward_seed(spvm_forward_t fw, spvm_word result_id,
	const spvm_word* path, spvm_word path_len,
	unsigned direction, float value)
{
	if (!fw)
		return SPVM_FWD_ERR_NULL;
	if (fw->failed)
		return SPVM_FWD_ERR_FAILED;
	if (direction >= fw->dirs)
		return SPVM_FWD_ERR_DIR;

	spvm_member_t leaf = NULL;
	int rc = fwd_locate(fw->state, result_id, path, path_len, 1, &leaf);
	if (rc != SPVM_FWD_OK)
		return rc;

	fwd_entry* e = fwd_map_get_or_create(fw, leaf);
	e->d[direction] = value;
	return SPVM_FWD_OK;
}

int spvm_forward_read(spvm_forward_t fw, spvm_word result_id,
	const spvm_word* path, spvm_word path_len,
	unsigned direction, float* out)
{
	if (!fw || !out)
		return SPVM_FWD_ERR_NULL;
	if (fw->failed)
		return SPVM_FWD_ERR_FAILED;
	if (direction >= fw->dirs)
		return SPVM_FWD_ERR_DIR;

	spvm_member_t leaf = NULL;
	int rc = fwd_locate(fw->state, result_id, path, path_len, 0, &leaf);
	if (rc != SPVM_FWD_OK)
		return rc;

	const fwd_entry* e = fwd_map_find(&fw->map, leaf);
	*out = e ? e->d[direction] : 0.0f;
	return SPVM_FWD_OK;
}

void spvm_forward_clear(spvm_forward_t fw)
{
	if (!fw)
		return;
	fwd_map_reset(&fw->map);
	fw->failed = SPVM_FWD_NO_FAILURE;
	fw->fail_opcode = -1;
	fw->fail_instruction = -1;
	fw->fail_line = -1;
	fw->fail_text[0] = '\0';
}

unsigned spvm_forward_directions(spvm_forward_t fw)
{
	return fw ? fw->dirs : 0;
}

int spvm_forward_failure(spvm_forward_t fw)
{
	return fw ? fw->failed : SPVM_FWD_NO_FAILURE;
}

spvm_word spvm_forward_failure_opcode(spvm_forward_t fw)
{
	return fw ? fw->fail_opcode : -1;
}

spvm_word spvm_forward_failure_instruction(spvm_forward_t fw)
{
	return fw ? fw->fail_instruction : -1;
}

spvm_word spvm_forward_failure_line(spvm_forward_t fw)
{
	return fw ? fw->fail_line : -1;
}

const char* spvm_forward_failure_text(spvm_forward_t fw)
{
	return fw ? fw->fail_text : "no forward object";
}
