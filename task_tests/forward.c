/*
 * task_tests/forward.c - checks for the optional forward-mode derivative
 * implementation in inc/spvm/forward.h + src/forward.c.
 *
 * Every shader below is a hand-written, readable SPIR-V word fixture that is
 * really executed by SPIRV-VM (the only exception is the Sin cross-check that
 * loads the shipped example/shader.spv). Expected tangents come from
 * independent analytic formulas (computed with libm in this file); primal
 * values are additionally compared against a run with the forward object
 * absent. This file defines task_cases/task_case_count for task_support/driver.c
 * and never defines main.
 */

#include "task_support/check.h"

#include <spvm/forward.h>
#include <spvm/context.h>
#include <spvm/state.h>
#include <spvm/program.h>
#include <spvm/ext/GLSL450.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

/* ----------------------------------------------------------- word builder -- */

#define FBUF_WORDS 4096
typedef struct {
	spvm_word w[FBUF_WORDS];
	size_t n;
} FBuf;

static void fb_word(FBuf* b, spvm_word x)
{
	b->w[b->n++] = x;
}

static void fb_inst(FBuf* b, spvm_word op, const spvm_word* args, int nargs)
{
	b->w[b->n++] = (spvm_word)(((nargs + 1) & 0xffff) << 16 | (op & 0xffff));
	for (int i = 0; i < nargs; i++)
		b->w[b->n++] = args[i];
}

static spvm_word fb_f(float x)
{
	union {
		float f;
		uint32_t u;
	} u;
	u.f = x;
	return (spvm_word)u.u;
}

/* OpVariable operands are (pointer result type, variable result id, storage
 * class) - the type comes first, unlike the id-first shorthand used by some
 * of the other instructions' local arrays. */
static void fb_var(FBuf* b, spvm_word ptr_type, spvm_word var_id, spvm_word storage)
{
	spvm_word a[3] = { ptr_type, var_id, storage };
	fb_inst(b, SpvOpVariable, a, 3);
}

static void fb_string_words(FBuf* b, const char* s)
{
	size_t len = strlen(s) + 1;
	size_t nw = (len + 3) / 4;
	spvm_word a[16];
	memset(a, 0, sizeof(a));
	memcpy(a, s, len);
	for (size_t i = 0; i < nw; i++)
		fb_word(b, a[i]);
}

static void fb_name(FBuf* b, spvm_word id, const char* s)
{
	size_t nw = (strlen(s) + 1 + 3) / 4;
	b->w[b->n++] = (spvm_word)((2 + nw) << 16 | SpvOpName);
	fb_word(b, id);
	fb_string_words(b, s);
}

static void fb_string(FBuf* b, spvm_word id, const char* s)
{
	size_t nw = (strlen(s) + 1 + 3) / 4;
	b->w[b->n++] = (spvm_word)((2 + nw) << 16 | SpvOpString);
	fb_word(b, id);
	fb_string_words(b, s);
}

static void fb_ext_import(FBuf* b, spvm_word id, const char* s)
{
	size_t nw = (strlen(s) + 1 + 3) / 4;
	b->w[b->n++] = (spvm_word)((2 + nw) << 16 | SpvOpExtInstImport);
	fb_word(b, id);
	fb_string_words(b, s);
}

static void fb_entry(FBuf* b, spvm_word main_id, const char* name,
	const spvm_word* ifaces, int nif)
{
	size_t nw = (strlen(name) + 1 + 3) / 4;
	b->w[b->n++] = (spvm_word)((3 + nw + nif) << 16 | SpvOpEntryPoint);
	fb_word(b, 4); /* SpvExecutionModelFragment */
	fb_word(b, main_id);
	fb_string_words(b, name);
	for (int i = 0; i < nif; i++)
		fb_word(b, ifaces[i]);
}

static void fb_header(FBuf* b)
{
	fb_word(b, 0x07230203); /* SpvMagicNumber */
	fb_word(b, 0x00010400); /* SPIR-V 1.4 */
	fb_word(b, 0);          /* generator */
	fb_word(b, 256);        /* bound */
	fb_word(b, 0);          /* schema */
}

static int nearf(float a, float b, float eps)
{
	float d = a - b;
	if (d < 0)
		d = -d;
	return d <= eps;
}

static spvm_word result_id(spvm_state_t s, spvm_result_t r)
{
	return (spvm_word)(r - s->results);
}

/* ------------------------------------------------------------- VM helper -- */

typedef struct {
	spvm_context_t ctx;
	spvm_program_t prog;
	spvm_state_t st;
	spvm_ext_opcode_func* ext;
} TVM;

static int tvm_open(TVM* v, FBuf* b, int with_glsl)
{
	memset(v, 0, sizeof(*v));
	v->ctx = spvm_context_initialize();
	v->prog = spvm_program_create(v->ctx, b->w, b->n);
	if (!v->prog)
		return 0;
	v->st = spvm_state_create(v->prog);
	if (!v->st)
		return 0;
	if (with_glsl) {
		v->ext = spvm_build_glsl450_ext();
		spvm_state_set_extension(v->st, "GLSL.std.450", v->ext);
	}
	return 1;
}

static void tvm_close(TVM* v)
{
	if (v->st)
		spvm_state_delete(v->st);
	if (v->prog)
		spvm_program_delete(v->prog);
	if (v->ext)
		free(v->ext);
	if (v->ctx)
		spvm_context_deinitialize(v->ctx);
}

static void run_main(TVM* v, spvm_word main_id)
{
	spvm_state_prepare(v->st, main_id);
	spvm_state_call_function(v->st);
}

#define CHECK_READ(fw, rid, patharr, plen, dir, expected, eps) do {          \
	float _got = 0.0f;                                                      \
	int _rc = spvm_forward_read((fw), (rid), (patharr), (plen), (dir), &_got); \
	TASK_CHECK(_rc == SPVM_FWD_OK);                                         \
	TASK_CHECK(nearf(_got, (expected), (eps)));                             \
} while (0)

/* ============================================ Fixture A: Normalize + Dot == */

enum {
	ND_VOID = 1, ND_FT = 2, ND_F = 3, ND_I32 = 5,
	ND_C0 = 6, ND_C1 = 7, ND_C2 = 8,
	ND_V3 = 10, ND_STRUCT = 12,
	ND_PTR_U_STRUCT = 11, ND_PTR_U_V3 = 13, ND_PTR_U_F = 14, ND_PTR_O_F = 17,
	ND_UB = 15, ND_OUTD = 16, ND_EXT = 19,
	ND_MAIN = 20, ND_LBL = 21,
	ND_PV = 30, ND_LV = 31, ND_N = 32, ND_PW = 33, ND_LW = 34, ND_D = 35
};

static void build_nd(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	fb_ext_import(b, ND_EXT, "GLSL.std.450");
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { ND_UB, ND_OUTD };
		fb_entry(b, ND_MAIN, "main", ifaces, 2);
	}
	fb_name(b, ND_MAIN, "main");
	fb_name(b, ND_UB, "uBlock");
	fb_name(b, ND_OUTD, "outD");

	a[0] = ND_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = ND_FT; a[1] = ND_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = ND_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = ND_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = ND_I32; a[1] = ND_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = ND_I32; a[1] = ND_C1; a[2] = 1; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = ND_I32; a[1] = ND_C2; a[2] = 2; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = ND_V3; a[1] = ND_F; a[2] = 3; fb_inst(b, SpvOpTypeVector, a, 3);
	a[0] = ND_STRUCT; a[1] = ND_V3; a[2] = ND_V3; fb_inst(b, SpvOpTypeStruct, a, 3);
	a[0] = ND_PTR_U_STRUCT; a[1] = 2 /*Uniform*/; a[2] = ND_STRUCT;
	fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = ND_PTR_U_V3; a[1] = 2; a[2] = ND_V3; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = ND_PTR_U_F; a[1] = 2; a[2] = ND_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = ND_PTR_O_F; a[1] = 3 /*Output*/; a[2] = ND_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, ND_PTR_U_STRUCT, ND_UB, 2);
	fb_var(b, ND_PTR_O_F, ND_OUTD, 3);

	a[0] = ND_VOID; a[1] = ND_MAIN; a[2] = 0; a[3] = ND_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = ND_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* pv = &uBlock.v (struct member 0) */
	a[0] = ND_PTR_U_V3; a[1] = ND_PV; a[2] = ND_UB; a[3] = ND_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = ND_V3; a[1] = ND_LV; a[2] = ND_PV; fb_inst(b, SpvOpLoad, a, 3);
	/* n = Normalize(lv); GLSL inst 69 */
	a[0] = ND_V3; a[1] = ND_N; a[2] = ND_EXT; a[3] = 69; a[4] = ND_LV;
	fb_inst(b, SpvOpExtInst, a, 5);
	/* pw = &uBlock.w (struct member 1) */
	a[0] = ND_PTR_U_V3; a[1] = ND_PW; a[2] = ND_UB; a[3] = ND_C1;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = ND_V3; a[1] = ND_LW; a[2] = ND_PW; fb_inst(b, SpvOpLoad, a, 3);
	/* d = Dot(n, lw) */
	a[0] = ND_F; a[1] = ND_D; a[2] = ND_N; a[3] = ND_LW;
	fb_inst(b, SpvOpDot, a, 4);
	a[0] = ND_OUTD; a[1] = ND_D; fb_inst(b, SpvOpStore, a, 2);
	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static void nd_set_primal(spvm_state_t s)
{
	/* uBlock { vec3 v = (3,4,0); vec3 w = (1,2,2) } */
	s->results[ND_UB].members[0].members[0].value.f = 3.0f;
	s->results[ND_UB].members[0].members[1].value.f = 4.0f;
	s->results[ND_UB].members[0].members[2].value.f = 0.0f;
	s->results[ND_UB].members[1].members[0].value.f = 1.0f;
	s->results[ND_UB].members[1].members[1].value.f = 2.0f;
	s->results[ND_UB].members[1].members[2].value.f = 2.0f;
}

static int case_arithmetic_normalize_dot(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_nd(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 1));
	nd_set_primal(vm.st);

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 2, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, ND_MAIN);

	spvm_word p_vx[2] = { 0, 0 }; /* uBlock.v.x */
	spvm_word p_vy[2] = { 0, 1 }; /* uBlock.v.y */
	TASK_CHECK(spvm_forward_seed(fw, ND_UB, p_vx, 2, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, ND_UB, p_vy, 2, 1, 1.0f) == SPVM_FWD_OK);

	spvm_state_call_function(vm.st);

	/* primal: d = dot(normalize(3,4,0), (1,2,2)) = 2.2 */
	TASK_CHECK(nearf(vm.st->results[ND_OUTD].members[0].value.f, 2.2f, 1e-6f));

	/* direction 0 = d/d(v.x) with dv=(1,0,0): -0.064 */
	CHECK_READ(fw, ND_OUTD, (spvm_word[]){ 0 }, 1, 0, -0.064f, 2e-4f);
	/* direction 1 = d/d(v.y) with dv=(0,1,0): 0.048 */
	CHECK_READ(fw, ND_OUTD, (spvm_word[]){ 0 }, 1, 1, 0.048f, 2e-4f);

	/* Normalize component tangents (correlated rule). */
	CHECK_READ(fw, ND_N, (spvm_word[]){ 0 }, 1, 0, 0.128f, 2e-4f);
	CHECK_READ(fw, ND_N, (spvm_word[]){ 1 }, 1, 0, -0.096f, 2e-4f);
	CHECK_READ(fw, ND_N, (spvm_word[]){ 0 }, 1, 1, -0.096f, 2e-4f);
	CHECK_READ(fw, ND_N, (spvm_word[]){ 1 }, 1, 1, 0.072f, 2e-4f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);

	/* primal cross-check against a run with no forward object */
	FBuf b2;
	memset(&b2, 0, sizeof(b2));
	build_nd(&b2);
	TVM ref;
	TASK_CHECK(tvm_open(&ref, &b2, 1));
	nd_set_primal(ref.st);
	run_main(&ref, ND_MAIN);
	TASK_CHECK(nearf(ref.st->results[ND_OUTD].members[0].value.f, 2.2f, 1e-6f));
	tvm_close(&ref);
	return 0;
}

static int case_arithmetic_entrypoints_match(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_nd(&b);

	spvm_context_t ctx = spvm_context_initialize();
	spvm_program_t prog = spvm_program_create(ctx, b.w, b.n);
	TASK_CHECK(prog);
	spvm_ext_opcode_func* ext = spvm_build_glsl450_ext();

	spvm_state_t s_call = spvm_state_create(prog);
	spvm_state_t s_step = spvm_state_create(prog);
	TASK_CHECK(s_call && s_step);
	spvm_state_set_extension(s_call, "GLSL.std.450", ext);
	spvm_state_set_extension(s_step, "GLSL.std.450", ext);
	nd_set_primal(s_call);
	nd_set_primal(s_step);

	spvm_forward_t fw_call = NULL, fw_step = NULL;
	TASK_CHECK(spvm_forward_create(s_call, 2, &fw_call) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_create(s_step, 2, &fw_step) == SPVM_FWD_OK);

	spvm_state_prepare(s_call, ND_MAIN);
	spvm_state_prepare(s_step, ND_MAIN);
	spvm_word p_vx[2] = { 0, 0 };
	spvm_word p_vy[2] = { 0, 1 };
	spvm_forward_seed(fw_call, ND_UB, p_vx, 2, 0, 1.0f);
	spvm_forward_seed(fw_call, ND_UB, p_vy, 2, 1, 1.0f);
	spvm_forward_seed(fw_step, ND_UB, p_vx, 2, 0, 1.0f);
	spvm_forward_seed(fw_step, ND_UB, p_vy, 2, 1, 1.0f);

	/* entry point 1: call_function */
	spvm_state_call_function(s_call);

	/* entry point 2: single opcode steps until the function returns */
	while (s_step->code_current)
		spvm_state_step_opcode(s_step);

	spvm_word p0[1] = { 0 };
	for (unsigned d = 0; d < 2; d++) {
		float dc = 0, ds = 0;
		TASK_CHECK(spvm_forward_read(fw_call, ND_OUTD, p0, 1, d, &dc) == SPVM_FWD_OK);
		TASK_CHECK(spvm_forward_read(fw_step, ND_OUTD, p0, 1, d, &ds) == SPVM_FWD_OK);
		TASK_CHECK(nearf(dc, ds, 1e-6f));
	}
	TASK_CHECK(nearf(s_call->results[ND_OUTD].members[0].value.f,
		s_step->results[ND_OUTD].members[0].value.f, 1e-7f));
	TASK_CHECK(nearf(s_call->results[ND_OUTD].members[0].value.f, 2.2f, 1e-6f));

	spvm_forward_destroy(fw_call);
	spvm_forward_destroy(fw_step);
	spvm_state_delete(s_call);
	spvm_state_delete(s_step);
	spvm_program_delete(prog);
	free(ext);
	spvm_context_deinitialize(ctx);
	return 0;
}

/* ============================================= Fixture B: GLSL math chain == */

enum {
	GM_VOID = 1, GM_FT = 2, GM_F = 3, GM_I32 = 4,
	GM_C0 = 5, GM_C1 = 6, GM_C2 = 7, GM_C3 = 8, GM_V3 = 9,
	GM_STRUCT_IN = 10, GM_PTR_U_IN = 11, GM_PTR_U_F = 12, GM_PTR_U_V3 = 13,
	GM_UB = 14, GM_OUT_STRUCT = 15, GM_PTR_O_OUT = 16, GM_OUT = 17,
	GM_PTR_O_F = 18, GM_EXT = 19, GM_MAIN = 20, GM_LBL = 21,
	GM_PX = 30, GM_LX = 31, GM_CX = 32,
	GM_PY = 33, GM_LY = 34, GM_AY = 35,
	GM_PV = 36, GM_LV = 37, GM_LN = 38, GM_SL = 39,
	GM_OC0 = 40, GM_OC1 = 41, GM_OC2 = 42, GM_OC3 = 43
};

static void build_math(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	fb_ext_import(b, GM_EXT, "GLSL.std.450");
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { GM_UB, GM_OUT };
		fb_entry(b, GM_MAIN, "main", ifaces, 2);
	}
	fb_name(b, GM_MAIN, "main");
	fb_name(b, GM_UB, "params");
	fb_name(b, GM_OUT, "out");

	a[0] = GM_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = GM_FT; a[1] = GM_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = GM_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = GM_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = GM_I32; a[1] = GM_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = GM_I32; a[1] = GM_C1; a[2] = 1; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = GM_I32; a[1] = GM_C2; a[2] = 2; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = GM_I32; a[1] = GM_C3; a[2] = 3; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = GM_V3; a[1] = GM_F; a[2] = 3; fb_inst(b, SpvOpTypeVector, a, 3);
	/* struct Params { float x; float y; vec3 v; } */
	a[0] = GM_STRUCT_IN; a[1] = GM_F; a[2] = GM_F; a[3] = GM_V3;
	fb_inst(b, SpvOpTypeStruct, a, 4);
	a[0] = GM_PTR_U_IN; a[1] = 2; a[2] = GM_STRUCT_IN; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = GM_PTR_U_F; a[1] = 2; a[2] = GM_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = GM_PTR_U_V3; a[1] = 2; a[2] = GM_V3; fb_inst(b, SpvOpTypePointer, a, 3);
	/* struct Out { float cosx; float absy; float len; float sqrtlen; } */
	a[0] = GM_OUT_STRUCT; a[1] = GM_F; a[2] = GM_F; a[3] = GM_F; a[4] = GM_F;
	fb_inst(b, SpvOpTypeStruct, a, 5);
	a[0] = GM_PTR_O_OUT; a[1] = 3; a[2] = GM_OUT_STRUCT; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = GM_PTR_O_F; a[1] = 3; a[2] = GM_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, GM_PTR_U_IN, GM_UB, 2);
	fb_var(b, GM_PTR_O_OUT, GM_OUT, 3);

	a[0] = GM_VOID; a[1] = GM_MAIN; a[2] = 0; a[3] = GM_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = GM_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* x = params.x; cosx = Cos(x) (GLSL 14) */
	a[0] = GM_PTR_U_F; a[1] = GM_PX; a[2] = GM_UB; a[3] = GM_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_F; a[1] = GM_LX; a[2] = GM_PX; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = GM_F; a[1] = GM_CX; a[2] = GM_EXT; a[3] = 14; a[4] = GM_LX;
	fb_inst(b, SpvOpExtInst, a, 5);

	/* y = params.y; absy = FAbs(y) (GLSL 4), y is negative here */
	a[0] = GM_PTR_U_F; a[1] = GM_PY; a[2] = GM_UB; a[3] = GM_C1;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_F; a[1] = GM_LY; a[2] = GM_PY; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = GM_F; a[1] = GM_AY; a[2] = GM_EXT; a[3] = 4; a[4] = GM_LY;
	fb_inst(b, SpvOpExtInst, a, 5);

	/* v = params.v; len = Length(v) (GLSL 66); sqrtlen = Sqrt(len) (GLSL 31) */
	a[0] = GM_PTR_U_V3; a[1] = GM_PV; a[2] = GM_UB; a[3] = GM_C2;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_V3; a[1] = GM_LV; a[2] = GM_PV; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = GM_F; a[1] = GM_LN; a[2] = GM_EXT; a[3] = 66; a[4] = GM_LV;
	fb_inst(b, SpvOpExtInst, a, 5);
	a[0] = GM_F; a[1] = GM_SL; a[2] = GM_EXT; a[3] = 31; a[4] = GM_LN;
	fb_inst(b, SpvOpExtInst, a, 5);

	/* write the four outputs through member access chains */
	a[0] = GM_PTR_O_F; a[1] = GM_OC0; a[2] = GM_OUT; a[3] = GM_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_OC0; a[1] = GM_CX; fb_inst(b, SpvOpStore, a, 2);
	a[0] = GM_PTR_O_F; a[1] = GM_OC1; a[2] = GM_OUT; a[3] = GM_C1;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_OC1; a[1] = GM_AY; fb_inst(b, SpvOpStore, a, 2);
	a[0] = GM_PTR_O_F; a[1] = GM_OC2; a[2] = GM_OUT; a[3] = GM_C2;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_OC2; a[1] = GM_LN; fb_inst(b, SpvOpStore, a, 2);
	a[0] = GM_PTR_O_F; a[1] = GM_OC3; a[2] = GM_OUT; a[3] = GM_C3;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = GM_OC3; a[1] = GM_SL; fb_inst(b, SpvOpStore, a, 2);

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_arithmetic_glsl_math(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_math(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 1));
	/* params: x = 0.3, y = -2.0, v = (3,4,0) */
	vm.st->results[GM_UB].members[0].value.f = 0.3f;
	vm.st->results[GM_UB].members[1].value.f = -2.0f;
	vm.st->results[GM_UB].members[2].members[0].value.f = 3.0f;
	vm.st->results[GM_UB].members[2].members[1].value.f = 4.0f;
	vm.st->results[GM_UB].members[2].members[2].value.f = 0.0f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, GM_MAIN);

	spvm_word p_x[1] = { 0 };   /* params.x */
	spvm_word p_y[1] = { 1 };   /* params.y */
	spvm_word p_vx[2] = { 2, 0 }; /* params.v.x */
	TASK_CHECK(spvm_forward_seed(fw, GM_UB, p_x, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, GM_UB, p_y, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, GM_UB, p_vx, 2, 0, 1.0f) == SPVM_FWD_OK);

	spvm_state_call_function(vm.st);

	/* primal values */
	TASK_CHECK(nearf(vm.st->results[GM_OUT].members[0].value.f, cosf(0.3f), 1e-6f));
	TASK_CHECK(nearf(vm.st->results[GM_OUT].members[1].value.f, 2.0f, 1e-6f));
	TASK_CHECK(nearf(vm.st->results[GM_OUT].members[2].value.f, 5.0f, 1e-6f));
	TASK_CHECK(nearf(vm.st->results[GM_OUT].members[3].value.f, sqrtf(5.0f), 1e-6f));

	/* analytic tangents */
	CHECK_READ(fw, GM_OUT, (spvm_word[]){ 0 }, 1, 0, -sinf(0.3f), 2e-5f); /* d cos(x)/dx */
	CHECK_READ(fw, GM_OUT, (spvm_word[]){ 1 }, 1, 0, -1.0f, 1e-5f);       /* d |y|/dy at y<0 */
	CHECK_READ(fw, GM_OUT, (spvm_word[]){ 2 }, 1, 0, 0.6f, 2e-5f);        /* d Length(v)/d vx */
	CHECK_READ(fw, GM_OUT, (spvm_word[]){ 3 }, 1, 0, 0.6f / (2.0f * sqrtf(5.0f)), 2e-5f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);
	return 0;
}

/* ====================================== Shipped example shader Sin cross-check == */

static int case_arithmetic_example_sin(void)
{
	FILE* f = fopen("example/shader.spv", "rb");
	TASK_CHECK(f != NULL);
	if (!f)
		return 1;
	fseek(f, 0, SEEK_END);
	long bytes = ftell(f);
	rewind(f);
	TASK_CHECK(bytes > 20 && (bytes % 4) == 0);
	size_t words = (size_t)bytes / 4;
	spvm_word* w = (spvm_word*)malloc(words * sizeof(spvm_word));
	TASK_CHECK(w != NULL);
	TASK_CHECK(fread(w, 1, (size_t)bytes, f) == (size_t)bytes);
	fclose(f);

	spvm_context_t ctx = spvm_context_initialize();
	spvm_program_t prog = spvm_program_create(ctx, w, words);
	TASK_CHECK(prog != NULL);
	spvm_ext_opcode_func* ext = spvm_build_glsl450_ext();

	spvm_state_t st = spvm_state_create(prog);
	spvm_state_t ref = spvm_state_create(prog);
	TASK_CHECK(st && ref);
	spvm_state_set_extension(st, "GLSL.std.450", ext);
	spvm_state_set_extension(ref, "GLSL.std.450", ext);

	spvm_result_t u = spvm_state_get_result(st, "uBlock");
	spvm_result_t ur = spvm_state_get_result(ref, "uBlock");
	TASK_CHECK(u && ur);
	spvm_member_t info = spvm_state_get_object_member(st, u, "info");
	spvm_member_t time = spvm_state_get_object_member(st, u, "time");
	spvm_member_t infor = spvm_state_get_object_member(ref, ur, "info");
	spvm_member_t timer = spvm_state_get_object_member(ref, ur, "time");
	TASK_CHECK(info && time && infor && timer);
	float iv[2] = { 0.2f, 0.8f };
	spvm_member_set_value_f(info->members, info->member_count, iv);
	spvm_member_set_value_f(infor->members, infor->member_count, iv);
	time->value.f = 0.5f;
	timer->value.f = 0.5f;

	spvm_word main_loc = spvm_state_get_result_location(st, "main");
	spvm_word uid = result_id(st, u);
	spvm_word color_id = 0;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(st, main_loc);
	spvm_word p_time[1] = { 1 }; /* uBlock.time is struct member 1 (scalar via 0th slot) */
	TASK_CHECK(spvm_forward_seed(fw, uid, p_time, 1, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(st);

	spvm_result_t color = spvm_state_get_result(st, "outColor");
	TASK_CHECK(color && color->member_count == 4);
	color_id = result_id(st, color);
	TASK_CHECK(nearf(color->members[0].value.f, 0.2f, 1e-6f));
	TASK_CHECK(nearf(color->members[1].value.f, 0.8f, 1e-6f));
	TASK_CHECK(nearf(color->members[2].value.f, sinf(0.5f), 1e-6f));
	TASK_CHECK(color->members[3].value.f == 1.0f);

	/* color.b = abs(sin(time)); at time=0.5 sin>0 so d/dtime = cos(0.5) */
	CHECK_READ(fw, color_id, (spvm_word[]){ 2 }, 1, 0, cosf(0.5f), 2e-5f);
	/* the seeded time leaf itself keeps its seed */
	CHECK_READ(fw, uid, p_time, 1, 0, 1.0f, 1e-6f);

	spvm_forward_destroy(fw);

	/* primal-only run on the same program for comparison */
	spvm_state_prepare(ref, spvm_state_get_result_location(ref, "main"));
	spvm_state_call_function(ref);
	spvm_result_t cref = spvm_state_get_result(ref, "outColor");
	TASK_CHECK(cref);
	for (int i = 0; i < 4; i++)
		TASK_CHECK(nearf(color->members[i].value.f, cref->members[i].value.f, 1e-7f));

	spvm_state_delete(st);
	spvm_state_delete(ref);
	spvm_program_delete(prog);
	free(ext);
	spvm_context_deinitialize(ctx);
	free(w);
	return 0;
}

/* ====================================== Error latch + API validation case == */

enum {
	FE_VOID = 1, FE_FT = 2, FE_F = 3, FE_I32 = 4, FE_STR = 5,
	FE_F2 = 10, FE_PTR_U_F = 11, FE_UA = 12, FE_PTR_O_F = 13, FE_OUT = 14,
	FE_MAIN = 20, FE_LBL = 21, FE_LA = 30, FE_MOD = 31
};

static void build_fmod(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[1] = { FE_OUT };
		fb_entry(b, FE_MAIN, "main", ifaces, 1);
	}
	fb_name(b, FE_MAIN, "main");
	fb_string(b, FE_STR, "fe_line");

	a[0] = FE_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = FE_FT; a[1] = FE_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = FE_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = FE_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = FE_F; a[1] = FE_F2; a[2] = fb_f(2.0f); fb_inst(b, SpvOpConstant, a, 3);
	a[0] = FE_PTR_U_F; a[1] = 2; a[2] = FE_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = FE_PTR_O_F; a[1] = 3; a[2] = FE_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, FE_PTR_U_F, FE_UA, 2);
	fb_var(b, FE_PTR_O_F, FE_OUT, 3);

	a[0] = FE_VOID; a[1] = FE_MAIN; a[2] = 0; a[3] = FE_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = FE_LBL; fb_inst(b, SpvOpLabel, a, 1);
	/* OpLine %file 42 0: gives the failure an instruction location */
	a[0] = FE_STR; a[1] = 42; a[2] = 0; fb_inst(b, SpvOpLine, a, 3);
	a[0] = FE_F; a[1] = FE_LA; a[2] = FE_UA; fb_inst(b, SpvOpLoad, a, 3);
	/* unsupported float op for the differentiator: FMod(a, 2) */
	a[0] = FE_F; a[1] = FE_MOD; a[2] = FE_LA; a[3] = FE_F2;
	fb_inst(b, SpvOpFMod, a, 4);
	a[0] = FE_OUT; a[1] = FE_MOD; fb_inst(b, SpvOpStore, a, 2);
	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_arithmetic_unsupported_and_api(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_fmod(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	vm.st->results[FE_UA].members[0].value.f = 5.0f;

	spvm_forward_t tmp = (spvm_forward_t)0x1;
	TASK_CHECK(spvm_forward_create(vm.st, 0, &tmp) == SPVM_FWD_ERR_DIRECTIONS);
	TASK_CHECK(spvm_forward_create(vm.st, 5, &tmp) == SPVM_FWD_ERR_DIRECTIONS);
	TASK_CHECK(tmp == (spvm_forward_t)0x1); /* failed create must not write *out */

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_create(vm.st, 1, &tmp) == SPVM_FWD_ERR_BOUND);

	spvm_word p0[1] = { 0 };
	TASK_CHECK(spvm_forward_seed(fw, FE_UA, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	/* invalid seeds must fail and must not change the planted value */
	spvm_word pbad[1] = { 9 };
	TASK_CHECK(spvm_forward_seed(fw, FE_UA, pbad, 1, 0, 99.0f) == SPVM_FWD_ERR_PATH);
	spvm_word pdeep[2] = { 0, 0 };
	TASK_CHECK(spvm_forward_seed(fw, FE_UA, pdeep, 2, 0, 99.0f) == SPVM_FWD_ERR_PATH);
	TASK_CHECK(spvm_forward_seed(fw, FE_UA, p0, 1, 1, 1.0f) == SPVM_FWD_ERR_DIR);
	TASK_CHECK(spvm_forward_seed(fw, FE_F2, p0, 1, 0, 1.0f) == SPVM_FWD_ERR_CONSTANT);
	TASK_CHECK(spvm_forward_seed(NULL, FE_UA, p0, 1, 0, 1.0f) == SPVM_FWD_ERR_NULL);
	{
		float v = 0.0f;
		TASK_CHECK(spvm_forward_read(fw, FE_UA, p0, 1, 0, &v) == SPVM_FWD_OK);
		TASK_CHECK(nearf(v, 1.0f, 1e-7f));
	}

	spvm_state_prepare(vm.st, FE_MAIN);
	spvm_state_call_function(vm.st);

	/* primal execution is untouched and still correct: fmodf(5,2) = 1 */
	TASK_CHECK(nearf(vm.st->results[FE_OUT].members[0].value.f, 1.0f, 1e-6f));

	/* the unsupported FMod latches a located error and blocks reads */
	TASK_CHECK(spvm_forward_failure(fw) == SPVM_FWD_UNSUPPORTED_FLOAT);
	TASK_CHECK(spvm_forward_failure_opcode(fw) == (spvm_word)SpvOpFMod);
	TASK_CHECK(spvm_forward_failure_instruction(fw) > 0);
	TASK_CHECK(spvm_forward_failure_line(fw) == 42);
	TASK_CHECK(spvm_forward_failure_text(fw) != NULL && spvm_forward_failure_text(fw)[0] != '\0');
	{
		float v = 1234.0f;
		TASK_CHECK(spvm_forward_read(fw, FE_OUT, p0, 1, 0, &v) == SPVM_FWD_ERR_FAILED);
		TASK_CHECK(spvm_forward_read(fw, FE_UA, p0, 1, 0, &v) == SPVM_FWD_ERR_FAILED);
	}

	/* clear wipes tangents and the error only */
	spvm_forward_clear(fw);
	TASK_CHECK(spvm_forward_failure(fw) == SPVM_FWD_NO_FAILURE);
	{
		float v = 9.0f;
		TASK_CHECK(spvm_forward_read(fw, FE_UA, p0, 1, 0, &v) == SPVM_FWD_OK);
		TASK_CHECK(v == 0.0f);
	}

	spvm_forward_destroy(fw);
	TASK_CHECK(vm.st->forward == NULL);

	/* the state remains usable through the ordinary API after destroy */
	spvm_state_prepare(vm.st, FE_MAIN);
	spvm_state_call_function(vm.st);
	TASK_CHECK(nearf(vm.st->results[FE_OUT].members[0].value.f, 1.0f, 1e-6f));

	tvm_close(&vm);
	return 0;
}

/* ===================================== Fixture D: pointer sharing vs copy == */

enum {
	AL_VOID = 1, AL_FT = 2, AL_F = 3, AL_I32 = 4, AL_C0 = 5, AL_C3 = 6,
	AL_S = 10, AL_PTR_FN_S = 11, AL_PTR_FN_F = 12, AL_BLK = 13,
	AL_PTR_O_F = 15, AL_OUT_SHARED = 14, AL_OUT_COPY = 16,
	AL_F3 = 18, AL_MAIN = 20, AL_LBL = 21,
	AL_PA = 30, AL_PB = 31, AL_VA = 32, AL_W = 33, AL_RB = 34
};

static void build_alias(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { AL_OUT_SHARED, AL_OUT_COPY };
		fb_entry(b, AL_MAIN, "main", ifaces, 2);
	}
	fb_name(b, AL_MAIN, "main");
	fb_name(b, AL_BLK, "blk");

	a[0] = AL_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = AL_FT; a[1] = AL_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = AL_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = AL_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = AL_I32; a[1] = AL_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AL_S; a[1] = AL_F; a[2] = AL_F; fb_inst(b, SpvOpTypeStruct, a, 3);
	a[0] = AL_PTR_FN_S; a[1] = 7 /*Function*/; a[2] = AL_S; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AL_PTR_FN_F; a[1] = 7; a[2] = AL_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AL_PTR_O_F; a[1] = 3; a[2] = AL_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, AL_PTR_FN_S, AL_BLK, 7);
	fb_var(b, AL_PTR_O_F, AL_OUT_SHARED, 3);
	fb_var(b, AL_PTR_O_F, AL_OUT_COPY, 3);
	/* constant 3.0 for the multiply */
	a[0] = AL_F; a[1] = AL_C3; a[2] = fb_f(3.0f); fb_inst(b, SpvOpConstant, a, 3);

	a[0] = AL_VOID; a[1] = AL_MAIN; a[2] = 0; a[3] = AL_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AL_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* pa = &blk.a ; pb = &blk.a  (two pointers to the same member) */
	a[0] = AL_PTR_FN_F; a[1] = AL_PA; a[2] = AL_BLK; a[3] = AL_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = AL_PTR_FN_F; a[1] = AL_PB; a[2] = AL_BLK; a[3] = AL_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	/* va = Load(pa): an independent value copy of the old a */
	a[0] = AL_F; a[1] = AL_VA; a[2] = AL_PA; fb_inst(b, SpvOpLoad, a, 3);
	/* w = va * 3  -> tangent 3 (seed a = 1) */
	a[0] = AL_F; a[1] = AL_W; a[2] = AL_VA; a[3] = AL_C3;
	fb_inst(b, SpvOpFMul, a, 4);
	/* Store(pa, w): write through one pointer */
	a[0] = AL_PA; a[1] = AL_W; fb_inst(b, SpvOpStore, a, 2);
	/* rb = Load(pb): read through the other pointer -> must see new tangent */
	a[0] = AL_F; a[1] = AL_RB; a[2] = AL_PB; fb_inst(b, SpvOpLoad, a, 3);
	/* outputs: shared-read result and the earlier independent copy */
	a[0] = AL_OUT_SHARED; a[1] = AL_RB; fb_inst(b, SpvOpStore, a, 2);
	a[0] = AL_OUT_COPY; a[1] = AL_VA; fb_inst(b, SpvOpStore, a, 2);

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_aliases_pointer_sharing(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_alias(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	vm.st->results[AL_BLK].members[0].value.f = 10.0f; /* blk.a primal */

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, AL_MAIN);
	spvm_word p0[1] = { 0 };
	TASK_CHECK(spvm_forward_seed(fw, AL_BLK, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	/* primal: shared member becomes 30; the early copy stays 10 */
	TASK_CHECK(nearf(vm.st->results[AL_OUT_SHARED].members[0].value.f, 30.0f, 1e-6f));
	TASK_CHECK(nearf(vm.st->results[AL_OUT_COPY].members[0].value.f, 10.0f, 1e-6f));

	/* pointer sharing: write via pa, read via pb sees tangent 3 */
	CHECK_READ(fw, AL_OUT_SHARED, p0, 1, 0, 3.0f, 1e-5f);
	CHECK_READ(fw, AL_PB, p0, 1, 0, 3.0f, 1e-5f);
	CHECK_READ(fw, AL_PA, p0, 1, 0, 3.0f, 1e-5f);
	/* value copy independence: the loaded copy keeps tangent 1 */
	CHECK_READ(fw, AL_OUT_COPY, p0, 1, 0, 1.0f, 1e-5f);
	CHECK_READ(fw, AL_VA, p0, 1, 0, 1.0f, 1e-5f);

	spvm_forward_destroy(fw);

	/* primal-only reference run on the same fixture */
	FBuf b2;
	memset(&b2, 0, sizeof(b2));
	build_alias(&b2);
	TVM ref;
	TASK_CHECK(tvm_open(&ref, &b2, 0));
	ref.st->results[AL_BLK].members[0].value.f = 10.0f;
	run_main(&ref, AL_MAIN);
	TASK_CHECK(nearf(ref.st->results[AL_OUT_SHARED].members[0].value.f, 30.0f, 1e-6f));
	TASK_CHECK(nearf(ref.st->results[AL_OUT_COPY].members[0].value.f, 10.0f, 1e-6f));
	TASK_CHECK(nearf(ref.st->results[AL_OUT_SHARED].members[0].value.f,
		vm.st->results[AL_OUT_SHARED].members[0].value.f, 1e-7f));
	TASK_CHECK(nearf(ref.st->results[AL_OUT_COPY].members[0].value.f,
		vm.st->results[AL_OUT_COPY].members[0].value.f, 1e-7f));
	tvm_close(&ref);
	tvm_close(&vm);
	return 0;
}

/* ========================= Fixture E: multi-level helper aggregate alias == */

enum {
	AH_VOID = 1, AH_FT_VOID = 2, AH_F = 3, AH_I32 = 4,
	AH_C0 = 5, AH_C2 = 6, AH_C4 = 7, AH_C1 = 8, AH_C3 = 9,
	AH_V4 = 10, AH_ARR4 = 11, AH_BOX = 12,
	AH_PTR_PR_BOX = 13, AH_BOXV = 14, AH_PTR_PR_F = 15,
	AH_PTR_FN_F = 16, AH_FT_PTRF = 17, AH_FT_VALF = 18,
	AH_PTR_O_F = 20, AH_OUT_RET = 19, AH_OUT_MEM = 21, AH_OUT_VAL = 22,
	AH_F1 = 34, AH_F2 = 35, AH_F3 = 36,
	AH_INNER = 30, AH_IP = 31, AH_ILBL = 32, AH_IV = 33, AH_IR = 37,
	AH_ILOC = 38, AH_ILV = 39,
	AH_OUTER = 40, AH_OP = 41, AH_OLBL = 42, AH_OCALL = 43, AH_OMUL = 44,
	AH_ADDK = 45, AH_AKX = 46, AH_KLBL = 47, AH_KADD = 48,
	AH_MAIN = 50, AH_MLBL = 51,
	AH_EP = 52, AH_OC = 53, AH_VC = 54, AH_BACK = 55
};

static void build_helper_alias(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[3] = { AH_OUT_RET, AH_OUT_MEM, AH_OUT_VAL };
		fb_entry(b, AH_MAIN, "main", ifaces, 3);
	}
	fb_name(b, AH_MAIN, "main");
	fb_name(b, AH_BOXV, "box");

	a[0] = AH_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = AH_FT_VOID; a[1] = AH_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = AH_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = AH_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = AH_I32; a[1] = AH_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_I32; a[1] = AH_C1; a[2] = 1; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_I32; a[1] = AH_C2; a[2] = 2; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_I32; a[1] = AH_C3; a[2] = 3; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_I32; a[1] = AH_C4; a[2] = 4; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_V4; a[1] = AH_F; a[2] = 4; fb_inst(b, SpvOpTypeVector, a, 3);
	a[0] = AH_ARR4; a[1] = AH_F; a[2] = AH_C4; fb_inst(b, SpvOpTypeArray, a, 3);
	/* Box { float[4] vals; vec4 v; } */
	a[0] = AH_BOX; a[1] = AH_ARR4; a[2] = AH_V4; fb_inst(b, SpvOpTypeStruct, a, 3);
	a[0] = AH_PTR_PR_BOX; a[1] = 6 /*Private*/; a[2] = AH_BOX;
	fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AH_PTR_PR_F; a[1] = 6; a[2] = AH_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AH_PTR_FN_F; a[1] = 7 /*Function*/; a[2] = AH_F;
	fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AH_PTR_O_F; a[1] = 3; a[2] = AH_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AH_FT_PTRF; a[1] = AH_F; a[2] = AH_PTR_FN_F;
	fb_inst(b, SpvOpTypeFunction, a, 3);
	a[0] = AH_FT_VALF; a[1] = AH_F; a[2] = AH_F;
	fb_inst(b, SpvOpTypeFunction, a, 3);
	fb_var(b, AH_PTR_PR_BOX, AH_BOXV, 6);
	fb_var(b, AH_PTR_O_F, AH_OUT_RET, 3);
	fb_var(b, AH_PTR_O_F, AH_OUT_MEM, 3);
	fb_var(b, AH_PTR_O_F, AH_OUT_VAL, 3);
	a[0] = AH_F; a[1] = AH_F1; a[2] = fb_f(1.0f); fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_F; a[1] = AH_F2; a[2] = fb_f(2.0f); fb_inst(b, SpvOpConstant, a, 3);
	a[0] = AH_F; a[1] = AH_F3; a[2] = fb_f(3.0f); fb_inst(b, SpvOpConstant, a, 3);

	/* ---- inner: float inner(float* p) { *p = *p + 1; return *p; } plus a
	 *      Function-local variable that must never receive the global seed. */
	a[0] = AH_F; a[1] = AH_INNER; a[2] = 0; a[3] = AH_FT_PTRF;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AH_PTR_FN_F; a[1] = AH_IP; a[2] = 7; fb_inst(b, SpvOpFunctionParameter, a, 3);
	a[0] = AH_ILBL; fb_inst(b, SpvOpLabel, a, 1);
	fb_var(b, AH_PTR_FN_F, AH_ILOC, 7);
	a[0] = AH_ILOC; a[1] = AH_F1; fb_inst(b, SpvOpStore, a, 2);
	a[0] = AH_F; a[1] = AH_ILV; a[2] = AH_ILOC; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AH_F; a[1] = AH_IV; a[2] = AH_IP; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AH_F; a[1] = AH_IR; a[2] = AH_IV; a[3] = AH_F1;
	fb_inst(b, SpvOpFAdd, a, 4);
	a[0] = AH_IP; a[1] = AH_IR; fb_inst(b, SpvOpStore, a, 2);
	a[0] = AH_IR; fb_inst(b, SpvOpReturnValue, a, 1);
	fb_inst(b, SpvOpFunctionEnd, a, 0);

	/* ---- outer: float outer(float* p) { return inner(p) * 2; } */
	a[0] = AH_F; a[1] = AH_OUTER; a[2] = 0; a[3] = AH_FT_PTRF;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AH_PTR_FN_F; a[1] = AH_OP; a[2] = 7; fb_inst(b, SpvOpFunctionParameter, a, 3);
	a[0] = AH_OLBL; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = AH_F; a[1] = AH_OCALL; a[2] = AH_INNER; a[3] = AH_OP;
	fb_inst(b, SpvOpFunctionCall, a, 4);
	a[0] = AH_F; a[1] = AH_OMUL; a[2] = AH_OCALL; a[3] = AH_F2;
	fb_inst(b, SpvOpFMul, a, 4);
	a[0] = AH_OMUL; fb_inst(b, SpvOpReturnValue, a, 1);
	fb_inst(b, SpvOpFunctionEnd, a, 0);

	/* ---- addk: float addk(float x) { return x + 3; } (value parameter) */
	a[0] = AH_F; a[1] = AH_ADDK; a[2] = 0; a[3] = AH_FT_VALF;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AH_F; a[1] = AH_AKX; a[2] = 7; fb_inst(b, SpvOpFunctionParameter, a, 3);
	a[0] = AH_KLBL; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = AH_F; a[1] = AH_KADD; a[2] = AH_AKX; a[3] = AH_F3;
	fb_inst(b, SpvOpFAdd, a, 4);
	a[0] = AH_KADD; fb_inst(b, SpvOpReturnValue, a, 1);
	fb_inst(b, SpvOpFunctionEnd, a, 0);

	/* ---- main: overwrite box.vals[2] through two helper levels, then call a
	 *      value-parameter helper on the returned slot. */
	a[0] = AH_VOID; a[1] = AH_MAIN; a[2] = 0; a[3] = AH_FT_VOID;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AH_MLBL; fb_inst(b, SpvOpLabel, a, 1);
	/* ep = &box.vals[2]: struct member 0 (array), array index 2 */
	a[0] = AH_PTR_PR_F; a[1] = AH_EP; a[2] = AH_BOXV; a[3] = AH_C0; a[4] = AH_C2;
	fb_inst(b, SpvOpAccessChain, a, 5);
	a[0] = AH_F; a[1] = AH_OC; a[2] = AH_OUTER; a[3] = AH_EP;
	fb_inst(b, SpvOpFunctionCall, a, 4);
	a[0] = AH_F; a[1] = AH_VC; a[2] = AH_ADDK; a[3] = AH_OC;
	fb_inst(b, SpvOpFunctionCall, a, 4);
	a[0] = AH_F; a[1] = AH_BACK; a[2] = AH_EP; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AH_OUT_RET; a[1] = AH_OC; fb_inst(b, SpvOpStore, a, 2);
	a[0] = AH_OUT_MEM; a[1] = AH_BACK; fb_inst(b, SpvOpStore, a, 2);
	a[0] = AH_OUT_VAL; a[1] = AH_VC; fb_inst(b, SpvOpStore, a, 2);
	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_aliases_helper_aggregate(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_helper_alias(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	/* box.vals[2] primal = 5 */
	vm.st->results[AH_BOXV].members[0].members[2].value.f = 5.0f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, AH_MAIN);
	spvm_word p_box2[2] = { 0, 2 }; /* box.vals[2] */
	TASK_CHECK(spvm_forward_seed(fw, AH_BOXV, p_box2, 2, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	spvm_word p0[1] = { 0 };
	/* outer returns inner result (5+1=6) *2 = 12, tangent 1*2 = 2 */
	TASK_CHECK(nearf(vm.st->results[AH_OUT_RET].members[0].value.f, 12.0f, 1e-6f));
	CHECK_READ(fw, AH_OUT_RET, p0, 1, 0, 2.0f, 1e-5f);
	/* the aggregate member was overwritten inside the helpers: 5+1 = 6, d=1 */
	TASK_CHECK(nearf(vm.st->results[AH_OUT_MEM].members[0].value.f, 6.0f, 1e-6f));
	CHECK_READ(fw, AH_OUT_MEM, p0, 1, 0, 1.0f, 1e-5f);
	/* value parameter addk(outer result 12) = 15, tangent stays 2 */
	TASK_CHECK(nearf(vm.st->results[AH_OUT_VAL].members[0].value.f, 15.0f, 1e-6f));
	CHECK_READ(fw, AH_OUT_VAL, p0, 1, 0, 2.0f, 1e-5f);
	/* the seeded nested leaf itself carries the post-overwrite tangent */
	CHECK_READ(fw, AH_BOXV, p_box2, 2, 0, 1.0f, 1e-5f);
	/* Function-local storage inside the helper never got the global seed */
	CHECK_READ(fw, AH_ILOC, p0, 1, 0, 0.0f, 1e-7f);
	CHECK_READ(fw, AH_ILV, p0, 1, 0, 0.0f, 1e-7f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);

	FBuf b2;
	memset(&b2, 0, sizeof(b2));
	build_helper_alias(&b2);
	TVM ref;
	TASK_CHECK(tvm_open(&ref, &b2, 0));
	ref.st->results[AH_BOXV].members[0].members[2].value.f = 5.0f;
	run_main(&ref, AH_MAIN);
	TASK_CHECK(nearf(ref.st->results[AH_OUT_RET].members[0].value.f, 12.0f, 1e-6f));
	TASK_CHECK(nearf(ref.st->results[AH_OUT_MEM].members[0].value.f, 6.0f, 1e-6f));
	TASK_CHECK(nearf(ref.st->results[AH_OUT_VAL].members[0].value.f, 15.0f, 1e-6f));
	tvm_close(&ref);
	return 0;
}

/* ============================ Fixture F: CopyMemory / CopyObject ========== */

enum {
	CM_VOID = 1, CM_FT = 2, CM_F = 3, CM_I32 = 4, CM_C0 = 5,
	CM_S = 10, CM_PTR_PR_S = 11, CM_A = 12, CM_B = 13,
	CM_PTR_O_F = 15, CM_OUT0 = 14, CM_OUT1 = 16, CM_PTR_PR_F = 17,
	CM_MAIN = 20, CM_LBL = 21,
	CM_PB0 = 31, CM_LB0 = 32, CM_CO = 33, CM_EX = 34
};

static void build_copymemory(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { CM_OUT0, CM_OUT1 };
		fb_entry(b, CM_MAIN, "main", ifaces, 2);
	}
	fb_name(b, CM_MAIN, "main");

	a[0] = CM_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = CM_FT; a[1] = CM_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = CM_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = CM_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = CM_I32; a[1] = CM_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = CM_S; a[1] = CM_F; a[2] = CM_F; fb_inst(b, SpvOpTypeStruct, a, 3);
	a[0] = CM_PTR_PR_S; a[1] = 6; a[2] = CM_S; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = CM_PTR_PR_F; a[1] = 6; a[2] = CM_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = CM_PTR_O_F; a[1] = 3; a[2] = CM_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, CM_PTR_PR_S, CM_A, 6);
	fb_var(b, CM_PTR_PR_S, CM_B, 6);
	fb_var(b, CM_PTR_O_F, CM_OUT0, 3);
	fb_var(b, CM_PTR_O_F, CM_OUT1, 3);

	a[0] = CM_VOID; a[1] = CM_MAIN; a[2] = 0; a[3] = CM_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = CM_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* OpCopyMemory B <- A (aggregate value copy) */
	a[0] = CM_B; a[1] = CM_A; fb_inst(b, SpvOpCopyMemory, a, 2);
	/* read B.member0 through an access chain */
	a[0] = CM_PTR_PR_F; a[1] = CM_PB0; a[2] = CM_B; a[3] = CM_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = CM_F; a[1] = CM_LB0; a[2] = CM_PB0; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = CM_OUT0; a[1] = CM_LB0; fb_inst(b, SpvOpStore, a, 2);
	/* OpCopyObject co <- A then CompositeExtract member 0 */
	a[0] = CM_S; a[1] = CM_CO; a[2] = CM_A; fb_inst(b, SpvOpCopyObject, a, 3);
	a[0] = CM_F; a[1] = CM_EX; a[2] = CM_CO; a[3] = 0;
	fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = CM_OUT1; a[1] = CM_EX; fb_inst(b, SpvOpStore, a, 2);

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_aliases_copymemory(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_copymemory(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	vm.st->results[CM_A].members[0].value.f = 7.0f;
	vm.st->results[CM_A].members[1].value.f = 8.0f;

	/* the copy destinations own distinct slot storage */
	TASK_CHECK(vm.st->results[CM_B].members != vm.st->results[CM_A].members);
	TASK_CHECK(vm.st->results[CM_CO].members != vm.st->results[CM_A].members);

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, CM_MAIN);
	spvm_word p0[1] = { 0 };
	TASK_CHECK(spvm_forward_seed(fw, CM_A, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	TASK_CHECK(nearf(vm.st->results[CM_OUT0].members[0].value.f, 7.0f, 1e-6f));
	TASK_CHECK(nearf(vm.st->results[CM_OUT1].members[0].value.f, 7.0f, 1e-6f));
	CHECK_READ(fw, CM_OUT0, p0, 1, 0, 1.0f, 1e-5f); /* CopyMemory propagated */
	CHECK_READ(fw, CM_OUT1, p0, 1, 0, 1.0f, 1e-5f); /* CopyObject+Extract */

	spvm_forward_destroy(fw);
	tvm_close(&vm);
	return 0;
}

/* ========================= Fixture G: finite Phi loop + local array ======= */

enum {
	LP_VOID = 1, LP_FT = 2, LP_F = 3, LP_I32 = 4, LP_BOOL = 8,
	LP_C0 = 5, LP_C1 = 6, LP_C4 = 7, LP_C2 = 23, LP_C3 = 24, LP_C5 = 25,
	LP_ARR4 = 10, LP_PTR_FN_ARR = 11, LP_ARR = 12,
	LP_PTR_F = 13, LP_PTR_U_F = 14, LP_UX = 15,
	LP_OUTS = 17, LP_PTR_O_OUTS = 18, LP_OUT = 19, LP_PTR_O_F = 22,
	LP_F0 = 20, LP_F_BIG = 21,
	LP_MAIN = 30, LP_ENTRY = 31, LP_HEADER = 32, LP_BODY = 33,
	LP_LATCH = 34, LP_EXIT = 35,
	LP_I = 40, LP_INEXT = 41, LP_ACC = 42, LP_ACCNEXT = 43, LP_COND = 44,
	LP_XI = 45, LP_V = 46, LP_LX = 47, LP_AE = 48,
	LP_XCMP = 49, LP_SEL = 50,
	LP_OA = 51, LP_OS = 52,
	LP_AP0 = 60, LP_AP1 = 61, LP_AP2 = 62, LP_AP3 = 63,
	LP_AL0 = 64, LP_AL1 = 65, LP_AL2 = 66, LP_AL3 = 67,
	LP_OP0 = 70, LP_OP1 = 71, LP_OP2 = 72, LP_OP3 = 73
};

static void build_loop(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { LP_UX, LP_OUT };
		fb_entry(b, LP_MAIN, "main", ifaces, 2);
	}
	fb_name(b, LP_MAIN, "main");
	fb_name(b, LP_UX, "x");
	fb_name(b, LP_OUT, "out");

	a[0] = LP_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = LP_FT; a[1] = LP_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = LP_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = LP_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	a[0] = LP_BOOL; fb_inst(b, SpvOpTypeBool, a, 1);
	a[0] = LP_I32; a[1] = LP_C0; a[2] = 0; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_I32; a[1] = LP_C1; a[2] = 1; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_I32; a[1] = LP_C2; a[2] = 2; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_I32; a[1] = LP_C3; a[2] = 3; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_I32; a[1] = LP_C4; a[2] = 4; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_I32; a[1] = LP_C5; a[2] = 5; fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_ARR4; a[1] = LP_F; a[2] = LP_C4; fb_inst(b, SpvOpTypeArray, a, 3);
	a[0] = LP_PTR_FN_ARR; a[1] = 7; a[2] = LP_ARR4; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = LP_PTR_F; a[1] = 7; a[2] = LP_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = LP_PTR_U_F; a[1] = 2; a[2] = LP_F; fb_inst(b, SpvOpTypePointer, a, 3);
	/* Out { float acc; float sel; float a0; float a1; float a2; float a3; } */
	a[0] = LP_OUTS;
	a[1] = LP_F; a[2] = LP_F; a[3] = LP_F; a[4] = LP_F; a[5] = LP_F; a[6] = LP_F;
	fb_inst(b, SpvOpTypeStruct, a, 7);
	a[0] = LP_PTR_O_OUTS; a[1] = 3; a[2] = LP_OUTS; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = LP_PTR_O_F; a[1] = 3; a[2] = LP_F; fb_inst(b, SpvOpTypePointer, a, 3);
	/* Function-local array arr[4], overwritten element by element in the loop */
	fb_var(b, LP_PTR_FN_ARR, LP_ARR, 7 /*Function*/);
	fb_var(b, LP_PTR_U_F, LP_UX, 2);
	fb_var(b, LP_PTR_O_OUTS, LP_OUT, 3);
	a[0] = LP_F; a[1] = LP_F0; a[2] = fb_f(0.0f); fb_inst(b, SpvOpConstant, a, 3);
	a[0] = LP_F; a[1] = LP_F_BIG; a[2] = fb_f(100.0f); fb_inst(b, SpvOpConstant, a, 3);

	a[0] = LP_VOID; a[1] = LP_MAIN; a[2] = 0; a[3] = LP_FT;
	fb_inst(b, SpvOpFunction, a, 4);

	/* entry */
	a[0] = LP_ENTRY; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = LP_HEADER; fb_inst(b, SpvOpBranch, a, 1);

	/* header: loop-carried Phi values */
	a[0] = LP_HEADER; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = LP_I32; a[1] = LP_I; a[2] = LP_C0; a[3] = LP_ENTRY;
	a[4] = LP_INEXT; a[5] = LP_LATCH;
	fb_inst(b, SpvOpPhi, a, 6);
	a[0] = LP_F; a[1] = LP_ACC; a[2] = LP_F0; a[3] = LP_ENTRY;
	a[4] = LP_ACCNEXT; a[5] = LP_LATCH;
	fb_inst(b, SpvOpPhi, a, 6);
	a[0] = LP_BOOL; a[1] = LP_COND; a[2] = LP_I; a[3] = LP_C4;
	fb_inst(b, SpvOpSLessThan, a, 4);
	a[0] = LP_COND; a[1] = LP_BODY; a[2] = LP_EXIT;
	fb_inst(b, SpvOpBranchConditional, a, 3);

	/* body: arr[i] = x + int(i); acc += x + i */
	a[0] = LP_BODY; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = LP_F; a[1] = LP_XI; a[2] = LP_I; fb_inst(b, SpvOpConvertSToF, a, 3);
	a[0] = LP_F; a[1] = LP_LX; a[2] = LP_UX; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = LP_F; a[1] = LP_V; a[2] = LP_LX; a[3] = LP_XI; fb_inst(b, SpvOpFAdd, a, 4);
	a[0] = LP_PTR_F; a[1] = LP_AE; a[2] = LP_ARR; a[3] = LP_I;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = LP_AE; a[1] = LP_V; fb_inst(b, SpvOpStore, a, 2);
	a[0] = LP_F; a[1] = LP_ACCNEXT; a[2] = LP_ACC; a[3] = LP_V;
	fb_inst(b, SpvOpFAdd, a, 4);
	a[0] = LP_I32; a[1] = LP_INEXT; a[2] = LP_I; a[3] = LP_C1;
	fb_inst(b, SpvOpIAdd, a, 4);
	a[0] = LP_LATCH; fb_inst(b, SpvOpBranch, a, 1);

	/* latch */
	a[0] = LP_LATCH; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = LP_HEADER; fb_inst(b, SpvOpBranch, a, 1);

	/* exit: Select takes acc because x > 0 is true */
	a[0] = LP_EXIT; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = LP_BOOL; a[1] = LP_XCMP; a[2] = LP_LX; a[3] = LP_F0;
	fb_inst(b, SpvOpFOrdGreaterThan, a, 4);
	a[0] = LP_F; a[1] = LP_SEL; a[2] = LP_XCMP; a[3] = LP_ACC; a[4] = LP_F_BIG;
	fb_inst(b, SpvOpSelect, a, 5);

	/* out.acc = acc ; out.sel = sel */
	a[0] = LP_PTR_O_F; a[1] = LP_OA; a[2] = LP_OUT; a[3] = LP_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = LP_OA; a[1] = LP_ACC; fb_inst(b, SpvOpStore, a, 2);
	a[0] = LP_PTR_O_F; a[1] = LP_OS; a[2] = LP_OUT; a[3] = LP_C1;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = LP_OS; a[1] = LP_SEL; fb_inst(b, SpvOpStore, a, 2);

	/* copy arr[0..3] into out.a0..a3 (the loop above overwrote arr in order) */
	{
		spvm_word idx_ids[4] = { LP_C0, LP_C1, LP_C2, LP_C3 };  /* array indices */
		spvm_word out_idx[4] = { LP_C2, LP_C3, LP_C4, LP_C5 }; /* Out members 2..5 */
		for (int k = 0; k < 4; k++) {
			spvm_word ap = LP_AP0 + k;
			spvm_word al = LP_AL0 + k;
			spvm_word op = LP_OP0 + k;
			a[0] = LP_PTR_F; a[1] = ap; a[2] = LP_ARR; a[3] = idx_ids[k];
			fb_inst(b, SpvOpAccessChain, a, 4);
			a[0] = LP_F; a[1] = al; a[2] = ap; fb_inst(b, SpvOpLoad, a, 3);
			a[0] = LP_PTR_O_F; a[1] = op; a[2] = LP_OUT; a[3] = out_idx[k];
			fb_inst(b, SpvOpAccessChain, a, 4);
			a[0] = op; a[1] = al; fb_inst(b, SpvOpStore, a, 2);
		}
	}

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_control_phi_loop(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_loop(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	vm.st->results[LP_UX].members[0].value.f = 0.5f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 2, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, LP_MAIN);
	spvm_word p0[1] = { 0 };
	TASK_CHECK(spvm_forward_seed(fw, LP_UX, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, LP_UX, p0, 1, 1, 0.5f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	/* primal: acc = sum_{i=0..3}(0.5+i) = 8; sel selects acc; arr[k]=0.5+k */
	TASK_CHECK(nearf(vm.st->results[LP_OUT].members[0].value.f, 8.0f, 1e-5f));
	TASK_CHECK(nearf(vm.st->results[LP_OUT].members[1].value.f, 8.0f, 1e-5f));
	for (int k = 0; k < 4; k++)
		TASK_CHECK(nearf(vm.st->results[LP_OUT].members[2 + k].value.f, 0.5f + (float)k, 1e-5f));

	/* acc derivative: d(4x+6)/dx = 4 and 4*0.5 = 2 for the two directions */
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 0, 4.0f, 2e-4f);
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 1, 2.0f, 2e-4f);
	/* Select took the acc predecessor */
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 1 }, 1, 0, 4.0f, 2e-4f);
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 1 }, 1, 1, 2.0f, 2e-4f);
	/* each overwritten local array element keeps the seed tangent */
	for (int k = 0; k < 4; k++) {
		CHECK_READ(fw, LP_OUT, (spvm_word[]){ 2 + k }, 1, 0, 1.0f, 2e-4f);
		CHECK_READ(fw, LP_OUT, (spvm_word[]){ 2 + k }, 1, 1, 0.5f, 2e-4f);
		CHECK_READ(fw, LP_ARR, (spvm_word[]){ k }, 1, 0, 1.0f, 2e-4f);
	}

	spvm_forward_destroy(fw);
	tvm_close(&vm);

	/* primal-only reference */
	FBuf b2;
	memset(&b2, 0, sizeof(b2));
	build_loop(&b2);
	TVM ref;
	TASK_CHECK(tvm_open(&ref, &b2, 0));
	ref.st->results[LP_UX].members[0].value.f = 0.5f;
	run_main(&ref, LP_MAIN);
	TASK_CHECK(nearf(ref.st->results[LP_OUT].members[0].value.f, 8.0f, 1e-5f));
	TASK_CHECK(nearf(ref.st->results[LP_OUT].members[1].value.f, 8.0f, 1e-5f));
	for (int k = 0; k < 4; k++)
		TASK_CHECK(nearf(ref.st->results[LP_OUT].members[2 + k].value.f,
			0.5f + (float)k, 1e-5f));
	tvm_close(&ref);
	return 0;
}

static int case_control_reprepare_rounds(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_loop(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	vm.st->results[LP_UX].members[0].value.f = 0.5f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 2, &fw) == SPVM_FWD_OK);

	spvm_word p0[1] = { 0 };

	/* round 1: prepare, seed, run */
	spvm_state_prepare(vm.st, LP_MAIN);
	spvm_forward_seed(fw, LP_UX, p0, 1, 0, 1.0f);
	spvm_forward_seed(fw, LP_UX, p0, 1, 1, 0.5f);
	spvm_state_call_function(vm.st);
	{
		float d0 = 0, d1 = 0;
		spvm_forward_read(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 0, &d0);
		spvm_forward_read(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 1, &d1);
		TASK_CHECK(nearf(d0, 4.0f, 2e-4f));
		TASK_CHECK(nearf(d1, 2.0f, 2e-4f));
	}

	/* clear + re-prepare + run WITHOUT reseeding: no previous tangents carry */
	spvm_forward_clear(fw);
	TASK_CHECK(spvm_forward_failure(fw) == SPVM_FWD_NO_FAILURE);
	spvm_state_prepare(vm.st, LP_MAIN);
	spvm_state_call_function(vm.st);
	{
		float d0 = 123.0f, d1 = 123.0f;
		TASK_CHECK(spvm_forward_read(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 0, &d0) == SPVM_FWD_OK);
		TASK_CHECK(spvm_forward_read(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 1, &d1) == SPVM_FWD_OK);
		TASK_CHECK(d0 == 0.0f);
		TASK_CHECK(d1 == 0.0f);
		/* primal round still executes the same numeric path */
		TASK_CHECK(nearf(vm.st->results[LP_OUT].members[0].value.f, 8.0f, 1e-5f));
	}

	/* clear again, re-prepare, re-seed: results come back identical */
	spvm_forward_clear(fw);
	spvm_state_prepare(vm.st, LP_MAIN);
	spvm_forward_seed(fw, LP_UX, p0, 1, 0, 1.0f);
	spvm_forward_seed(fw, LP_UX, p0, 1, 1, 0.5f);
	spvm_state_call_function(vm.st);
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 0, 4.0f, 2e-4f);
	CHECK_READ(fw, LP_OUT, (spvm_word[]){ 0 }, 1, 1, 2.0f, 2e-4f);
	CHECK_READ(fw, LP_ARR, (spvm_word[]){ 3 }, 1, 1, 0.5f, 2e-4f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);
	return 0;
}

/* ========================= Fixture H: Sin-only for two-state interleave == */

enum {
	TS_VOID = 1, TS_FT = 2, TS_F = 3, TS_EXT = 10,
	TS_PTR_U_F = 11, TS_UA = 12, TS_PTR_O_F = 13, TS_OUT = 14,
	TS_MAIN = 20, TS_LBL = 21, TS_LA = 30, TS_S = 31
};

static void build_sin_only(FBuf* b)
{
	spvm_word a[8];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	fb_ext_import(b, TS_EXT, "GLSL.std.450");
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { TS_UA, TS_OUT };
		fb_entry(b, TS_MAIN, "main", ifaces, 2);
	}
	fb_name(b, TS_MAIN, "main");

	a[0] = TS_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = TS_FT; a[1] = TS_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = TS_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = TS_PTR_U_F; a[1] = 2; a[2] = TS_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = TS_PTR_O_F; a[1] = 3; a[2] = TS_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, TS_PTR_U_F, TS_UA, 2);
	fb_var(b, TS_PTR_O_F, TS_OUT, 3);

	a[0] = TS_VOID; a[1] = TS_MAIN; a[2] = 0; a[3] = TS_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = TS_LBL; fb_inst(b, SpvOpLabel, a, 1);
	a[0] = TS_F; a[1] = TS_LA; a[2] = TS_UA; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = TS_F; a[1] = TS_S; a[2] = TS_EXT; a[3] = 13 /*Sin*/; a[4] = TS_LA;
	fb_inst(b, SpvOpExtInst, a, 5);
	a[0] = TS_OUT; a[1] = TS_S; fb_inst(b, SpvOpStore, a, 2);
	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_control_two_states_interleave(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_sin_only(&b);

	spvm_context_t ctx = spvm_context_initialize();
	spvm_program_t prog = spvm_program_create(ctx, b.w, b.n);
	TASK_CHECK(prog);
	spvm_ext_opcode_func* ext = spvm_build_glsl450_ext();

	spvm_state_t sa = spvm_state_create(prog);
	spvm_state_t sb = spvm_state_create(prog);
	TASK_CHECK(sa && sb);
	spvm_state_set_extension(sa, "GLSL.std.450", ext);
	spvm_state_set_extension(sb, "GLSL.std.450", ext);

	/* independent primal inputs in the two states sharing one program */
	sa->results[TS_UA].members[0].value.f = 0.3f;
	sb->results[TS_UA].members[0].value.f = 0.7f;

	spvm_forward_t fwA = NULL, fwB = NULL, tmp = NULL;
	TASK_CHECK(spvm_forward_create(sa, 1, &fwA) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_create(sb, 2, &fwB) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_create(sa, 2, &tmp) == SPVM_FWD_ERR_BOUND);

	spvm_state_prepare(sa, TS_MAIN);
	spvm_state_prepare(sb, TS_MAIN);

	spvm_word p0[1] = { 0 };
	TASK_CHECK(spvm_forward_seed(fwA, TS_UA, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fwB, TS_UA, p0, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fwB, TS_UA, p0, 1, 1, 2.0f) == SPVM_FWD_OK);

	/* lockstep interleaved single-step execution of the two states */
	while (sa->code_current || sb->code_current) {
		if (sa->code_current)
			spvm_state_step_opcode(sa);
		if (sb->code_current)
			spvm_state_step_opcode(sb);
	}

	/* state A: one direction on x=0.3 -> d sin(x) = cos(0.3) */
	TASK_CHECK(nearf(sa->results[TS_OUT].members[0].value.f, sinf(0.3f), 1e-6f));
	CHECK_READ(fwA, TS_OUT, p0, 1, 0, cosf(0.3f), 2e-5f);
	{
		float v = 0;
		TASK_CHECK(spvm_forward_read(fwA, TS_OUT, p0, 1, 1, &v) == SPVM_FWD_ERR_DIR);
	}

	/* state B: two directions on x=0.7 -> cos(0.7) and 2*cos(0.7) */
	TASK_CHECK(nearf(sb->results[TS_OUT].members[0].value.f, sinf(0.7f), 1e-6f));
	CHECK_READ(fwB, TS_OUT, p0, 1, 0, cosf(0.7f), 2e-5f);
	CHECK_READ(fwB, TS_OUT, p0, 1, 1, 2.0f * cosf(0.7f), 2e-5f);

	/* destroy A's object: state A keeps working in plain mode, and B is
	 * unaffected by the interleaved history / destruction. */
	spvm_forward_destroy(fwA);
	TASK_CHECK(sa->forward == NULL);
	spvm_state_prepare(sa, TS_MAIN);
	spvm_state_call_function(sa);
	TASK_CHECK(nearf(sa->results[TS_OUT].members[0].value.f, sinf(0.3f), 1e-6f));

	CHECK_READ(fwB, TS_OUT, p0, 1, 0, cosf(0.7f), 2e-5f);
	CHECK_READ(fwB, TS_OUT, p0, 1, 1, 2.0f * cosf(0.7f), 2e-5f);

	/* a new forward object can bind the freed state again */
	spvm_forward_t fwA2 = NULL;
	TASK_CHECK(spvm_forward_create(sa, 1, &fwA2) == SPVM_FWD_OK);
	spvm_state_prepare(sa, TS_MAIN);
	spvm_forward_seed(fwA2, TS_UA, p0, 1, 0, 1.0f);
	spvm_state_call_function(sa);
	CHECK_READ(fwA2, TS_OUT, p0, 1, 0, cosf(0.3f), 2e-5f);

	spvm_forward_destroy(fwA2);
	spvm_forward_destroy(fwB);
	spvm_state_delete(sa);
	spvm_state_delete(sb);
	spvm_program_delete(prog);
	free(ext);
	spvm_context_deinitialize(ctx);
	return 0;
}

/* ========================= Fixture I: every required core float opcode ==== */

enum {
	AO_VOID = 1, AO_FT = 2, AO_F = 3, AO_I32 = 4,
	AO_C0 = 5, AO_C1 = 6, AO_C2 = 7, AO_C3 = 8, AO_C4 = 9,
	AO_C5 = 26, AO_C6 = 27, AO_C7 = 28,
	AO_V3 = 10, AO_PIN = 11, AO_PTR_U_IN = 12, AO_PTR_U_F = 13, AO_PTR_U_V3 = 14,
	AO_UB = 15, AO_OUTS = 16, AO_PTR_O_OUTS = 17, AO_PTR_O_F = 18, AO_OUT = 19,
	AO_MAIN = 20, AO_LBL = 21,
	AO_PA = 30, AO_LA = 31, AO_PB = 32, AO_LB = 33,
	AO_PV = 34, AO_LV = 35, AO_PS = 36, AO_LS = 37,
	AO_NEG = 40, AO_SUB = 41, AO_MUL = 42, AO_DIV = 43, AO_VTS = 44, AO_DOT = 45,
	AO_VT0 = 46, AO_VT1 = 47, AO_VT2 = 48,
	AO_OC0 = 50, AO_OC1 = 51, AO_OC2 = 52, AO_OC3 = 53,
	AO_OC4 = 54, AO_OC5 = 55, AO_OC6 = 56, AO_OC7 = 57
};

static void build_allops(FBuf* b)
{
	spvm_word a[16];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { AO_UB, AO_OUT };
		fb_entry(b, AO_MAIN, "main", ifaces, 2);
	}
	fb_name(b, AO_MAIN, "main");

	a[0] = AO_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = AO_FT; a[1] = AO_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = AO_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = AO_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	/* int constants 0..7 for struct member access chains */
	{
		spvm_word cids[8] = { AO_C0, AO_C1, AO_C2, AO_C3, AO_C4, AO_C5, AO_C6, AO_C7 };
		for (int i = 0; i < 8; i++) {
			a[0] = AO_I32; a[1] = cids[i]; a[2] = (spvm_word)i;
			fb_inst(b, SpvOpConstant, a, 3);
		}
	}
	a[0] = AO_V3; a[1] = AO_F; a[2] = 3; fb_inst(b, SpvOpTypeVector, a, 3);
	/* Params { float a; float b; vec3 v; float s; } */
	a[0] = AO_PIN; a[1] = AO_F; a[2] = AO_F; a[3] = AO_V3; a[4] = AO_F;
	fb_inst(b, SpvOpTypeStruct, a, 5);
	a[0] = AO_PTR_U_IN; a[1] = 2; a[2] = AO_PIN; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AO_PTR_U_F; a[1] = 2; a[2] = AO_F; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AO_PTR_U_V3; a[1] = 2; a[2] = AO_V3; fb_inst(b, SpvOpTypePointer, a, 3);
	/* Out { neg, sub, mul, div, vts0, vts1, vts2, dot } */
	a[0] = AO_OUTS;
	for (int i = 0; i < 8; i++) a[1 + i] = AO_F;
	fb_inst(b, SpvOpTypeStruct, a, 9);
	a[0] = AO_PTR_O_OUTS; a[1] = 3; a[2] = AO_OUTS; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = AO_PTR_O_F; a[1] = 3; a[2] = AO_F; fb_inst(b, SpvOpTypePointer, a, 3);
	fb_var(b, AO_PTR_U_IN, AO_UB, 2);
	fb_var(b, AO_PTR_O_OUTS, AO_OUT, 3);

	a[0] = AO_VOID; a[1] = AO_MAIN; a[2] = 0; a[3] = AO_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = AO_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* load the four inputs */
	a[0] = AO_PTR_U_F; a[1] = AO_PA; a[2] = AO_UB; a[3] = AO_C0;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = AO_F; a[1] = AO_LA; a[2] = AO_PA; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AO_PTR_U_F; a[1] = AO_PB; a[2] = AO_UB; a[3] = AO_C1;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = AO_F; a[1] = AO_LB; a[2] = AO_PB; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AO_PTR_U_V3; a[1] = AO_PV; a[2] = AO_UB; a[3] = AO_C2;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = AO_V3; a[1] = AO_LV; a[2] = AO_PV; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = AO_PTR_U_F; a[1] = AO_PS; a[2] = AO_UB; a[3] = AO_C3;
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = AO_F; a[1] = AO_LS; a[2] = AO_PS; fb_inst(b, SpvOpLoad, a, 3);

	/* the required scalar/vector arithmetic set */
	a[0] = AO_F; a[1] = AO_NEG; a[2] = AO_LA; fb_inst(b, SpvOpFNegate, a, 3);
	a[0] = AO_F; a[1] = AO_SUB; a[2] = AO_LA; a[3] = AO_LB; fb_inst(b, SpvOpFSub, a, 4);
	a[0] = AO_F; a[1] = AO_MUL; a[2] = AO_LA; a[3] = AO_LB; fb_inst(b, SpvOpFMul, a, 4);
	a[0] = AO_F; a[1] = AO_DIV; a[2] = AO_LA; a[3] = AO_LB; fb_inst(b, SpvOpFDiv, a, 4);
	a[0] = AO_V3; a[1] = AO_VTS; a[2] = AO_LV; a[3] = AO_LS;
	fb_inst(b, SpvOpVectorTimesScalar, a, 4);
	a[0] = AO_F; a[1] = AO_DOT; a[2] = AO_VTS; a[3] = AO_LV; fb_inst(b, SpvOpDot, a, 4);

	/* extract the scaled vector components for scalar outputs */
	a[0] = AO_F; a[1] = AO_VT0; a[2] = AO_VTS; a[3] = 0; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = AO_F; a[1] = AO_VT1; a[2] = AO_VTS; a[3] = 1; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = AO_F; a[1] = AO_VT2; a[2] = AO_VTS; a[3] = 2; fb_inst(b, SpvOpCompositeExtract, a, 4);

	/* store the eight results into Out members 0..7 */
	{
		spvm_word chains[8] = { AO_OC0, AO_OC1, AO_OC2, AO_OC3, AO_OC4, AO_OC5, AO_OC6, AO_OC7 };
		spvm_word idxs[8] = { AO_C0, AO_C1, AO_C2, AO_C3, AO_C4, AO_C5, AO_C6, AO_C7 };
		spvm_word vals[8] = { AO_NEG, AO_SUB, AO_MUL, AO_DIV, AO_VT0, AO_VT1, AO_VT2, AO_DOT };
		for (int i = 0; i < 8; i++) {
			a[0] = AO_PTR_O_F; a[1] = chains[i]; a[2] = AO_OUT; a[3] = idxs[i];
			fb_inst(b, SpvOpAccessChain, a, 4);
			a[0] = chains[i]; a[1] = vals[i]; fb_inst(b, SpvOpStore, a, 2);
		}
	}

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_arithmetic_all_core_ops(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_allops(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	/* a=4, b=2, v=(1,2,2), s=3 */
	vm.st->results[AO_UB].members[0].value.f = 4.0f;
	vm.st->results[AO_UB].members[1].value.f = 2.0f;
	vm.st->results[AO_UB].members[2].members[0].value.f = 1.0f;
	vm.st->results[AO_UB].members[2].members[1].value.f = 2.0f;
	vm.st->results[AO_UB].members[2].members[2].value.f = 2.0f;
	vm.st->results[AO_UB].members[3].value.f = 3.0f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, AO_MAIN);
	spvm_word p_a[1] = { 0 };       /* Params.a */
	spvm_word p_b[1] = { 1 };       /* Params.b */
	spvm_word p_vx[2] = { 2, 0 };  /* Params.v.x */
	spvm_word p_s[1] = { 3 };       /* Params.s */
	TASK_CHECK(spvm_forward_seed(fw, AO_UB, p_a, 1, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, AO_UB, p_b, 1, 0, 2.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, AO_UB, p_vx, 2, 0, 1.0f) == SPVM_FWD_OK);
	TASK_CHECK(spvm_forward_seed(fw, AO_UB, p_s, 1, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	/* primal outputs */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[0].value.f, -4.0f, 1e-6f)); /* negate */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[1].value.f, 2.0f, 1e-6f));  /* sub 4-2 */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[2].value.f, 8.0f, 1e-6f));  /* mul */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[3].value.f, 2.0f, 1e-6f));  /* div */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[4].value.f, 3.0f, 1e-6f));  /* vts.x */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[5].value.f, 6.0f, 1e-6f));  /* vts.y */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[6].value.f, 6.0f, 1e-6f));  /* vts.z */
	TASK_CHECK(nearf(vm.st->results[AO_OUT].members[7].value.f, 27.0f, 1e-6f));  /* dot */

	/* analytic tangents (see fixture comment math):
	 * neg: -da = -1
	 * sub: da - db = 1 - 2 = -1
	 * mul: a*db + b*da = 4*2 + 2*1 = 10
	 * div: (da*b - a*db)/b^2 = (2 - 8)/4 = -1.5
	 * vts_i = v_i*ds + s*dv_i -> (4, 2, 2)
	 * dot(vts, v) = 15 */
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 0 }, 1, 0, -1.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 1 }, 1, 0, -1.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 2 }, 1, 0, 10.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 3 }, 1, 0, -1.5f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 4 }, 1, 0, 4.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 5 }, 1, 0, 2.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 6 }, 1, 0, 2.0f, 2e-4f);
	CHECK_READ(fw, AO_OUT, (spvm_word[]){ 7 }, 1, 0, 15.0f, 2e-4f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);
	return 0;
}

/* ============== Fixture J: CompositeInsert / Shuffle / dynamic vectors == */

enum {
	CD_VOID = 1, CD_FT = 2, CD_F = 3, CD_I32 = 4,
	CD_C0 = 5, CD_C1 = 6, CD_C2 = 7, CD_C3 = 8, CD_C4 = 9, CD_C5 = 25,
	CD_V4 = 11, CD_PIN = 12, CD_PTR_U_IN = 13, CD_UB = 14,
	CD_OUTS = 16, CD_PTR_O_OUTS = 17, CD_PTR_O_F = 18, CD_OUT = 19,
	CD_MAIN = 20, CD_LBL = 21,
	CD_PA = 30, CD_LA = 31, CD_PB = 32, CD_LB = 33,
	CD_SH = 34, CD_EX0 = 35, CD_CID = 36, CD_ED = 37, CD_VID = 38,
	CD_E0 = 40, CD_E1 = 41, CD_E2 = 42, CD_E3 = 43, CD_E4 = 44, CD_E5 = 45,
	CD_OC0 = 50, CD_OC1 = 51, CD_OC2 = 52, CD_OC3 = 53, CD_OC4 = 54, CD_OC5 = 55
};

static void build_composite_dyn(FBuf* b)
{
	spvm_word a[16];
	fb_header(b);
	a[0] = 17; fb_inst(b, SpvOpCapability, a, 1);
	a[0] = 0; a[1] = 0; fb_inst(b, SpvOpMemoryModel, a, 2);
	{
		spvm_word ifaces[2] = { CD_UB, CD_OUT };
		fb_entry(b, CD_MAIN, "main", ifaces, 2);
	}
	fb_name(b, CD_MAIN, "main");

	a[0] = CD_VOID; fb_inst(b, SpvOpTypeVoid, a, 1);
	a[0] = CD_FT; a[1] = CD_VOID; fb_inst(b, SpvOpTypeFunction, a, 2);
	a[0] = CD_F; a[1] = 32; fb_inst(b, SpvOpTypeFloat, a, 2);
	a[0] = CD_I32; a[1] = 32; a[2] = 1; fb_inst(b, SpvOpTypeInt, a, 3);
	{
		spvm_word cids[6] = { CD_C0, CD_C1, CD_C2, CD_C3, CD_C4, CD_C5 };
		for (int i = 0; i < 6; i++) {
			a[0] = CD_I32; a[1] = cids[i]; a[2] = (spvm_word)i;
			fb_inst(b, SpvOpConstant, a, 3);
		}
	}
	a[0] = CD_V4; a[1] = CD_F; a[2] = 4; fb_inst(b, SpvOpTypeVector, a, 3);
	/* Params { vec4 a; vec4 b; } */
	a[0] = CD_PIN; a[1] = CD_V4; a[2] = CD_V4; fb_inst(b, SpvOpTypeStruct, a, 3);
	a[0] = CD_PTR_U_IN; a[1] = 2; a[2] = CD_PIN; fb_inst(b, SpvOpTypePointer, a, 3);
	/* Output pointer to the Out struct (the struct type CD_OUTS is declared
	 * just below; setup scan fills all type results before execution). */
	a[0] = CD_PTR_O_OUTS; a[1] = 3; a[2] = CD_OUTS; fb_inst(b, SpvOpTypePointer, a, 3);
	a[0] = CD_PTR_O_F; a[1] = 3; a[2] = CD_F; fb_inst(b, SpvOpTypePointer, a, 3);
	/* Out { float o0..o5 } */
	a[0] = CD_OUTS;
	a[1] = CD_F; a[2] = CD_F; a[3] = CD_F; a[4] = CD_F; a[5] = CD_F; a[6] = CD_F;
	fb_inst(b, SpvOpTypeStruct, a, 7);
	fb_var(b, CD_PTR_U_IN, CD_UB, 2);
	fb_var(b, CD_PTR_O_OUTS, CD_OUT, 3);

	a[0] = CD_VOID; a[1] = CD_MAIN; a[2] = 0; a[3] = CD_FT;
	fb_inst(b, SpvOpFunction, a, 4);
	a[0] = CD_LBL; fb_inst(b, SpvOpLabel, a, 1);

	/* pointers/loads for the two uniform vectors */
	a[0] = CD_PTR_U_IN; a[1] = CD_PA; a[2] = CD_UB; a[3] = CD_C0; /* member 0 = a */
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = CD_V4; a[1] = CD_LA; a[2] = CD_PA; fb_inst(b, SpvOpLoad, a, 3);
	a[0] = CD_PTR_U_IN; a[1] = CD_PB; a[2] = CD_UB; a[3] = CD_C1; /* member 1 = b */
	fb_inst(b, SpvOpAccessChain, a, 4);
	a[0] = CD_V4; a[1] = CD_LB; a[2] = CD_PB; fb_inst(b, SpvOpLoad, a, 3);

	/* shuffle: (a0, b0, a1, b1) using literals 0, 4, 1, 5 */
	a[0] = CD_V4; a[1] = CD_SH; a[2] = CD_LA; a[3] = CD_LB;
	a[4] = 0; a[5] = 4; a[6] = 1; a[7] = 5;
	fb_inst(b, SpvOpVectorShuffle, a, 8);

	/* ex0 = extract a.x (a0), the seeded derivative-bearing scalar */
	a[0] = CD_F; a[1] = CD_EX0; a[2] = CD_LA; a[3] = 0;
	fb_inst(b, SpvOpCompositeExtract, a, 4);

	/* CompositeInsert in THIS VM's operand order [type,id,object,base,index]:
	 * cid = sh with component 3 replaced by ex0. */
	a[0] = CD_V4; a[1] = CD_CID; a[2] = CD_EX0; a[3] = CD_SH; a[4] = 3;
	fb_inst(b, SpvOpCompositeInsert, a, 5);

	/* dynamic extract of cid component 3 (index constant 3) */
	a[0] = CD_F; a[1] = CD_ED; a[2] = CD_CID; a[3] = CD_C3;
	fb_inst(b, SpvOpVectorExtractDynamic, a, 4);

	/* dynamic insert into lb at component 1 with ex0 */
	a[0] = CD_V4; a[1] = CD_VID; a[2] = CD_LB; a[3] = CD_EX0; a[4] = CD_C1;
	fb_inst(b, SpvOpVectorInsertDynamic, a, 5);

	/* scalar outputs via extracts */
	a[0] = CD_F; a[1] = CD_E0; a[2] = CD_SH; a[3] = 0; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = CD_F; a[1] = CD_E1; a[2] = CD_CID; a[3] = 3; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = CD_F; a[1] = CD_E2; a[2] = CD_ED; a[3] = 0; fb_inst(b, SpvOpCopyObject, a, 3); /* copy ED */
	a[0] = CD_F; a[1] = CD_E3; a[2] = CD_VID; a[3] = 1; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = CD_F; a[1] = CD_E4; a[2] = CD_VID; a[3] = 0; fb_inst(b, SpvOpCompositeExtract, a, 4);
	a[0] = CD_F; a[1] = CD_E5; a[2] = CD_SH; a[3] = 1; fb_inst(b, SpvOpCompositeExtract, a, 4);

	/* store E0..E5 into Out members 0..5 */
	{
		spvm_word chains[6] = { CD_OC0, CD_OC1, CD_OC2, CD_OC3, CD_OC4, CD_OC5 };
		spvm_word idxs[6] = { CD_C0, CD_C1, CD_C2, CD_C3, CD_C4, CD_C5 };
		spvm_word vals[6] = { CD_E0, CD_E1, CD_E2, CD_E3, CD_E4, CD_E5 };
		for (int i = 0; i < 6; i++) {
			a[0] = CD_PTR_O_F; a[1] = chains[i]; a[2] = CD_OUT; a[3] = idxs[i];
			fb_inst(b, SpvOpAccessChain, a, 4);
			a[0] = chains[i]; a[1] = vals[i]; fb_inst(b, SpvOpStore, a, 2);
		}
	}

	fb_inst(b, SpvOpReturn, a, 0);
	fb_inst(b, SpvOpFunctionEnd, a, 0);
}

static int case_aliases_composite_dynamic(void)
{
	FBuf b;
	memset(&b, 0, sizeof(b));
	build_composite_dyn(&b);

	TVM vm;
	TASK_CHECK(tvm_open(&vm, &b, 0));
	/* Params.a = (10,20,30,40), Params.b = (1,2,3,4) */
	vm.st->results[CD_UB].members[0].members[0].value.f = 10.0f;
	vm.st->results[CD_UB].members[0].members[1].value.f = 20.0f;
	vm.st->results[CD_UB].members[0].members[2].value.f = 30.0f;
	vm.st->results[CD_UB].members[0].members[3].value.f = 40.0f;
	vm.st->results[CD_UB].members[1].members[0].value.f = 1.0f;
	vm.st->results[CD_UB].members[1].members[1].value.f = 2.0f;
	vm.st->results[CD_UB].members[1].members[2].value.f = 3.0f;
	vm.st->results[CD_UB].members[1].members[3].value.f = 4.0f;

	spvm_forward_t fw = NULL;
	TASK_CHECK(spvm_forward_create(vm.st, 1, &fw) == SPVM_FWD_OK);
	spvm_state_prepare(vm.st, CD_MAIN);
	spvm_word p_ax[2] = { 0, 0 }; /* Params.a.x */
	TASK_CHECK(spvm_forward_seed(fw, CD_UB, p_ax, 2, 0, 1.0f) == SPVM_FWD_OK);
	spvm_state_call_function(vm.st);

	spvm_word p0[1] = { 0 };
	/* primal expectations */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[0].value.f, 10.0f, 1e-6f)); /* sh0=a0 */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[1].value.f, 10.0f, 1e-6f)); /* cid3=ex0=a0 */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[2].value.f, 10.0f, 1e-6f)); /* dynamic extract cid[3] */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[3].value.f, 10.0f, 1e-6f)); /* vid1=ex0 */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[4].value.f, 1.0f, 1e-6f));  /* vid0=b0 */
	TASK_CHECK(nearf(vm.st->results[CD_OUT].members[5].value.f, 1.0f, 1e-6f));  /* sh1=b0 */

	/* only the a.x seed has tangent 1; every result touching it keeps 1,
	 * results sourced from the unseeded b vector stay 0 */
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 0 }, 1, 0, 1.0f, 1e-5f);
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 1 }, 1, 0, 1.0f, 1e-5f);
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 2 }, 1, 0, 1.0f, 1e-5f);
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 3 }, 1, 0, 1.0f, 1e-5f);
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 4 }, 1, 0, 0.0f, 1e-7f);
	CHECK_READ(fw, CD_OUT, (spvm_word[]){ 5 }, 1, 0, 0.0f, 1e-7f);

	spvm_forward_destroy(fw);
	tvm_close(&vm);
	return 0;
}

/* ------------------------------------------------------------- case table -- */

const struct task_case task_cases[] = {
	{ "arithmetic", "all_core_float_ops",      case_arithmetic_all_core_ops },
	{ "arithmetic", "normalize_dot_two_dirs",   case_arithmetic_normalize_dot },
	{ "arithmetic", "entrypoints_step_and_call", case_arithmetic_entrypoints_match },
	{ "arithmetic", "glsl_cos_sqrt_length_abs", case_arithmetic_glsl_math },
	{ "arithmetic", "example_shader_sin_color", case_arithmetic_example_sin },
	{ "arithmetic", "unsupported_error_and_api", case_arithmetic_unsupported_and_api },

	{ "aliases", "pointer_sharing_vs_copy",     case_aliases_pointer_sharing },
	{ "aliases", "helper_aggregate_overwrite",  case_aliases_helper_aggregate },
	{ "aliases", "copymemory_copyobject",       case_aliases_copymemory },
	{ "aliases", "insert_shuffle_dynamic_vec",  case_aliases_composite_dynamic },

	{ "control", "phi_finite_loop_array",       case_control_phi_loop },
	{ "control", "reprepare_clear_rounds",     case_control_reprepare_rounds },
	{ "control", "two_states_interleave",       case_control_two_states_interleave }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

