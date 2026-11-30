/*
xop.c

diStorm3 - Powerful disassembler for X86/AMD64
http://ragestorm.net/distorm/
distorm at gmail dot com
Copyright (C) 2003-2021 Gil Dabah
This library is licensed under the BSD license. See the file COPYING.
*/

/*
 * Handwritten decoder for the AMD XOP instructions that share the 0x8F
 * three-byte escape prefix:
 *
 *   VPCMOV      map 8, opcode A2, 128/256 bit, W selects source placement
 *   VPPERM      map 8, opcode A3, 128 bit, W selects source placement
 *   VPROTB/W/D/Q  map 9, opcodes 90/91/92/93, vector count in VVVV
 *   VPROTB/W/D/Q  map 8, opcodes C0/C1/C2/C3, imm8 count (W must be 0)
 *
 * The accepted encodings were verified against assembler output; other XOP
 * map/opcode combinations are rejected and fall back to the ordinary invalid
 * byte handling. The generated instruction trie is not touched: results are
 * emitted through the regular _DInst operand model and reuse operands_extract
 * for ModRM/SIB/displacement handling, so distorm_decompose, distorm_decode
 * and distorm_format all describe the very same instruction.
 *
 * Only byte reading is performed; nothing is ever executed and no host XOP
 * support is required.
 */

#include "config.h"
#include "xop.h"

#include "operands.h"
#include "instructions.h"
#include "x86defs.h"
#include "../include/mnemonics.h"

/* Defined in operands.c, maps a global register index to its RM_* class. */
extern uint32_t _REGISTERTORCLASS[];

/* XOP escape byte; overlaps the normal POP r/m opcode. */
#define XOP_ESCAPE_BYTE 0x8F

/* Kinds of supported instructions. */
enum {
	XK_NONE = 0,
	XK_VPCMOV,
	XK_VPPERM,
	XK_VPROTB,
	XK_VPROTW,
	XK_VPROTD,
	XK_VPROTQ
};

typedef struct {
	int kind;
	int map;			/* XOP map selector, 8 or 9. */
	int opcode;			/* Opcode byte following the escape. */
	int immForm;		/* VPROT: an imm8 count follows ModRM. */
	int requireW0;		/* W bit of the escape must be zero. */
	int requireL0;		/* L bit of the escape must be zero. */
	uint16_t opcodeId;	/* Mnemonic id. */
} XopInfo;

/* All supported instructions use pp = 0. */
static const XopInfo XopInfos[] = {
	{XK_VPROTB, 9, 0x90, 0, 0, 1, I_VPROTB},
	{XK_VPROTW, 9, 0x91, 0, 0, 1, I_VPROTW},
	{XK_VPROTD, 9, 0x92, 0, 0, 1, I_VPROTD},
	{XK_VPROTQ, 9, 0x93, 0, 0, 1, I_VPROTQ},
	{XK_VPROTB, 8, 0xC0, 1, 1, 1, I_VPROTB},
	{XK_VPROTW, 8, 0xC1, 1, 1, 1, I_VPROTW},
	{XK_VPROTD, 8, 0xC2, 1, 1, 1, I_VPROTD},
	{XK_VPROTQ, 8, 0xC3, 1, 1, 1, I_VPROTQ},
	/* VPPERM shares VPCMOV's W source swap; only L is forced to 128 bit. */
	{XK_VPPERM, 8, 0xA3, 0, 0, 1, I_VPPERM},
	{XK_VPCMOV, 8, 0xA2, 0, 0, 0, I_VPCMOV},
	{XK_NONE, 0, 0, 0, 0, 0, 0}
};

/* Nonzero when the byte sequence beginning at code starts a valid XOP prefix. */
static int xop_is_prefix(const uint8_t* code, int codeLen, _DecodeType dt)
{
	/* XOP does not exist in 16 bit decoding mode. */
	if (dt == Decode16Bits) return FALSE;
	if (codeLen < 2) return FALSE;
	if (code[0] != XOP_ESCAPE_BYTE) return FALSE;
	/* Maps 8..31 belong to the XOP escape; low maps keep the ordinary POP. */
	if ((code[1] & 0x1f) < 8) return FALSE;
	return TRUE;
}

/* Locate the descriptor for a map/opcode pair, or NULL when unsupported. */
static const XopInfo* xop_locate(unsigned int map, unsigned int opcode)
{
	unsigned int i;

	for (i = 0; XopInfos[i].kind != XK_NONE; i++) {
		if ((XopInfos[i].map == (int)map) && (XopInfos[i].opcode == (int)opcode))
			return &XopInfos[i];
	}
	return NULL;
}

/* Read one byte, failing the whole instruction on a truncated stream. */
static int xop_read_byte(_CodeInfo* ci, uint8_t* out)
{
	if (ci->codeLen < 1) return FALSE;
	*out = *ci->code;
	ci->code += 1;
	ci->codeLen -= 1;
	return TRUE;
}

int xop_decode(_CodeInfo* ci, _PrefixState* ps, const uint8_t* startCode, _DInst* di)
{
	const uint8_t* savedCode;
	int savedLen;
	int scannedPrefixes = FALSE;
	uint8_t b1, b2, opcodeByte, modrm, tail;
	unsigned int map, w, l, pp, vvvv;
	unsigned int rInv, xInv, bInv;
	const XopInfo* xi;
	_DecodeType effAdrSz;
	_InstInfo fakeIi;
	_Operand* op;
	unsigned int opsNo = 0;
	unsigned int vectorSize;
	unsigned int rmSlot, tailSlot;
	unsigned int highRegMask;

	if (ci->codeLen < 1) return XOP_NOT_PRESENT;

	/*
	 * Legacy prefixes may precede the escape. Scan them exactly like the
	 * ordinary path, but remember the position so we can rewind and let the
	 * normal decoder own the stream when this is not an XOP instruction.
	 */
	savedCode = ci->code;
	savedLen = ci->codeLen;
	if (*ci->code != XOP_ESCAPE_BYTE) {
		if (!prefixes_is_valid(*ci->code, ci->dt)) return XOP_NOT_PRESENT;
		prefixes_decode(ci, ps);
		scannedPrefixes = TRUE;
		if (ci->codeLen < 1 || *ci->code != XOP_ESCAPE_BYTE) {
			/* Not ours: restore state for the regular decoder. */
			ci->code = savedCode;
			ci->codeLen = savedLen;
			memset(ps, 0, sizeof(_PrefixState));
			return XOP_NOT_PRESENT;
		}
	}

	if (!xop_is_prefix(ci->code, ci->codeLen, ci->dt)) {
		if (scannedPrefixes) {
			ci->code = savedCode;
			ci->codeLen = savedLen;
			memset(ps, 0, sizeof(_PrefixState));
		}
		return XOP_NOT_PRESENT; /* Low map: ordinary POP handling. */
	}

	/*
	 * We now own an XOP instruction. Mark the prefix state as populated so
	 * decode_internal re-initializes it before the next instruction; without
	 * this the R/X/B/W/L bits we install below would leak into the POP or any
	 * other instruction that follows in the same stream.
	 */
	ps->count = 1;

	/* A VEX prefix cannot be combined with the XOP escape. */
	if (ps->decodedPrefixes & INST_PRE_VEX) return XOP_INVALID;

	/*
	 * A REX prefix preceding the escape carries no meaning for XOP: the
	 * escape byte supplies its own inverted R/X/B fields. Ignore the REX.
	 */
	if (ps->prefixExtType == PET_REX) {
		prefixes_ignore(ps, PFXIDX_REX);
		ps->decodedPrefixes &= ~INST_PRE_REX;
		ps->prefixExtType = PET_NONE;
		ps->vrex = 0;
	}

	/* Consume the three-byte XOP escape. */
	if (ci->codeLen < 3) return XOP_INVALID;
	b1 = ci->code[1];
	b2 = ci->code[2];
	ci->code += 3;
	ci->codeLen -= 3;
	if (ci->codeLen < 0) return XOP_INVALID;

	map = b1 & 0x1f;
	if (map != 8 && map != 9) return XOP_INVALID;
	rInv = (b1 >> 7) & 1;
	xInv = (b1 >> 6) & 1;
	bInv = (b1 >> 5) & 1;
	w = (b2 >> 7) & 1;
	vvvv = (~(b2 >> 3)) & 0xf;
	l = (b2 >> 2) & 1;
	pp = b2 & 3;

	/*
	 * In 32 bit mode the R/X/B extension bits do not exist; treat them as
	 * inverted-ones so no extension bit is synthesized (like VEX decoding).
	 * W still controls operand placement in VPCMOV, so it is read normally.
	 * The VVVV field follows the permissive OT_VXMM convention and is not
	 * range-limited here; only the trailing nibble is masked below.
	 */
	if (ci->dt == Decode32Bits) {
		rInv = xInv = bInv = 1;
	}
	highRegMask = (ci->dt == Decode64Bits) ? 0xf : 0x7;

	if (!xop_read_byte(ci, &opcodeByte)) return XOP_INVALID;
	xi = xop_locate(map, opcodeByte);
	if (xi == NULL) return XOP_INVALID;

	/* Enforce the per-instruction W/L/pp contract. */
	if (pp != 0) return XOP_INVALID;
	if (xi->requireW0 && w != 0) return XOP_INVALID;
	if (xi->requireL0 && l != 0) return XOP_INVALID;
	/*
	 * The immediate-count VPROT forms have no VVVV source register; the
	 * field must be the all-ones encoding (which decodes to vvvv == 0),
	 * otherwise the instruction is reserved.
	 */
	if (xi->immForm && vvvv != 0) return XOP_INVALID;

	/* Feed the standard prefix state so operand extraction sees R/X/B/W/L. */
	ps->vrex = (rInv ? 0 : PREFIX_EX_R) |
	           (xInv ? 0 : PREFIX_EX_X) |
	           (bInv ? 0 : PREFIX_EX_B) |
	           (w ? PREFIX_EX_W : 0) |
	           (l ? PREFIX_EX_L : 0);
	ps->vexV = vvvv;

	if (!xop_read_byte(ci, &modrm)) return XOP_INVALID;

	memset(di, 0, sizeof(_DInst));
	di->addr = ci->codeOffset & ci->addrMask;
	di->base = R_NONE;
	di->segment = R_NONE;
	di->opcode = xi->opcodeId;
	di->flags = FLAG_DST_WR;
	FLAG_SET_OPSIZE(di, Decode32Bits);

	/* Effective address size, honoring a 0x67 prefix the normal way. */
	if (ps->decodedPrefixes & INST_PRE_ADDR_SIZE) {
		effAdrSz = (ci->dt == Decode32Bits) ? Decode16Bits : Decode32Bits;
		ps->usedPrefixes |= INST_PRE_ADDR_SIZE;
	} else {
		effAdrSz = ci->dt;
	}
	FLAG_SET_ADDRSIZE(di, effAdrSz);

	/* A minimal stand-in instruction; only the operand type switches run. */
	memset(&fakeIi, 0, sizeof(fakeIi));
	fakeIi.opcodeId = xi->opcodeId;
	vectorSize = l ? 256 : 128;

	if (xi->kind == XK_VPCMOV || xi->kind == XK_VPPERM) {
		/*
		 * Both four-operand instructions use the same Intel ordering and
		 * W-controlled source swap:
		 *   DEST (ModRM.reg), SRC1 (VVVV), SRC2, SRC3.
		 * W=0: SRC2 is ModRM, SRC3 is the tail byte's high nibble.
		 * W=1: SRC3 is ModRM and SRC2 comes from the tail byte.
		 * VPPERM is always 128 bit; VPCMOV follows L (128 or 256 bit).
		 */
		unsigned int destType = (xi->kind == XK_VPCMOV) ? OT_YXMM : OT_XMM;
		unsigned int vType = (xi->kind == XK_VPCMOV) ? OT_VYXMM : OT_VXMM;
		unsigned int rmType = (xi->kind == XK_VPCMOV) ? OT_YXMM128_256 : OT_XMM128;
		unsigned int regBase = l ? AVXREGS_BASE : SSEREGS_BASE;

		rmSlot = w ? 3 : 2;
		tailSlot = w ? 2 : 3;

		op = &di->ops[opsNo++];
		if (!operands_extract(ci, di, &fakeIi, 0, destType, modrm, ps,
		                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;

		op = &di->ops[opsNo++];
		if (!operands_extract(ci, di, &fakeIi, 0, vType, modrm, ps,
		                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;

		/* ModRM (with any SIB/displacement) must be consumed before the tail. */
		op = &di->ops[rmSlot];
		if (!operands_extract(ci, di, &fakeIi, 0, rmType, modrm, ps,
		                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;
		opsNo = 4;

		if (!xop_read_byte(ci, &tail)) return XOP_INVALID;
		op = &di->ops[tailSlot];
		op->type = O_REG;
		op->size = (uint16_t)vectorSize;
		op->index = (uint8_t)(regBase + ((tail >> 4) & highRegMask));
		di->usedRegistersMask |= _REGISTERTORCLASS[op->index];
	}
	else {
		/*
		 * VPROT family, 128 bit only. Intel order always starts
		 * DEST (ModRM.reg), DATA (ModRM r/m or m128), then the count.
		 */
		op = &di->ops[opsNo++];
		if (!operands_extract(ci, di, &fakeIi, 0, OT_XMM, modrm, ps,
		                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;

		op = &di->ops[opsNo++];
		if (!operands_extract(ci, di, &fakeIi, 0, OT_XMM128, modrm, ps,
		                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;

		if (xi->immForm) {
			/* W=0 form: the trailing byte is a genuine imm8 count. */
			op = &di->ops[opsNo++];
			if (!operands_extract(ci, di, &fakeIi, 0, OT_IMM8, modrm, ps,
			                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;
		} else {
			/* Map 9 form: the count is the vector register in VVVV. */
			op = &di->ops[opsNo++];
			if (!operands_extract(ci, di, &fakeIi, 0, OT_VXMM, modrm, ps,
			                      Decode32Bits, effAdrSz, op)) return XOP_INVALID;
		}
	}

	di->opsNo = (uint8_t)opsNo;
	di->size = (uint8_t)(ci->code - startCode);
	if (di->size == 0 || di->size > INST_MAXIMUM_SIZE) return XOP_INVALID;

	if (scannedPrefixes) di->unusedPrefixesMask = prefixes_set_unused_mask(ps);

	di->meta = 0;
	META_SET_ISC(di, ISC_XOP);

	return XOP_DECODED;
}
