/* Capstone Disassembly Engine */
/* Symbolic expression-graph lifting for a small, fixed subset of Thumb. */

#include <capstone/thumb_ir.h>

#include <stdlib.h>
#include <string.h>

#define TIR_BAD_NODE UINT32_MAX
#define TIR_NREGS 13
#define TIR_NFLAGS 4

typedef struct tir_node {
	tir_op_t op;
	tir_type_t type;
	uint8_t child_count;
	uint32_t child[4];
	uint32_t constant;
	int entry_reg;
	int entry_flag;
} tir_node;

typedef struct tir_insn_rec {
	uint32_t address;
	uint16_t size;
	uint32_t cond;
	uint32_t reg[TIR_NREGS];
	uint32_t flag[TIR_NFLAGS];
	uint32_t mem;
} tir_insn_rec;

struct cs_thumb_ir {
	tir_node *nodes;
	size_t node_count;
	size_t node_cap;
	tir_insn_rec *insns;
	size_t insn_count;
	size_t insn_cap;
	uint32_t entry_reg[TIR_NREGS];
	uint32_t entry_flag[TIR_NFLAGS];
	uint32_t entry_mem;
	uint32_t root_reg[TIR_NREGS];
	uint32_t root_flag[TIR_NFLAGS];
	uint32_t root_mem;
};

/* ===================================================================== */
/* Graph builder                                                         */
/* ===================================================================== */

typedef struct {
	cs_thumb_ir *g;
	tir_status_t err;
	uint32_t err_addr;
} builder;

static uint32_t add_node(builder *b, tir_op_t op, tir_type_t type,
		const uint32_t *kids, unsigned child_count, uint32_t constant,
		int entry_reg, int entry_flag)
{
	cs_thumb_ir *g;
	tir_node *grown;
	size_t new_cap;

	if (b->err != TIR_OK)
		return TIR_BAD_NODE;
	if (child_count > 4) {
		b->err = TIR_ERR_UNSUPPORTED;
		return TIR_BAD_NODE;
	}
	g = b->g;
	if (g->node_count == g->node_cap) {
		new_cap = g->node_cap ? g->node_cap * 2 : 64;
		if (new_cap < g->node_count + 1) {
			b->err = TIR_ERR_NOMEM;
			return TIR_BAD_NODE;
		}
		grown = (tir_node *)realloc(g->nodes, new_cap * sizeof(tir_node));
		if (!grown) {
			b->err = TIR_ERR_NOMEM;
			return TIR_BAD_NODE;
		}
		g->nodes = grown;
		g->node_cap = new_cap;
	}
	{
		tir_node *nd = &g->nodes[g->node_count];
		unsigned i;
		nd->op = op;
		nd->type = type;
		nd->child_count = (uint8_t)child_count;
		for (i = 0; i < child_count; ++i) {
			if (kids[i] == TIR_BAD_NODE) {
				if (b->err == TIR_OK)
					b->err = TIR_ERR_NOMEM;
				return TIR_BAD_NODE;
			}
			nd->child[i] = kids[i];
		}
		nd->constant = constant;
		nd->entry_reg = entry_reg;
		nd->entry_flag = entry_flag;
		return (uint32_t)g->node_count++;
	}
}

static uint32_t mk_leaf(builder *b, tir_op_t op, tir_type_t type, int reg, int flag)
{
	return add_node(b, op, type, NULL, 0, 0, reg, flag);
}

static uint32_t mk_const32(builder *b, uint32_t v)
{
	return add_node(b, TIR_OP_CONST, TIR_TYPE_I32, NULL, 0, v, -1, -1);
}

static uint32_t mk_const1(builder *b, int v)
{
	return add_node(b, TIR_OP_CONST, TIR_TYPE_I1, NULL, 0, v ? 1u : 0u, -1, -1);
}

static uint32_t mk_unop(builder *b, tir_op_t op, tir_type_t ty, uint32_t a)
{
	uint32_t kids[1] = { a };
	return add_node(b, op, ty, kids, 1, 0, -1, -1);
}

static uint32_t mk_binop(builder *b, tir_op_t op, tir_type_t ty, uint32_t a, uint32_t c)
{
	uint32_t kids[2] = { a, c };
	return add_node(b, op, ty, kids, 2, 0, -1, -1);
}

static uint32_t mk_add(builder *b, uint32_t a, uint32_t c)
{
	return mk_binop(b, TIR_OP_ADD, TIR_TYPE_I32, a, c);
}

static uint32_t mk_sub(builder *b, uint32_t a, uint32_t c)
{
	return mk_binop(b, TIR_OP_SUB, TIR_TYPE_I32, a, c);
}

static uint32_t mk_shift(builder *b, tir_op_t op, uint32_t a, unsigned amount)
{
	if (amount == 0)
		return a;
	return add_node(b, op, TIR_TYPE_I32, &a, 1, (uint32_t)amount, -1, -1);
}

static uint32_t mk_not1(builder *b, uint32_t a)
{
	return mk_unop(b, TIR_OP_NOT1, TIR_TYPE_I1, a);
}

static uint32_t mk_binop1(builder *b, tir_op_t op, uint32_t a, uint32_t c)
{
	return mk_binop(b, op, TIR_TYPE_I1, a, c);
}

static uint32_t mk_is_zero(builder *b, uint32_t a)
{
	return mk_unop(b, TIR_OP_IS_ZERO, TIR_TYPE_I1, a);
}

static uint32_t mk_sign_bit(builder *b, uint32_t a)
{
	return mk_unop(b, TIR_OP_SIGN_BIT, TIR_TYPE_I1, a);
}

static uint32_t mk_select(builder *b, uint32_t cond, uint32_t taken, uint32_t not_taken)
{
	cs_thumb_ir *g = b->g;
	uint32_t kids[3];

	if (b->err != TIR_OK)
		return TIR_BAD_NODE;
	if (cond < g->node_count && g->nodes[cond].op == TIR_OP_CONST) {
		if (g->nodes[cond].constant & 1u)
			return taken;
		return not_taken;
	}
	if (taken == not_taken)
		return taken;
	kids[0] = cond;
	kids[1] = taken;
	kids[2] = not_taken;
	return add_node(b, TIR_OP_SELECT, g->nodes[taken].type, kids, 3, 0, -1, -1);
}

/* Condition node from the flags current just before the instruction. */
static uint32_t build_condition(builder *b, arm_cc cc, const uint32_t fl[TIR_NFLAGS])
{
	uint32_t nz = mk_not1(b, fl[TIR_FLAG_Z]);
	uint32_t nc = mk_not1(b, fl[TIR_FLAG_C]);
	uint32_t nn = mk_not1(b, fl[TIR_FLAG_N]);
	uint32_t nv = mk_not1(b, fl[TIR_FLAG_V]);
	uint32_t neq;

	switch (cc) {
	case ARM_CC_EQ:
		return fl[TIR_FLAG_Z];
	case ARM_CC_NE:
		return nz;
	case ARM_CC_HS:
		return fl[TIR_FLAG_C];
	case ARM_CC_LO:
		return nc;
	case ARM_CC_MI:
		return fl[TIR_FLAG_N];
	case ARM_CC_PL:
		return nn;
	case ARM_CC_VS:
		return fl[TIR_FLAG_V];
	case ARM_CC_VC:
		return nv;
	case ARM_CC_HI:
		return mk_binop1(b, TIR_OP_AND1, fl[TIR_FLAG_C], nz);
	case ARM_CC_LS:
		return mk_binop1(b, TIR_OP_OR1, nc, fl[TIR_FLAG_Z]);
	case ARM_CC_GE:
		return mk_not1(b, mk_binop1(b, TIR_OP_XOR1, fl[TIR_FLAG_N], fl[TIR_FLAG_V]));
	case ARM_CC_LT:
		return mk_binop1(b, TIR_OP_XOR1, fl[TIR_FLAG_N], fl[TIR_FLAG_V]);
	case ARM_CC_GT:
		neq = mk_not1(b, mk_binop1(b, TIR_OP_XOR1, fl[TIR_FLAG_N], fl[TIR_FLAG_V]));
		return mk_binop1(b, TIR_OP_AND1, nz, neq);
	case ARM_CC_LE:
		return mk_binop1(b, TIR_OP_OR1, fl[TIR_FLAG_Z],
				mk_binop1(b, TIR_OP_XOR1, fl[TIR_FLAG_N], fl[TIR_FLAG_V]));
	case ARM_CC_AL:
		return mk_const1(b, 1);
	default:
		b->err = TIR_ERR_BAD_ENCODING;
		return TIR_BAD_NODE;
	}
}

/* ===================================================================== */
/* Arithmetic flag sets                                                  */
/* ===================================================================== */

static void flags_for_add(builder *b, uint32_t x, uint32_t y, uint32_t res,
		uint32_t out[TIR_NFLAGS])
{
	out[TIR_FLAG_N] = mk_sign_bit(b, res);
	out[TIR_FLAG_Z] = mk_is_zero(b, res);
	out[TIR_FLAG_C] = mk_binop(b, TIR_OP_CARRY_ADD, TIR_TYPE_I1, x, y);
	out[TIR_FLAG_V] = mk_binop(b, TIR_OP_OVERFLOW_ADD, TIR_TYPE_I1, x, y);
}

static void flags_for_sub(builder *b, uint32_t x, uint32_t y, uint32_t res,
		uint32_t out[TIR_NFLAGS])
{
	out[TIR_FLAG_N] = mk_sign_bit(b, res);
	out[TIR_FLAG_Z] = mk_is_zero(b, res);
	out[TIR_FLAG_C] = mk_binop(b, TIR_OP_NOBORROW_SUB, TIR_TYPE_I1, x, y);
	out[TIR_FLAG_V] = mk_binop(b, TIR_OP_OVERFLOW_SUB, TIR_TYPE_I1, x, y);
}

/* ===================================================================== */
/* Decoded-instruction validation helpers                                */
/* ===================================================================== */

static int reg_gp_index(arm_reg r)
{
	int id = (int)r;
	if (id >= ARM_REG_R0 && id <= ARM_REG_R12)
		return id - ARM_REG_R0;
	return -1;
}

static int reg_low_index(arm_reg r)
{
	int id = (int)r;
	if (id >= ARM_REG_R0 && id <= ARM_REG_R7)
		return id - ARM_REG_R0;
	return -1;
}

static void fail(builder *b, tir_status_t st, uint32_t addr)
{
	if (b->err == TIR_OK) {
		b->err = st;
		b->err_addr = addr;
	}
}

/* Count the IT block members from the raw IT halfword (mask in low nibble). */
static int it_member_count(uint8_t first_byte)
{
	unsigned mask = first_byte & 0xfu;
	unsigned tz = 0;
	if (mask == 0)
		return -1;
	while ((mask & 1u) == 0) {
		++tz;
		mask >>= 1;
	}
	return 4 - (int)tz;
}

static int is_wide_halfword(uint8_t hi)
{
	return (hi & 0xf8u) == 0xe8u || (hi & 0xf8u) == 0xf0u || (hi & 0xf8u) == 0xf8u;
}

/* ===================================================================== */
/* Per-instruction lifting                                               */
/* ===================================================================== */

static uint32_t reg_value(builder *b, const uint32_t *roots, arm_reg r)
{
	int idx = reg_gp_index(r);
	if (idx < 0) {
		b->err = TIR_ERR_UNSUPPORTED;
		return TIR_BAD_NODE;
	}
	return roots[idx];
}

static void apply_predicated_write(builder *b, uint32_t cond,
		uint32_t *roots, int idx, uint32_t new_value)
{
	roots[idx] = mk_select(b, cond, new_value, roots[idx]);
}

/* Shared MOV write: predicated register update plus the MOVS N/Z rule.
 * MOVS only touches N and Z; C and V are always preserved. */
static void apply_mov(builder *b, uint32_t cond, int rd, uint32_t value,
		int update_flags, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	apply_predicated_write(b, cond, roots, rd, value);
	if (b->err != TIR_OK)
		return;
	if (update_flags) {
		fl[TIR_FLAG_N] = mk_select(b, cond, mk_sign_bit(b, value), fl[TIR_FLAG_N]);
		fl[TIR_FLAG_Z] = mk_select(b, cond, mk_is_zero(b, value), fl[TIR_FLAG_Z]);
	}
}

static void lift_mov(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	const cs_arm_op *rd_op, *src_op;
	int rd;
	uint32_t value;

	if (a->op_count != 2) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	rd_op = &a->operands[0];
	src_op = &a->operands[1];
	if (rd_op->type != ARM_OP_REG || (rd = reg_gp_index((arm_reg)rd_op->reg)) < 0) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}

	if (src_op->type == ARM_OP_IMM) {
		if (src_op->subtracted) {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
		if (in->size == 4) {
			/* MOVW: load a 16-bit immediate. */
			value = mk_const32(b, (uint32_t)src_op->imm & 0xffffu);
		} else {
			/* Thumb16 MOV immediate. */
			if (src_op->imm < 0 || src_op->imm > 255) {
				fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
				return;
			}
			value = mk_const32(b, (uint32_t)src_op->imm);
		}
	} else if (src_op->type == ARM_OP_REG) {
		if (in->size == 4 || src_op->shift.type != ARM_SFT_INVALID) {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
		value = reg_value(b, roots, (arm_reg)src_op->reg);
		if (b->err != TIR_OK)
			return;
	} else {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}

	apply_mov(b, cond, rd, value, a->update_flags, roots, fl);
}

/*
 * The narrow high-register-less MOV (encoding 0001100) is reported by
 * Capstone as "adds Rd, Rm, #0". A genuine Thumb ADD immediate can never
 * encode #0, so an op_count==3 ADD whose immediate is 0 is exactly that
 * MOV alias: it copies Rm into Rd and, as MOVS, updates only N/Z.
 */
static int is_mov_alias(const cs_insn *in, const cs_arm *a)
{
	return in->size == 2 && a->op_count == 3 &&
			a->operands[2].type == ARM_OP_IMM && a->operands[2].imm == 0 &&
			!a->operands[2].subtracted;
}

static void lift_mov_alias(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	const cs_arm_op *rd_op = &a->operands[0];
	const cs_arm_op *rm_op = &a->operands[1];
	int rd, rm;
	uint32_t value;

	if (rd_op->type != ARM_OP_REG || (rd = reg_low_index((arm_reg)rd_op->reg)) < 0 ||
			rm_op->type != ARM_OP_REG || (rm = reg_low_index((arm_reg)rm_op->reg)) < 0 ||
			rm_op->shift.type != ARM_SFT_INVALID) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	value = roots[rm];
	apply_mov(b, cond, rd, value, a->update_flags, roots, fl);
}

static void lift_movt(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	const cs_arm_op *rd_op, *imm_op;
	int rd;
	uint32_t low, high, merged;

	(void)fl;
	if (in->size != 4 || a->op_count != 2) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	rd_op = &a->operands[0];
	imm_op = &a->operands[1];
	if (rd_op->type != ARM_OP_REG || (rd = reg_gp_index((arm_reg)rd_op->reg)) < 0 ||
			imm_op->type != ARM_OP_IMM || imm_op->subtracted) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	low = mk_binop(b, TIR_OP_AND, TIR_TYPE_I32, roots[rd], mk_const32(b, 0xffffu));
	high = mk_const32(b, ((uint32_t)imm_op->imm & 0xffffu) << 16);
	merged = mk_binop(b, TIR_OP_OR, TIR_TYPE_I32, low, high);
	roots[rd] = mk_select(b, cond, merged, roots[rd]);
}

static void lift_addsub(builder *b, const cs_insn *in, const cs_arm *a,
		int is_sub, uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	const cs_arm_op *rd_op;
	int rd;
	uint32_t x, y, res;
	uint32_t newfl[TIR_NFLAGS];
	unsigned k;

	if (in->size != 2 || a->op_count < 2 || a->op_count > 3) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	rd_op = &a->operands[0];
	if (rd_op->type != ARM_OP_REG || (rd = reg_low_index((arm_reg)rd_op->reg)) < 0) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}

	if (a->op_count == 3) {
		const cs_arm_op *xn = &a->operands[1];
		const cs_arm_op *yn = &a->operands[2];
		int xidx;
		if (xn->type != ARM_OP_REG || (xidx = reg_low_index((arm_reg)xn->reg)) < 0 ||
				xn->shift.type != ARM_SFT_INVALID) {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
		x = roots[xidx];
		if (yn->type == ARM_OP_REG) {
			int yidx;
			if (yn->shift.type != ARM_SFT_INVALID ||
					(yidx = reg_low_index((arm_reg)yn->reg)) < 0) {
				fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
				return;
			}
			y = roots[yidx];
		} else if (yn->type == ARM_OP_IMM) {
			if (yn->subtracted || yn->imm < 0 || yn->imm > 7) {
				fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
				return;
			}
			y = mk_const32(b, (uint32_t)yn->imm);
		} else {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
	} else {
		const cs_arm_op *yn = &a->operands[1];
		/* Two-operand short form: the destination is also the accumulator. */
		x = roots[rd];
		if (yn->type == ARM_OP_IMM) {
			if (yn->subtracted || yn->imm < 0 || yn->imm > 255) {
				fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
				return;
			}
			y = mk_const32(b, (uint32_t)yn->imm);
		} else if (yn->type == ARM_OP_REG) {
			int yidx;
			if (yn->shift.type != ARM_SFT_INVALID ||
					(yidx = reg_low_index((arm_reg)yn->reg)) < 0) {
				fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
				return;
			}
			y = roots[yidx];
		} else {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
	}

	if (b->err != TIR_OK)
		return;

	res = is_sub ? mk_sub(b, x, y) : mk_add(b, x, y);
	apply_predicated_write(b, cond, roots, rd, res);
	if (b->err != TIR_OK)
		return;

	if (a->update_flags) {
		if (is_sub)
			flags_for_sub(b, x, y, res, newfl);
		else
			flags_for_add(b, x, y, res, newfl);
		for (k = 0; k < TIR_NFLAGS; ++k)
			fl[k] = mk_select(b, cond, newfl[k], fl[k]);
	}
}

static void lift_cmp(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS])
{
	const cs_arm_op *xn, *yn;
	int xidx;
	uint32_t x, y, res;
	uint32_t newfl[TIR_NFLAGS];
	unsigned k;

	if (in->size != 2 || a->op_count != 2) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	xn = &a->operands[0];
	yn = &a->operands[1];
	if (xn->type != ARM_OP_REG || (xidx = reg_gp_index((arm_reg)xn->reg)) < 0) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	x = roots[xidx];
	if (yn->type == ARM_OP_REG) {
		if (yn->shift.type != ARM_SFT_INVALID) {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
		y = reg_value(b, roots, (arm_reg)yn->reg);
	} else if (yn->type == ARM_OP_IMM) {
		if (yn->subtracted || yn->imm < 0 || yn->imm > 255) {
			fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
			return;
		}
		y = mk_const32(b, (uint32_t)yn->imm);
	} else {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return;
	}
	if (b->err != TIR_OK)
		return;

	/* CMP always updates the flags, even when predicated inside an IT. */
	res = mk_sub(b, x, y);
	flags_for_sub(b, x, y, res, newfl);
	for (k = 0; k < TIR_NFLAGS; ++k)
		fl[k] = mk_select(b, cond, newfl[k], fl[k]);
}

static int decode_ldst(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t roots[TIR_NREGS], int *rt_out, uint32_t *addr_out,
		uint32_t *value_out)
{
	const cs_arm_op *rt_op, *mem_op;
	int rt, base;
	uint32_t base_node, disp_node, addr;

	if (in->size != 2 || a->op_count != 2 || a->writeback ||
			in->detail->writeback || a->post_index) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return 0;
	}
	rt_op = &a->operands[0];
	mem_op = &a->operands[1];
	if (rt_op->type != ARM_OP_REG || (rt = reg_low_index((arm_reg)rt_op->reg)) < 0 ||
			mem_op->type != ARM_OP_MEM) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return 0;
	}
	if (mem_op->mem.index != ARM_REG_INVALID || mem_op->mem.scale != 1 ||
			mem_op->mem.lshift != 0 || mem_op->subtracted ||
			mem_op->mem.disp < 0 || (base = reg_low_index(mem_op->mem.base)) < 0) {
		fail(b, TIR_ERR_UNSUPPORTED, (uint32_t)in->address);
		return 0;
	}
	base_node = roots[base];
	disp_node = mk_const32(b, (uint32_t)mem_op->mem.disp);
	addr = mk_add(b, base_node, disp_node); /* 32-bit wrapping address */
	if (b->err != TIR_OK)
		return 0;

	*rt_out = rt;
	*addr_out = addr;
	if (value_out)
		*value_out = roots[rt];
	return 1;
}

static uint32_t load8_node(builder *b, uint32_t mem, uint32_t addr)
{
	uint32_t kids[2] = { mem, addr };
	return add_node(b, TIR_OP_LOAD8, TIR_TYPE_I32, kids, 2, 0, -1, -1);
}

static uint32_t store8_node(builder *b, uint32_t mem, uint32_t addr, uint32_t byte)
{
	uint32_t kids[3] = { mem, addr, byte };
	return add_node(b, TIR_OP_STORE8, TIR_TYPE_MEM, kids, 3, 0, -1, -1);
}

static uint32_t extract_byte(builder *b, uint32_t word, unsigned idx)
{
	/* The evaluator derives byte idx with a shift and a mask. */
	return add_node(b, TIR_OP_EXTRACT_BYTE, TIR_TYPE_I32, &word, 1,
			(uint32_t)idx, -1, -1);
}

static void lift_ldr(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS],
		uint32_t mem_root)
{
	int rt = -1;
	uint32_t addr = TIR_BAD_NODE, byte_node, assembled = 0;
	unsigned j;

	(void)fl;
	if (!decode_ldst(b, in, a, roots, &rt, &addr, NULL))
		return;
	/* Little-endian, unaligned allowed: four independent byte loads. */
	for (j = 0; j < 4; ++j) {
		uint32_t a_j = mk_add(b, addr, mk_const32(b, j));
		byte_node = load8_node(b, mem_root, a_j);
		if (j == 0)
			assembled = byte_node;
		else
			assembled = mk_binop(b, TIR_OP_OR, TIR_TYPE_I32, assembled,
					mk_shift(b, TIR_OP_SHL, byte_node, 8u * j));
	}
	roots[rt] = mk_select(b, cond, assembled, roots[rt]);
}

static void lift_str(builder *b, const cs_insn *in, const cs_arm *a,
		uint32_t cond, uint32_t roots[TIR_NREGS], uint32_t fl[TIR_NFLAGS],
		uint32_t *mem_root)
{
	int rt = -1;
	uint32_t addr = TIR_BAD_NODE, value = TIR_BAD_NODE, updated, byte_node, a_j;
	unsigned j;

	(void)fl;
	if (!decode_ldst(b, in, a, roots, &rt, &addr, &value))
		return;
	updated = *mem_root;
	for (j = 0; j < 4; ++j) {
		a_j = mk_add(b, addr, mk_const32(b, j));
		byte_node = extract_byte(b, value, j);
		updated = store8_node(b, updated, a_j, byte_node);
	}
	/* A predicated store keeps the old memory verbatim when not taken. */
	*mem_root = mk_select(b, cond, updated, *mem_root);
}

/* ===================================================================== */
/* Evaluation                                                            */
/* ===================================================================== */

typedef struct {
	const cs_thumb_ir *g;
	const cs_thumb_ir_input *in;
	uint32_t *value;	/* scalar memo, one slot per node */
	uint8_t *state;		/* 0 unseen, 1 on stack, 2 evaluated */
	uint32_t *stack;
	size_t stack_n, stack_cap;
	tir_status_t err;
} evaluator;

#define EVAL_PHASE_MARK 0x80000000u

static int eval_push(evaluator *e, uint32_t frame)
{
	if (e->stack_n == e->stack_cap) {
		size_t nc = e->stack_cap ? e->stack_cap * 2 : 64;
		uint32_t *grown = (uint32_t *)realloc(e->stack, nc * sizeof(uint32_t));
		if (!grown) {
			e->err = TIR_ERR_NOMEM;
			return 0;
		}
		e->stack = grown;
		e->stack_cap = nc;
	}
	e->stack[e->stack_n++] = frame;
	return 1;
}

static tir_status_t mem_read(evaluator *e, uint32_t mem_id, uint32_t addr, uint8_t *out);

static tir_status_t eval_scalar_id(evaluator *e, uint32_t id)
{
	const cs_thumb_ir *g = e->g;
	/* Each invocation only drains frames it pushed itself; nested calls
	 * (lazy SELECT branches) share the stack but keep their own baseline. */
	size_t base;

	if (e->err != TIR_OK)
		return e->err;
	if (id >= g->node_count || g->nodes[id].type == TIR_TYPE_MEM)
		return TIR_ERR_ARGUMENT;
	if (e->state[id] == 2)
		return TIR_OK;
	if (!eval_push(e, id))
		return e->err;
	base = e->stack_n - 1;

	while (e->stack_n > base) {
		uint32_t frame = e->stack[--e->stack_n];
		uint32_t nid = frame & ~EVAL_PHASE_MARK;
		int phase = (frame & EVAL_PHASE_MARK) != 0;
		const tir_node *nd;
		uint32_t a, c, r;

		if (nid >= g->node_count) {
			e->err = TIR_ERR_ARGUMENT;
			return e->err;
		}
		nd = &g->nodes[nid];
		if (!phase) {
			if (e->state[nid] == 2)
				continue;
			if (nd->op == TIR_OP_CONST) {
				e->value[nid] = nd->constant;
				e->state[nid] = 2;
				continue;
			}
			if (nd->op == TIR_OP_ENTRY_REG) {
				e->value[nid] = e->in->regs[nd->entry_reg];
				e->state[nid] = 2;
				continue;
			}
			if (nd->op == TIR_OP_ENTRY_FLAG) {
				e->value[nid] = e->in->flags[nd->entry_flag] ? 1u : 0u;
				e->state[nid] = 2;
				continue;
			}
			e->state[nid] = 1;
			if (!eval_push(e, nid | EVAL_PHASE_MARK))
				return e->err;
			if (nd->op == TIR_OP_SELECT) {
				/* Lazy: only the condition is forced up front; the
				 * chosen branch is evaluated at resolve time. */
				if (!eval_push(e, nd->child[0]))
					return e->err;
			} else if (nd->op == TIR_OP_LOAD8) {
				/* Memory child is walked by mem_read at resolve. */
				if (!eval_push(e, nd->child[1]))
					return e->err;
			} else {
				int k;
				for (k = (int)nd->child_count - 1; k >= 0; --k) {
					const tir_node *ch = &g->nodes[nd->child[k]];
					if (ch->type != TIR_TYPE_MEM && !eval_push(e, nd->child[k]))
						return e->err;
				}
			}
			continue;
		}

		if (e->state[nid] == 2)
			continue;
		switch (nd->op) {
		case TIR_OP_ADD:
			e->value[nid] = e->value[nd->child[0]] + e->value[nd->child[1]];
			break;
		case TIR_OP_SUB:
			e->value[nid] = e->value[nd->child[0]] - e->value[nd->child[1]];
			break;
		case TIR_OP_AND:
			e->value[nid] = e->value[nd->child[0]] & e->value[nd->child[1]];
			break;
		case TIR_OP_OR:
			e->value[nid] = e->value[nd->child[0]] | e->value[nd->child[1]];
			break;
		case TIR_OP_XOR:
			e->value[nid] = e->value[nd->child[0]] ^ e->value[nd->child[1]];
			break;
		case TIR_OP_SHL:
			e->value[nid] = e->value[nd->child[0]] << nd->constant;
			break;
		case TIR_OP_LSR:
			e->value[nid] = e->value[nd->child[0]] >> nd->constant;
			break;
		case TIR_OP_NOT1:
			e->value[nid] = e->value[nd->child[0]] ? 0u : 1u;
			break;
		case TIR_OP_AND1:
			e->value[nid] = (e->value[nd->child[0]] & e->value[nd->child[1]]) ? 1u : 0u;
			break;
		case TIR_OP_OR1:
			e->value[nid] = (e->value[nd->child[0]] | e->value[nd->child[1]]) ? 1u : 0u;
			break;
		case TIR_OP_XOR1:
			e->value[nid] = (e->value[nd->child[0]] ^ e->value[nd->child[1]]) ? 1u : 0u;
			break;
		case TIR_OP_IS_ZERO:
			e->value[nid] = e->value[nd->child[0]] == 0u;
			break;
		case TIR_OP_SIGN_BIT:
			e->value[nid] = (e->value[nd->child[0]] >> 31) & 1u;
			break;
		case TIR_OP_CARRY_ADD:
			a = e->value[nd->child[0]];
			c = e->value[nd->child[1]];
			e->value[nid] = ((uint64_t)a + (uint64_t)c) > 0xffffffffULL;
			break;
		case TIR_OP_NOBORROW_SUB:
			a = e->value[nd->child[0]];
			c = e->value[nd->child[1]];
			e->value[nid] = a >= c;
			break;
		case TIR_OP_OVERFLOW_ADD:
			a = e->value[nd->child[0]];
			c = e->value[nd->child[1]];
			r = a + c;
			e->value[nid] = ((~(a ^ c)) & (a ^ r) & 0x80000000u) != 0;
			break;
		case TIR_OP_OVERFLOW_SUB:
			a = e->value[nd->child[0]];
			c = e->value[nd->child[1]];
			r = a - c;
			e->value[nid] = ((a ^ c) & (a ^ r) & 0x80000000u) != 0;
			break;
		case TIR_OP_EXTRACT_BYTE:
			e->value[nid] = (e->value[nd->child[0]] >> (8u * nd->constant)) & 0xffu;
			break;
		case TIR_OP_LOAD8: {
			uint8_t byte = 0;
			tir_status_t st;
			st = mem_read(e, nd->child[0], e->value[nd->child[1]], &byte);
			if (st != TIR_OK)
				return st;
			e->value[nid] = byte;
			break;
		}
		case TIR_OP_SELECT: {
			int taken = (e->value[nd->child[0]] & 1u) != 0;
			uint32_t chosen = taken ? nd->child[1] : nd->child[2];
			tir_status_t st = eval_scalar_id(e, chosen);
			if (st != TIR_OK)
				return st;
			e->value[nid] = e->value[chosen];
			break;
		}
		default:
			e->err = TIR_ERR_BAD_ENCODING;
			return e->err;
		}
		e->state[nid] = 2;
	}
	return TIR_OK;
}

static tir_status_t mem_read(evaluator *e, uint32_t mem_id, uint32_t addr, uint8_t *out)
{
	const cs_thumb_ir *g = e->g;

	for (;;) {
		const tir_node *nd;
		if (mem_id >= g->node_count)
			return TIR_ERR_ARGUMENT;
		nd = &g->nodes[mem_id];
		switch (nd->op) {
		case TIR_OP_ENTRY_MEM:
			if (!e->in->read8 ||
					e->in->read8(e->in->read8_user, addr, out) != 0) {
				e->err = TIR_ERR_READ_FAILED;
				return e->err;
			}
			return TIR_OK;
		case TIR_OP_STORE8: {
			tir_status_t st = eval_scalar_id(e, nd->child[1]);
			uint32_t stored_addr, byte;
			if (st != TIR_OK)
				return st;
			st = eval_scalar_id(e, nd->child[2]);
			if (st != TIR_OK)
				return st;
			stored_addr = e->value[nd->child[1]];
			byte = e->value[nd->child[2]];
			if (stored_addr == addr) {
				*out = (uint8_t)(byte & 0xffu);
				return TIR_OK;
			}
			mem_id = nd->child[0];
			break;
		}
		case TIR_OP_SELECT: {
			tir_status_t st = eval_scalar_id(e, nd->child[0]);
			int taken;
			if (st != TIR_OK)
				return st;
			taken = (e->value[nd->child[0]] & 1u) != 0;
			mem_id = taken ? nd->child[1] : nd->child[2];
			break;
		}
		default:
			return TIR_ERR_BAD_ENCODING;
		}
	}
}

/* ===================================================================== */
/* Public API                                                            */
/* ===================================================================== */

const char *CAPSTONE_API cs_thumb_ir_strerror(tir_status_t status)
{
	switch (status) {
	case TIR_OK:
		return "ok";
	case TIR_ERR_NOMEM:
		return "out of memory";
	case TIR_ERR_TRUNCATED:
		return "truncated instruction";
	case TIR_ERR_BAD_ENCODING:
		return "illegal instruction encoding";
	case TIR_ERR_UNSUPPORTED:
		return "unsupported instruction or operand";
	case TIR_ERR_IT_NESTED:
		return "nested IT block";
	case TIR_ERR_IT_UNCLOSED:
		return "unclosed IT block at end of fragment";
	case TIR_ERR_ADDR_WRAP:
		return "instruction address range wraps around";
	case TIR_ERR_READ_FAILED:
		return "entry memory read callback failed";
	case TIR_ERR_ARGUMENT:
		return "invalid argument";
	}
	return "unknown thumb ir error";
}

static void graph_free(cs_thumb_ir *g)
{
	if (!g)
		return;
	free(g->nodes);
	free(g->insns);
	free(g);
}

void CAPSTONE_API cs_thumb_ir_free(cs_thumb_ir *graph)
{
	graph_free(graph);
}

static tir_insn_rec *append_insn(builder *b)
{
	cs_thumb_ir *g = b->g;
	tir_insn_rec *grown;
	size_t nc;

	if (g->insn_count == g->insn_cap) {
		nc = g->insn_cap ? g->insn_cap * 2 : 16;
		grown = (tir_insn_rec *)realloc(g->insns, nc * sizeof(tir_insn_rec));
		if (!grown) {
			b->err = TIR_ERR_NOMEM;
			return NULL;
		}
		g->insns = grown;
		g->insn_cap = nc;
	}
	return &g->insns[g->insn_count++];
}

static tir_status_t publish_insn(builder *b, const cs_insn *in, uint32_t cond)
{
	cs_thumb_ir *g = b->g;
	tir_insn_rec *rec = append_insn(b);
	unsigned i;
	if (!rec)
		return b->err;
	rec->address = (uint32_t)in->address;
	rec->size = in->size;
	rec->cond = cond;
	for (i = 0; i < TIR_NREGS; ++i)
		rec->reg[i] = g->root_reg[i];
	for (i = 0; i < TIR_NFLAGS; ++i)
		rec->flag[i] = g->root_flag[i];
	rec->mem = g->root_mem;
	return TIR_OK;
}

tir_status_t CAPSTONE_API cs_thumb_ir_lift(const uint8_t *code, size_t code_size,
		uint32_t start_address, cs_thumb_ir **out, cs_thumb_ir_lift_error *err)
{
	csh handle = 0;
	cs_insn *insn = NULL;
	cs_thumb_ir *g = NULL;
	builder b;
	const uint8_t *cursor;
	size_t remain;
	uint64_t pc;
	int it_remaining = 0;
	tir_status_t st = TIR_OK;
	unsigned i;

	if (!out)
		return TIR_ERR_ARGUMENT;
	*out = NULL;
	if (err) {
		err->status = TIR_OK;
		err->address = 0;
	}
	if (code_size && !code)
		return TIR_ERR_ARGUMENT;

	g = (cs_thumb_ir *)calloc(1, sizeof(*g));
	if (!g)
		return TIR_ERR_NOMEM;
	b.g = g;
	b.err = TIR_OK;
	b.err_addr = 0;

	/* Symbolic entry leaves: r0..r12, N/Z/C/V, entry memory. */
	for (i = 0; i < TIR_NREGS; ++i)
		g->entry_reg[i] = g->root_reg[i] =
			mk_leaf(&b, TIR_OP_ENTRY_REG, TIR_TYPE_I32, (int)i, -1);
	for (i = 0; i < TIR_NFLAGS; ++i)
		g->entry_flag[i] = g->root_flag[i] =
			mk_leaf(&b, TIR_OP_ENTRY_FLAG, TIR_TYPE_I1, -1, (int)i);
	g->entry_mem = g->root_mem = mk_leaf(&b, TIR_OP_ENTRY_MEM, TIR_TYPE_MEM, -1, -1);
	if (b.err != TIR_OK)
		goto done;

	if (cs_open(CS_ARCH_ARM, CS_MODE_THUMB, &handle) != CS_ERR_OK) {
		b.err = TIR_ERR_NOMEM;
		b.err_addr = start_address;
		goto done;
	}
	if (cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK ||
			cs_option(handle, CS_OPT_SKIPDATA, CS_OPT_OFF) != CS_ERR_OK) {
		b.err = TIR_ERR_UNSUPPORTED;
		b.err_addr = start_address;
		goto done;
	}
	insn = cs_malloc(handle);
	if (!insn) {
		b.err = TIR_ERR_NOMEM;
		b.err_addr = start_address;
		goto done;
	}

	cursor = code;
	remain = code_size;
	pc = start_address;
	while (remain) {
		uint32_t insn_addr;
		unsigned need;
		uint32_t cond;
		cs_arm *a;

		if (remain < 2) {
			b.err = TIR_ERR_TRUNCATED;
			b.err_addr = (uint32_t)pc;
			goto done;
		}
		need = is_wide_halfword(cursor[1]) ? 4u : 2u;
		if (need == 4u && remain < 4u) {
			b.err = TIR_ERR_TRUNCATED;
			b.err_addr = (uint32_t)pc;
			goto done;
		}
		if (pc + need > 0x100000000ULL) {
			b.err = TIR_ERR_ADDR_WRAP;
			b.err_addr = (uint32_t)pc;
			goto done;
		}
		insn_addr = (uint32_t)pc;
		if (!cs_disasm_iter(handle, &cursor, &remain, &pc, insn)) {
			b.err = TIR_ERR_BAD_ENCODING;
			b.err_addr = insn_addr;
			goto done;
		}
		a = &insn->detail->arm;

		if (insn->id == ARM_INS_IT) {
			int members;
			if (it_remaining > 0) {
				fail(&b, TIR_ERR_IT_NESTED, insn_addr);
				goto done;
			}
			if (a->cc < ARM_CC_EQ || a->cc > ARM_CC_LE) {
				fail(&b, TIR_ERR_BAD_ENCODING, insn_addr);
				goto done;
			}
			members = it_member_count(insn->bytes[0]);
			if (members < 1 || members > 4) {
				fail(&b, TIR_ERR_BAD_ENCODING, insn_addr);
				goto done;
			}
			it_remaining = members;
			cond = mk_const1(&b, 1); /* IT itself executes unconditionally. */
			if (b.err != TIR_OK)
				goto done;
			if (publish_insn(&b, insn, cond) != TIR_OK)
				goto done;
			continue;
		}

		if (it_remaining > 0) {
			--it_remaining;
			if (a->cc == ARM_CC_INVALID || a->cc == ARM_CC_AL) {
				fail(&b, TIR_ERR_BAD_ENCODING, insn_addr);
				goto done;
			}
			cond = build_condition(&b, a->cc, g->root_flag);
		} else {
			cond = mk_const1(&b, 1);
		}
		if (b.err != TIR_OK) {
			if (b.err_addr == 0)
				b.err_addr = insn_addr;
			goto done;
		}

		switch (insn->id) {
		case ARM_INS_NOP:
			break;
		case ARM_INS_HINT:
			/* Thumb NOP is HINT #0, encoded as the halfword 0xBF00.
			 * Other hints (WFE/WFI/SEV/...) stay unsupported. */
			if (insn->size != 2 || insn->bytes[0] != 0x00 ||
					insn->bytes[1] != 0xbf) {
				fail(&b, TIR_ERR_UNSUPPORTED, insn_addr);
				goto done;
			}
			break;
		case ARM_INS_MOV:
			if (insn->size == 4 && a->op_count == 2 &&
					a->operands[1].type == ARM_OP_REG) {
				/* Wide MOV with a register source is outside the subset. */
				fail(&b, TIR_ERR_UNSUPPORTED, insn_addr);
				goto done;
			}
			lift_mov(&b, insn, a, cond, g->root_reg, g->root_flag);
			break;
		case ARM_INS_MOVS:
			if (insn->size != 2) {
				fail(&b, TIR_ERR_UNSUPPORTED, insn_addr);
				goto done;
			}
			lift_mov(&b, insn, a, cond, g->root_reg, g->root_flag);
			break;
		case ARM_INS_MOVT:
			lift_movt(&b, insn, a, cond, g->root_reg, g->root_flag);
			break;
		case ARM_INS_ADD:
			if (is_mov_alias(insn, a))
				lift_mov_alias(&b, insn, a, cond, g->root_reg, g->root_flag);
			else
				lift_addsub(&b, insn, a, 0, cond, g->root_reg, g->root_flag);
			break;
		/* Thumb SUB/SUBS both decode as ARM_INS_SUB; update_flags carries S. */
		case ARM_INS_SUB:
		case ARM_INS_SUBS:
			lift_addsub(&b, insn, a, 1, cond, g->root_reg, g->root_flag);
			break;
		case ARM_INS_CMP:
			lift_cmp(&b, insn, a, cond, g->root_reg, g->root_flag);
			break;
		case ARM_INS_LDR:
			lift_ldr(&b, insn, a, cond, g->root_reg, g->root_flag, g->root_mem);
			break;
		case ARM_INS_STR:
			lift_str(&b, insn, a, cond, g->root_reg, g->root_flag, &g->root_mem);
			break;
		default:
			fail(&b, TIR_ERR_UNSUPPORTED, insn_addr);
			goto done;
		}
		if (b.err != TIR_OK) {
			if (b.err_addr == 0)
				b.err_addr = insn_addr;
			goto done;
		}
		if (publish_insn(&b, insn, cond) != TIR_OK)
			goto done;
	}

	if (it_remaining > 0) {
		b.err = TIR_ERR_IT_UNCLOSED;
		b.err_addr = (uint32_t)pc;
		goto done;
	}

	*out = g;
	g = NULL;

done:
	if (b.err != TIR_OK) {
		st = b.err;
		if (err) {
			err->status = b.err;
			err->address = b.err_addr;
		}
	}
	if (insn)
		cs_free(insn, 1);
	if (handle)
		cs_close(&handle);
	graph_free(g);
	return st;
}

uint32_t CAPSTONE_API cs_thumb_ir_node_count(const cs_thumb_ir *graph)
{
	return graph ? (uint32_t)graph->node_count : 0;
}

tir_status_t CAPSTONE_API cs_thumb_ir_get_node(const cs_thumb_ir *graph, uint32_t id,
		cs_thumb_ir_node *node)
{
	const tir_node *src;
	unsigned i;
	if (!graph || !node || id >= graph->node_count)
		return TIR_ERR_ARGUMENT;
	src = &graph->nodes[id];
	node->id = id;
	node->op = src->op;
	node->type = src->type;
	node->child_count = src->child_count;
	for (i = 0; i < 4; ++i)
		node->child[i] = i < src->child_count ? src->child[i] : 0;
	node->constant = src->constant;
	node->entry_reg = src->entry_reg;
	node->entry_flag = src->entry_flag;
	return TIR_OK;
}

uint32_t CAPSTONE_API cs_thumb_ir_insn_count(const cs_thumb_ir *graph)
{
	return graph ? (uint32_t)graph->insn_count : 0;
}

tir_status_t CAPSTONE_API cs_thumb_ir_get_insn(const cs_thumb_ir *graph, uint32_t idx,
		cs_thumb_ir_insn *insn)
{
	const tir_insn_rec *src;
	unsigned i;
	if (!graph || !insn || idx >= graph->insn_count)
		return TIR_ERR_ARGUMENT;
	src = &graph->insns[idx];
	insn->address = src->address;
	insn->size = src->size;
	insn->cond_node = src->cond;
	for (i = 0; i < TIR_NREGS; ++i)
		insn->reg_root[i] = src->reg[i];
	for (i = 0; i < TIR_NFLAGS; ++i)
		insn->flag_root[i] = src->flag[i];
	insn->mem_root = src->mem;
	return TIR_OK;
}

uint32_t CAPSTONE_API cs_thumb_ir_reg_root(const cs_thumb_ir *graph, uint8_t reg_index)
{
	if (!graph || reg_index >= TIR_NREGS)
		return TIR_BAD_NODE;
	return graph->root_reg[reg_index];
}

uint32_t CAPSTONE_API cs_thumb_ir_flag_root(const cs_thumb_ir *graph, uint8_t flag_index)
{
	if (!graph || flag_index >= TIR_NFLAGS)
		return TIR_BAD_NODE;
	return graph->root_flag[flag_index];
}

uint32_t CAPSTONE_API cs_thumb_ir_mem_root(const cs_thumb_ir *graph)
{
	return graph ? graph->root_mem : TIR_BAD_NODE;
}

uint32_t CAPSTONE_API cs_thumb_ir_entry_reg_node(const cs_thumb_ir *graph, uint8_t reg_index)
{
	if (!graph || reg_index >= TIR_NREGS)
		return TIR_BAD_NODE;
	return graph->entry_reg[reg_index];
}

uint32_t CAPSTONE_API cs_thumb_ir_entry_flag_node(const cs_thumb_ir *graph, uint8_t flag_index)
{
	if (!graph || flag_index >= TIR_NFLAGS)
		return TIR_BAD_NODE;
	return graph->entry_flag[flag_index];
}

uint32_t CAPSTONE_API cs_thumb_ir_entry_mem_node(const cs_thumb_ir *graph)
{
	return graph ? graph->entry_mem : TIR_BAD_NODE;
}

static tir_status_t begin_eval(const cs_thumb_ir *graph, const cs_thumb_ir_input *input,
		evaluator *e)
{
	if (!graph || !input)
		return TIR_ERR_ARGUMENT;
	memset(e, 0, sizeof(*e));
	e->g = graph;
	e->in = input;
	e->state = (uint8_t *)calloc(graph->node_count, 1);
	e->value = (uint32_t *)calloc(graph->node_count, sizeof(uint32_t));
	if (!e->state || !e->value) {
		free(e->state);
		free(e->value);
		return TIR_ERR_NOMEM;
	}
	return TIR_OK;
}

static void end_eval(evaluator *e)
{
	free(e->state);
	free(e->value);
	free(e->stack);
}

tir_status_t CAPSTONE_API cs_thumb_ir_eval_scalar(const cs_thumb_ir *graph, uint32_t node_id,
		const cs_thumb_ir_input *input, uint32_t *value)
{
	evaluator e;
	tir_status_t st;
	if (!value)
		return TIR_ERR_ARGUMENT;
	st = begin_eval(graph, input, &e);
	if (st != TIR_OK)
		return st;
	st = eval_scalar_id(&e, node_id);
	if (st == TIR_OK)
		*value = e.value[node_id];
	end_eval(&e);
	return st;
}

tir_status_t CAPSTONE_API cs_thumb_ir_eval_reg(const cs_thumb_ir *graph, uint8_t reg_index,
		const cs_thumb_ir_input *input, uint32_t *value)
{
	if (!graph || reg_index >= TIR_NREGS || !value)
		return TIR_ERR_ARGUMENT;
	return cs_thumb_ir_eval_scalar(graph, graph->root_reg[reg_index], input, value);
}

tir_status_t CAPSTONE_API cs_thumb_ir_eval_flag(const cs_thumb_ir *graph, uint8_t flag_index,
		const cs_thumb_ir_input *input, int *value)
{
	uint32_t raw = 0;
	tir_status_t st;
	if (!graph || flag_index >= TIR_NFLAGS || !value)
		return TIR_ERR_ARGUMENT;
	st = cs_thumb_ir_eval_scalar(graph, graph->root_flag[flag_index], input, &raw);
	if (st == TIR_OK)
		*value = raw ? 1 : 0;
	return st;
}

tir_status_t CAPSTONE_API cs_thumb_ir_eval_byte(const cs_thumb_ir *graph, uint32_t address,
		const cs_thumb_ir_input *input, uint8_t *value)
{
	evaluator e;
	tir_status_t st;
	if (!value)
		return TIR_ERR_ARGUMENT;
	st = begin_eval(graph, input, &e);
	if (st != TIR_OK)
		return st;
	st = mem_read(&e, graph->root_mem, address, value);
	end_eval(&e);
	return st;
}
