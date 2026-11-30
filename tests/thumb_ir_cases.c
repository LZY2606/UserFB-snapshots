/* Capstone Disassembly Engine */
/* Task cases for the symbolic Thumb expression-graph lifter. */
/* This file deliberately defines no main(): task_support/driver.c runs it. */

#include <capstone/thumb_ir.h>
#include "../task_support/check.h"

#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------------- */
/* Small hand-checked evaluation harness                                 */
/* --------------------------------------------------------------------- */

struct mem_ctx {
	uint8_t backing[256];
	uint32_t seen[128];
	unsigned calls;
	int fail_all;
};

static int helper_failed;

static int test_read8(void *user_data, uint32_t address, uint8_t *value)
{
	struct mem_ctx *m = (struct mem_ctx *)user_data;
	if (m->calls < sizeof(m->seen) / sizeof(m->seen[0]))
		m->seen[m->calls] = address;
	++m->calls;
	if (m->fail_all || address >= sizeof(m->backing))
		return -1;
	*value = m->backing[address];
	return 0;
}

static void zero_input(cs_thumb_ir_input *in, struct mem_ctx *m)
{
	memset(in, 0, sizeof(*in));
	memset(m, 0, sizeof(*m));
	in->read8 = test_read8;
	in->read8_user = m;
}

static cs_thumb_ir *must_lift(const uint8_t *code, size_t size, uint32_t addr)
{
	cs_thumb_ir *g = NULL;
	cs_thumb_ir_lift_error e;
	tir_status_t st = cs_thumb_ir_lift(code, size, addr, &g, &e);
	if (st != TIR_OK || g == NULL) {
		task_check(0, "cs_thumb_ir_lift", __FILE__, __LINE__);
		helper_failed = 1;
	}
	return g;
}

static uint32_t must_eval_reg(cs_thumb_ir *g, unsigned r, const cs_thumb_ir_input *in)
{
	uint32_t v = 0xdeadbeefu;
	if (cs_thumb_ir_eval_reg(g, (uint8_t)r, in, &v) != TIR_OK) {
		task_check(0, "cs_thumb_ir_eval_reg", __FILE__, __LINE__);
		helper_failed = 1;
	}
	return v;
}

static int must_eval_flag(cs_thumb_ir *g, unsigned f, const cs_thumb_ir_input *in)
{
	int v = -1;
	if (cs_thumb_ir_eval_flag(g, (uint8_t)f, in, &v) != TIR_OK) {
		task_check(0, "cs_thumb_ir_eval_flag", __FILE__, __LINE__);
		helper_failed = 1;
	}
	return v;
}

static uint8_t must_eval_byte(cs_thumb_ir *g, uint32_t addr, const cs_thumb_ir_input *in)
{
	uint8_t v = 0xee;
	if (cs_thumb_ir_eval_byte(g, addr, in, &v) != TIR_OK) {
		task_check(0, "cs_thumb_ir_eval_byte", __FILE__, __LINE__);
		helper_failed = 1;
	}
	return v;
}

/* Independent hand-written condition reference (not taken from the lifter). */
static int hand_condition(arm_cc cc, int n, int z, int c, int v)
{
	switch (cc) {
	case ARM_CC_EQ: return z;
	case ARM_CC_NE: return !z;
	case ARM_CC_HS: return c;
	case ARM_CC_LO: return !c;
	case ARM_CC_MI: return n;
	case ARM_CC_PL: return !n;
	case ARM_CC_VS: return v;
	case ARM_CC_VC: return !v;
	case ARM_CC_HI: return c && !z;
	case ARM_CC_LS: return !c || z;
	case ARM_CC_GE: return n == v;
	case ARM_CC_LT: return n != v;
	case ARM_CC_GT: return !z && n == v;
	case ARM_CC_LE: return z || n != v;
	default: return -1;
	}
}

/* ===================================================================== */
/* flags group                                                           */
/* ===================================================================== */

/* adds r0, r0, r1 (0x1840): hand-checked carry and overflow cases. */
static int flags_add_carry_overflow(void)
{
	static const uint8_t code[] = { 0x40, 0x18 };
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x1000);
	zero_input(&in, &m);
	/* -2 + 5 = 3: wraps in range, carry set, no signed overflow. */
	in.regs[0] = 0xfffffffeu;
	in.regs[1] = 5;
	TASK_CHECK(must_eval_reg(g, 0, &in) == 3u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 0);

	/* INT32_MAX + 1: no unsigned carry, signed overflow, result negative. */
	in.regs[0] = 0x7fffffffu;
	in.regs[1] = 1;
	TASK_CHECK(must_eval_reg(g, 0, &in) == 0x80000000u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 1);

	/* INT32_MIN + (-1): both unsigned carry and signed overflow. */
	in.regs[0] = 0x80000000u;
	in.regs[1] = 0xffffffffu;
	TASK_CHECK(must_eval_reg(g, 0, &in) == 0x7fffffffu);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 0);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* subs r3, #5 (0x3b05): borrow is C=0, signed overflow on the sign flip. */
static int flags_sub_borrow_overflow(void)
{
	static const uint8_t code[] = { 0x05, 0x3b };
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x2000);
	zero_input(&in, &m);
	in.regs[3] = 5; /* 5 - 5 = 0: no borrow, Z set. */
	TASK_CHECK(must_eval_reg(g, 3, &in) == 0u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 0);

	in.regs[3] = 3; /* 3 - 5 = -2: borrow, negative, no signed overflow. */
	TASK_CHECK(must_eval_reg(g, 3, &in) == 0xfffffffeu);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 0);

	in.regs[3] = 0x80000000u; /* INT32_MIN - 5: borrow-free, signed overflow. */
	TASK_CHECK(must_eval_reg(g, 3, &in) == 0x7ffffffbu);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 0);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* movs only touches N/Z; a later movw preserves every flag. */
static int flags_movs_and_movw_preserve(void)
{
	static const uint8_t code[] = {
		0x00, 0x20, /* movs r0, #0 */
		0x41, 0xf2, 0x34, 0x20 /* movw r0, #0x1234 */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;
	cs_thumb_ir_insn rec;
	uint32_t n, z, c, v;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x3000);
	zero_input(&in, &m);
	in.flags[TIR_FLAG_C] = 1;
	in.flags[TIR_FLAG_V] = 1;
	in.flags[TIR_FLAG_Z] = 0;
	in.flags[TIR_FLAG_N] = 1;

	TASK_CHECK(cs_thumb_ir_insn_count(g) == 2);
	TASK_CHECK(cs_thumb_ir_get_insn(g, 0, &rec) == TIR_OK);
	/* After MOVS #0: N=0, Z=1, while entry C and V survive. */
	n = z = c = v = 0;
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, rec.flag_root[TIR_FLAG_N], &in, &n) == TIR_OK);
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, rec.flag_root[TIR_FLAG_Z], &in, &z) == TIR_OK);
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, rec.flag_root[TIR_FLAG_C], &in, &c) == TIR_OK);
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, rec.flag_root[TIR_FLAG_V], &in, &v) == TIR_OK);
	TASK_CHECK(n == 0 && z == 1 && c == 1 && v == 1);

	/* MOVW has no S: all four flags are exactly what MOVS left. */
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 0);
	TASK_CHECK(must_eval_reg(g, 0, &in) == 0x1234u);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/*
 * Narrow MOV r0, r1 (0001100, reported as "adds r0, r1, #0") must behave as
 * MOVS: copy the register and update only N/Z, preserving entry C and V.
 * Inside an IT block it is predicated and updates no flags at all.
 */
static int flags_mov_alias_preserves_cv(void)
{
	static const uint8_t plain[] = { 0x08, 0x1c }; /* movs r0, r1 */
	static const uint8_t in_it[] = {
		0x08, 0xbf, /* it eq */
		0x08, 0x1c  /* moveq r0, r1: no implicit flag update in IT */
	};
	cs_thumb_ir *g, *gi;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(plain, sizeof(plain), 0x3800);
	zero_input(&in, &m);
	in.regs[1] = 0x80000000u; /* negative: N set, Z clear */
	in.flags[TIR_FLAG_C] = 1;
	in.flags[TIR_FLAG_V] = 1;
	TASK_CHECK(must_eval_reg(g, 0, &in) == 0x80000000u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_N, &in) == 1);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 0);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_C, &in) == 1); /* preserved */
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_V, &in) == 1); /* preserved */
	cs_thumb_ir_free(g);

	gi = must_lift(in_it, sizeof(in_it), 0x3900);
	zero_input(&in, &m);
	in.regs[0] = 0x12345678u;
	in.regs[1] = 0x7fffffffu;
	in.flags[TIR_FLAG_Z] = 1; /* block taken */
	in.flags[TIR_FLAG_N] = 1;
	TASK_CHECK(must_eval_reg(gi, 0, &in) == 0x7fffffffu);
	/* No flag writes inside the IT block: entry N stays set. */
	TASK_CHECK(must_eval_flag(gi, TIR_FLAG_N, &in) == 1);
	TASK_CHECK(must_eval_flag(gi, TIR_FLAG_Z, &in) == 1);

	zero_input(&in, &m);
	in.regs[0] = 0x12345678u;
	in.regs[1] = 0x7fffffffu;
	in.flags[TIR_FLAG_Z] = 0; /* block skipped: r0 frozen, flags frozen */
	TASK_CHECK(must_eval_reg(gi, 0, &in) == 0x12345678u);
	TASK_CHECK(must_eval_flag(gi, TIR_FLAG_Z, &in) == 0);
	cs_thumb_ir_free(gi);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* MOVT replaces the high halfword and keeps the low 16 bits intact. */
static int flags_movt_keeps_low_half(void)
{
	static const uint8_t pair[] = {
		0x41, 0xf2, 0x34, 0x20, /* movw r0, #0x1234 */
		0xc5, 0xf2, 0x78, 0x60  /* movt r0, #0x5678 */
	};
	static const uint8_t just_movt[] = { 0xc5, 0xf2, 0x78, 0x60 };
	cs_thumb_ir *g, *g2;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(pair, sizeof(pair), 0x4000);
	g2 = must_lift(just_movt, sizeof(just_movt), 0x4100);
	zero_input(&in, &m);
	TASK_CHECK(must_eval_reg(g, 0, &in) == 0x56781234u);

	zero_input(&in, &m);
	in.regs[0] = 0xaabbccddu;
	TASK_CHECK(must_eval_reg(g2, 0, &in) == 0x5678ccddu);
	/* Flags are untouched by MOVT. */
	in.flags[TIR_FLAG_N] = 1;
	in.flags[TIR_FLAG_Z] = 1;
	TASK_CHECK(must_eval_flag(g2, TIR_FLAG_N, &in) == 1);
	TASK_CHECK(must_eval_flag(g2, TIR_FLAG_Z, &in) == 1);

	cs_thumb_ir_free(g);
	cs_thumb_ir_free(g2);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* ===================================================================== */
/* predication group                                                     */
/* ===================================================================== */

/*
 * itttt eq
 * moveq r1, #7    ; no flag update
 * cmpeq r0, #2    ; updates flags even inside the IT block
 * moveq r2, #3    ; predicate must read the post-CMP flag version
 * moveq r3, #4
 */
static int pred_it_cmp_reconditions_tail(void)
{
	static const uint8_t code[] = {
		0x01, 0xbf, /* itttt eq */
		0x07, 0x21, /* moveq r1, #7 */
		0x02, 0x28, /* cmpeq r0, #2 */
		0x03, 0x22, /* moveq r2, #3 */
		0x04, 0x23  /* moveq r3, #4 */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;
	cs_thumb_ir_insn first, third;
	uint32_t cond_a = 0, cond_c = 0;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x5000);
	TASK_CHECK(cs_thumb_ir_insn_count(g) == 5);
	TASK_CHECK(cs_thumb_ir_get_insn(g, 1, &first) == TIR_OK);
	TASK_CHECK(cs_thumb_ir_get_insn(g, 3, &third) == TIR_OK);
	TASK_CHECK(first.cond_node != third.cond_node);

	/* Input A: entry EQ true, but CMP clears Z, so the tail stays put. */
	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 1;
	in.regs[0] = 5;
	in.regs[1] = in.regs[2] = in.regs[3] = 0x11111111u;
	TASK_CHECK(must_eval_reg(g, 1, &in) == 7u);
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x11111111u);
	TASK_CHECK(must_eval_reg(g, 3, &in) == 0x11111111u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 0);
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, third.cond_node, &in, &cond_a) == TIR_OK);
	TASK_CHECK(cond_a == 0);

	/* Input B: entry EQ false: nothing runs, flags stay frozen. */
	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 0;
	in.regs[0] = 2;
	in.regs[1] = in.regs[2] = in.regs[3] = 0x11111111u;
	TASK_CHECK(must_eval_reg(g, 1, &in) == 0x11111111u);
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x11111111u);
	TASK_CHECK(must_eval_flag(g, TIR_FLAG_Z, &in) == 0);

	/* Input C: CMP leaves Z set, so the tail predicates evaluate true. */
	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 1;
	in.regs[0] = 2;
	in.regs[1] = in.regs[2] = in.regs[3] = 0x11111111u;
	TASK_CHECK(cs_thumb_ir_eval_scalar(g, third.cond_node, &in, &cond_c) == TIR_OK);
	TASK_CHECK(cond_c == 1);
	TASK_CHECK(must_eval_reg(g, 2, &in) == 3u);
	TASK_CHECK(must_eval_reg(g, 3, &in) == 4u);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* Every supported condition code EQ..LE against a hand-written reference. */
static int pred_all_condition_codes(void)
{
	arm_cc cc;

	helper_failed = 0;
	for (cc = ARM_CC_EQ; cc <= ARM_CC_LE; ++cc) {
		uint8_t code[4];
		cs_thumb_ir *g;
		struct mem_ctx m;
		cs_thumb_ir_input in;
		cs_thumb_ir_insn rec;
		uint32_t got = 0;
		int n, z, c, v;

		code[0] = (uint8_t)(0x08 | (((unsigned)cc - 1u) << 4)); /* it <cc> */
		code[1] = 0xbf;
		code[2] = 0x00;
		code[3] = 0xbf; /* nop closes the one-member block */
		g = must_lift(code, sizeof(code), 0x6000);
		TASK_CHECK(cs_thumb_ir_insn_count(g) == 2);
		TASK_CHECK(cs_thumb_ir_get_insn(g, 1, &rec) == TIR_OK);

		for (n = 0; n <= 1; ++n)
		for (z = 0; z <= 1; ++z)
		for (c = 0; c <= 1; ++c)
		for (v = 0; v <= 1; ++v) {
			zero_input(&in, &m);
			in.flags[TIR_FLAG_N] = n;
			in.flags[TIR_FLAG_Z] = z;
			in.flags[TIR_FLAG_C] = c;
			in.flags[TIR_FLAG_V] = v;
			TASK_CHECK(cs_thumb_ir_eval_scalar(g, rec.cond_node, &in, &got) == TIR_OK);
			TASK_CHECK((int)got == hand_condition(cc, n, z, c, v));
		}
		cs_thumb_ir_free(g);
	}
	TASK_CHECK(!helper_failed);
	return 0;
}

/* Rejected fragments never publish a graph and report the faulting address. */
static int pred_reject_fragments(void)
{
	cs_thumb_ir *g = NULL;
	cs_thumb_ir_lift_error e;
	static const uint8_t nested[] = { 0x04, 0xbf, 0x08, 0xbf };
	static const uint8_t unclosed[] = { 0x08, 0xbf };
	static const uint8_t trunc16[] = { 0x01 };
	static const uint8_t trunc32[] = { 0x41, 0xf2, 0x34 };
	static const uint8_t bad[] = { 0x00, 0xe8, 0x00, 0x00 };
	static const uint8_t branch[] = { 0x70, 0x47 }; /* bx lr */
	static const uint8_t reg_offset[] = { 0x00, 0x58 }; /* ldr r0,[r0,r0] */
	static const uint8_t writeback[] = { 0x40, 0xf8, 0x04, 0x2d }; /* str.w r2,[r0,#4]! */
	static const uint8_t sp_use[] = { 0x6d, 0xab }; /* add r3, sp, ... */
	static const uint8_t wrap_narrow[] = { 0x00, 0xbf, 0x00, 0xbf };
	static const uint8_t wrap_wide[] = { 0x41, 0xf2, 0x34, 0x20 };

	helper_failed = 0;
	TASK_CHECK(cs_thumb_ir_lift(nested, sizeof(nested), 0x7000, &g, &e) == TIR_ERR_IT_NESTED);
	TASK_CHECK(g == NULL && e.address == 0x7002u);

	TASK_CHECK(cs_thumb_ir_lift(unclosed, sizeof(unclosed), 0x7100, &g, &e) == TIR_ERR_IT_UNCLOSED);
	TASK_CHECK(g == NULL && e.address == 0x7102u);

	TASK_CHECK(cs_thumb_ir_lift(trunc16, sizeof(trunc16), 0x7200, &g, &e) == TIR_ERR_TRUNCATED);
	TASK_CHECK(g == NULL && e.address == 0x7200u);

	TASK_CHECK(cs_thumb_ir_lift(trunc32, sizeof(trunc32), 0x7300, &g, &e) == TIR_ERR_TRUNCATED);
	TASK_CHECK(g == NULL && e.address == 0x7300u);

	TASK_CHECK(cs_thumb_ir_lift(bad, sizeof(bad), 0x7400, &g, &e) == TIR_ERR_BAD_ENCODING);
	TASK_CHECK(g == NULL && e.address == 0x7400u);

	TASK_CHECK(cs_thumb_ir_lift(branch, sizeof(branch), 0x7500, &g, &e) == TIR_ERR_UNSUPPORTED);
	TASK_CHECK(g == NULL && e.address == 0x7500u);

	TASK_CHECK(cs_thumb_ir_lift(reg_offset, sizeof(reg_offset), 0x7600, &g, &e) == TIR_ERR_UNSUPPORTED);
	TASK_CHECK(g == NULL && e.address == 0x7600u);

	TASK_CHECK(cs_thumb_ir_lift(writeback, sizeof(writeback), 0x7680, &g, &e) == TIR_ERR_UNSUPPORTED);
	TASK_CHECK(g == NULL && e.address == 0x7680u);

	TASK_CHECK(cs_thumb_ir_lift(sp_use, sizeof(sp_use), 0x7700, &g, &e) == TIR_ERR_UNSUPPORTED);
	TASK_CHECK(g == NULL && e.address == 0x7700u);

	/* Second narrow fetch starts at 2^32, which wraps to address 0. */
	TASK_CHECK(cs_thumb_ir_lift(wrap_narrow, sizeof(wrap_narrow), 0xfffffffeu, &g, &e)
			== TIR_ERR_ADDR_WRAP);
	TASK_CHECK(g == NULL && e.address == 0u);

	/* The 4-byte instruction itself spans past 2^32; fault at its start. */
	TASK_CHECK(cs_thumb_ir_lift(wrap_wide, sizeof(wrap_wide), 0xfffffffeu, &g, &e)
			== TIR_ERR_ADDR_WRAP);
	TASK_CHECK(g == NULL && e.address == 0xfffffffeu);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* A predicated-off load must neither read memory nor fault; retries are clean. */
static int pred_false_load_is_lazy(void)
{
	static const uint8_t code[] = {
		0x08, 0xbf, /* it eq */
		0x11, 0x68  /* ldreq r1, [r2] */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;
	uint32_t v = 0;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x8000);

	zero_input(&in, &m);
	m.fail_all = 1;
	in.flags[TIR_FLAG_Z] = 0; /* predicate false */
	in.regs[1] = 0x99999999u;
	in.regs[2] = 0x30;
	TASK_CHECK(cs_thumb_ir_eval_reg(g, 1, &in, &v) == TIR_OK);
	TASK_CHECK(v == 0x99999999u);
	TASK_CHECK(m.calls == 0);

	/* Same graph, predicate true: the failing callback must surface. */
	zero_input(&in, &m);
	m.fail_all = 1;
	in.flags[TIR_FLAG_Z] = 1;
	in.regs[2] = 0x30;
	TASK_CHECK(cs_thumb_ir_eval_reg(g, 1, &in, &v) == TIR_ERR_READ_FAILED);

	/* A failed evaluation leaves no cache: false predicate works again. */
	zero_input(&in, &m);
	m.fail_all = 1;
	in.flags[TIR_FLAG_Z] = 0;
	in.regs[1] = 0x99999999u;
	TASK_CHECK(cs_thumb_ir_eval_reg(g, 1, &in, &v) == TIR_OK);
	TASK_CHECK(v == 0x99999999u && m.calls == 0);

	/* Predicate true with a live backing store returns the assembled word. */
	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 1;
	in.regs[2] = 0x30;
	m.backing[0x30] = 0x78;
	m.backing[0x31] = 0x56;
	m.backing[0x32] = 0x34;
	m.backing[0x33] = 0x12;
	TASK_CHECK(cs_thumb_ir_eval_reg(g, 1, &in, &v) == TIR_OK);
	TASK_CHECK(v == 0x12345678u);
	TASK_CHECK(m.calls == 4);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* ===================================================================== */
/* memory group                                                          */
/* ===================================================================== */

/*
 * str r1, [r0]
 * ldr r2, [r3]
 * Whether the load sees the store depends on the symbolic base registers.
 */
static int mem_symbolic_alias_forwarding(void)
{
	static const uint8_t code[] = {
		0x01, 0x60, /* str r1, [r0] */
		0x1a, 0x68  /* ldr r2, [r3] */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0x9000);

	/* Aliasing bases: the stored word is forwarded without any callback. */
	zero_input(&in, &m);
	in.regs[0] = 0x40;
	in.regs[3] = 0x40;
	in.regs[1] = 0x04030201u;
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x04030201u);
	TASK_CHECK(m.calls == 0);
	TASK_CHECK(must_eval_byte(g, 0x40, &in) == 0x01);
	TASK_CHECK(must_eval_byte(g, 0x41, &in) == 0x02);
	TASK_CHECK(must_eval_byte(g, 0x42, &in) == 0x03);
	TASK_CHECK(must_eval_byte(g, 0x43, &in) == 0x04);

	/* Distinct bases: entry memory is read through the callback. */
	zero_input(&in, &m);
	in.regs[0] = 0x40;
	in.regs[3] = 0x80;
	in.regs[1] = 0x04030201u;
	m.backing[0x80] = 0x11;
	m.backing[0x81] = 0x22;
	m.backing[0x82] = 0x33;
	m.backing[0x83] = 0x44;
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x44332211u);
	TASK_CHECK(m.calls == 4);
	TASK_CHECK(m.seen[0] == 0x80 && m.seen[3] == 0x83);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* Unaligned word store partially overlaps a later unaligned load. */
static int mem_unaligned_partial_overlap(void)
{
	static const uint8_t code[] = {
		0x01, 0x60, /* str r1, [r0] */
		0x1a, 0x68  /* ldr r2, [r3] */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0xa000);
	zero_input(&in, &m);
	in.regs[0] = 0x11; /* store covers 0x11..0x14, deliberately misaligned */
	in.regs[3] = 0x13; /* load covers 0x13..0x16 */
	in.regs[1] = 0x04030201u;
	m.backing[0x15] = 0x05;
	m.backing[0x16] = 0x06;

	/* 0x13/0x14 come from the store, 0x15/0x16 from entry memory. */
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x06050403u);
	TASK_CHECK(m.calls == 2);
	TASK_CHECK(m.seen[0] == 0x15 && m.seen[1] == 0x16);

	/* The four stored bytes never fall back to the entry callback. */
	TASK_CHECK(must_eval_byte(g, 0x11, &in) == 0x01);
	TASK_CHECK(must_eval_byte(g, 0x12, &in) == 0x02);
	TASK_CHECK(must_eval_byte(g, 0x13, &in) == 0x03);
	TASK_CHECK(must_eval_byte(g, 0x14, &in) == 0x04);
	TASK_CHECK(m.calls == 2);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* A predicated store selects between the updated memory and the old one. */
static int mem_predicated_store_keeps_old(void)
{
	static const uint8_t code[] = {
		0x08, 0xbf, /* it eq */
		0x01, 0x60  /* streq r1, [r0] */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0xb000);

	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 0; /* store skipped */
	in.regs[0] = 0x20;
	in.regs[1] = 0xaabbccddu;
	m.backing[0x20] = 0x77;
	TASK_CHECK(must_eval_byte(g, 0x20, &in) == 0x77);
	TASK_CHECK(m.calls == 1);

	/* Predicate true: the store chain wins, no callback for covered bytes. */
	zero_input(&in, &m);
	in.flags[TIR_FLAG_Z] = 1;
	in.regs[0] = 0x20;
	in.regs[1] = 0xaabbccddu;
	m.backing[0x20] = 0x77;
	TASK_CHECK(must_eval_byte(g, 0x20, &in) == 0xdd);
	TASK_CHECK(must_eval_byte(g, 0x21, &in) == 0xcc);
	TASK_CHECK(must_eval_byte(g, 0x22, &in) == 0xbb);
	TASK_CHECK(must_eval_byte(g, 0x23, &in) == 0xaa);
	TASK_CHECK(m.calls == 0);

	cs_thumb_ir_free(g);
	TASK_CHECK(!helper_failed);
	return 0;
}

/* Structural invariants: topology, leaf identities, node types, empty fragment. */
static int mem_graph_topology_and_empty(void)
{
	static const uint8_t code[] = {
		0x01, 0x60, /* str r1, [r0] */
		0x1a, 0x68  /* ldr r2, [r3] */
	};
	cs_thumb_ir *g;
	struct mem_ctx m;
	cs_thumb_ir_input in;
	uint32_t count, i;
	int saw_load = 0, saw_store = 0, saw_mem_leaf = 0, saw_i1 = 0;
	cs_thumb_ir_node nd;

	helper_failed = 0;
	g = must_lift(code, sizeof(code), 0xc000);
	count = cs_thumb_ir_node_count(g);
	TASK_CHECK(count > 18);
	for (i = 0; i < count; ++i) {
		unsigned k;
		TASK_CHECK(cs_thumb_ir_get_node(g, i, &nd) == TIR_OK);
		TASK_CHECK(nd.id == i);
		for (k = 0; k < nd.child_count; ++k)
			TASK_CHECK(nd.child[k] < i); /* children precede users */
		if (nd.op == TIR_OP_LOAD8) {
			saw_load = 1;
			TASK_CHECK(nd.type == TIR_TYPE_I32);
		}
		if (nd.op == TIR_OP_STORE8) {
			saw_store = 1;
			TASK_CHECK(nd.type == TIR_TYPE_MEM);
		}
		if (nd.op == TIR_OP_ENTRY_MEM) {
			saw_mem_leaf = 1;
			TASK_CHECK(nd.type == TIR_TYPE_MEM && nd.child_count == 0);
		}
		if (nd.type == TIR_TYPE_I1)
			saw_i1 = 1;
	}
	TASK_CHECK(saw_load && saw_store && saw_mem_leaf && saw_i1);

	/* Entry leaf identities are exposed. */
	for (i = 0; i < 13; ++i) {
		TASK_CHECK(cs_thumb_ir_get_node(g,
				cs_thumb_ir_entry_reg_node(g, (uint8_t)i), &nd) == TIR_OK);
		TASK_CHECK(nd.op == TIR_OP_ENTRY_REG && nd.entry_reg == (int)i);
	}
	TASK_CHECK(cs_thumb_ir_get_node(g,
			cs_thumb_ir_entry_flag_node(g, TIR_FLAG_V), &nd) == TIR_OK);
	TASK_CHECK(nd.op == TIR_OP_ENTRY_FLAG && nd.entry_flag == TIR_FLAG_V);

	/* Repeated evaluation of the same graph is deterministic and uncached. */
	zero_input(&in, &m);
	in.regs[0] = 0x50;
	in.regs[1] = 0x01020304u;
	in.regs[3] = 0x50;
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x01020304u);
	TASK_CHECK(must_eval_reg(g, 2, &in) == 0x01020304u);

	TASK_CHECK(cs_thumb_ir_get_node(g, count, &nd) == TIR_ERR_ARGUMENT);
	cs_thumb_ir_free(g);

	/* Empty fragment: roots are exactly the entry leaves, no instructions. */
	g = must_lift((const uint8_t *)"", 0, 0xd000);
	TASK_CHECK(cs_thumb_ir_insn_count(g) == 0);
	TASK_CHECK(cs_thumb_ir_reg_root(g, 0) == cs_thumb_ir_entry_reg_node(g, 0));
	TASK_CHECK(cs_thumb_ir_flag_root(g, TIR_FLAG_C) ==
			cs_thumb_ir_entry_flag_node(g, TIR_FLAG_C));
	TASK_CHECK(cs_thumb_ir_mem_root(g) == cs_thumb_ir_entry_mem_node(g));
	zero_input(&in, &m);
	in.regs[7] = 0xabcdefu;
	TASK_CHECK(must_eval_reg(g, 7, &in) == 0xabcdefu);
	cs_thumb_ir_free(g);

	TASK_CHECK(!helper_failed);
	return 0;
}

/* ===================================================================== */
/* Registration                                                          */
/* ===================================================================== */

const struct task_case task_cases[] = {
	{ "flags", "add_carry_overflow", flags_add_carry_overflow },
	{ "flags", "sub_borrow_overflow", flags_sub_borrow_overflow },
	{ "flags", "movs_movw_flag_preserve", flags_movs_and_movw_preserve },
	{ "flags", "mov_alias_preserves_cv", flags_mov_alias_preserves_cv },
	{ "flags", "movt_keeps_low_half", flags_movt_keeps_low_half },

	{ "predication", "cmp_reconditions_it_tail", pred_it_cmp_reconditions_tail },
	{ "predication", "all_condition_codes", pred_all_condition_codes },
	{ "predication", "reject_fragments", pred_reject_fragments },
	{ "predication", "false_load_lazy_and_retry", pred_false_load_is_lazy },

	{ "memory", "symbolic_alias_forwarding", mem_symbolic_alias_forwarding },
	{ "memory", "unaligned_partial_overlap", mem_unaligned_partial_overlap },
	{ "memory", "predicated_store_keeps_old", mem_predicated_store_keeps_old },
	{ "memory", "graph_topology_and_empty", mem_graph_topology_and_empty },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
