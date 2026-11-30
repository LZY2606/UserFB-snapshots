/*
xop_contract.c

Contract tests for the handwritten AMD XOP decoder in src/xop.c.

The cases are registered through task_support/check.h in three groups:
  routing      - 0x8F POP/XOP split, map/opcode validity, 16 bit legacy mode
  operands     - exact _DInst operand model (type/index/size, memory fields,
                 W source swapping, tail byte vs real imm8, masks/flags)
  continuation- mixed byte streams, small-capacity re-entry, truncation and
                 invalid combinations never leaking into following code

Only static byte arrays are decoded; nothing is executed and no host XOP
support is required. This file deliberately defines no main().
*/

#include "include/distorm.h"
#include "include/mnemonics.h"
#include "task_support/check.h"
#include "task_support/inputs.h"

#include <string.h>

#define BASE_OFFSET ((_OffsetType)0x40000u)

static void setup_ci(_CodeInfo* ci, const unsigned char* code, int len, _DecodeType dt)
{
	memset(ci, 0, sizeof(_CodeInfo));
	ci->code = code;
	ci->codeLen = len;
	ci->codeOffset = BASE_OFFSET;
	ci->dt = dt;
}

/* Decode a single instruction and require exactly one result slot. */
static int decode_single(const unsigned char* code, int len, _DecodeType dt, _DInst* di, unsigned int* n)
{
	_CodeInfo ci;
	setup_ci(&ci, code, len, dt);
	TASK_CHECK(distorm_decompose(&ci, di, 16, n) == DECRES_SUCCESS);
	TASK_CHECK(*n >= 1);
	return 0;
}

static int is_reg(const _DInst* di, unsigned int slot, unsigned int index, unsigned int size)
{
	TASK_CHECK(di->ops[slot].type == O_REG);
	TASK_CHECK(di->ops[slot].index == index);
	TASK_CHECK(di->ops[slot].size == size);
	return 0;
}

/******************************* routing ************************************/

static int routing_pop_kept(void)
{
	_DInst di[16];
	unsigned int n;

	/* Low map (second byte low five bits < 8) must remain ordinary POP. */
	if (decode_single(plain_pop, (int)sizeof(plain_pop), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(n == 1);
	TASK_CHECK(di[0].opcode == I_POP);
	TASK_CHECK(di[0].size == sizeof(plain_pop));
	TASK_CHECK(di[0].flags != FLAG_NOT_DECODABLE);
	TASK_CHECK(di[0].ops[0].type == O_SMEM);
	TASK_CHECK(di[0].ops[0].index == R_RAX);
	TASK_CHECK(di[0].ops[0].size == 64);

	/* ModRM mod=11 form is POP RAX, still routed through the POP opcode. */
	if (decode_single(plain_pop_reg, (int)sizeof(plain_pop_reg), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(n == 1);
	TASK_CHECK(di[0].opcode == I_POP);
	TASK_CHECK(di[0].size == sizeof(plain_pop_reg));
	TASK_CHECK(di[0].ops[0].type == O_REG);
	TASK_CHECK(di[0].ops[0].index == R_RAX);
	return 0;
}

static int routing_xop_claimed(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_registers, (int)sizeof(xop_registers), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(n == 1);
	TASK_CHECK(di[0].opcode == I_VPCMOV);
	TASK_CHECK(di[0].size == 6);
	TASK_CHECK(di[0].flags != FLAG_NOT_DECODABLE);
	TASK_CHECK(META_GET_ISC(di[0].meta) == ISC_XOP);
	return 0;
}

static int routing_unsupported_invalid(void)
{
	_CodeInfo ci;
	_DInst di[16];
	unsigned int n, i;
	static const unsigned char* bad[] = {
		xop_unknown_opcode, xop_bad_map10, xop_vperm_256, xop_vprot_imm_w1,
		xop_vprot_imm_bad_vvvv
	};
	static const int bad_len[] = {
		sizeof(xop_unknown_opcode), sizeof(xop_bad_map10),
		sizeof(xop_vperm_256), sizeof(xop_vprot_imm_w1),
		sizeof(xop_vprot_imm_bad_vvvv)
	};

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		setup_ci(&ci, bad[i], bad_len[i], Decode64Bits);
		TASK_CHECK(distorm_decompose(&ci, di, 16, &n) == DECRES_SUCCESS);
		/* The whole input is always consumed, one byte at a time on failure. */
		TASK_CHECK(ci.nextOffset == BASE_OFFSET + (unsigned)bad_len[i]);
		{
			unsigned int saw_supported = 0;
			unsigned int j;
			for (j = 0; j < n; j++) {
				if (di[j].opcode == I_VPCMOV || di[j].opcode == I_VPPERM ||
				    (di[j].opcode >= I_VPROTB && di[j].opcode <= I_VPROTQ))
					saw_supported = 1;
			}
			TASK_CHECK(!saw_supported);
		}
	}
	return 0;
}

static int routing_16bit_legacy(void)
{
	_DInst di[16];
	unsigned int n;

	/* 16 bit mode never takes the XOP path: first byte is an invalid DB. */
	if (decode_single(xop_registers, (int)sizeof(xop_registers), Decode16Bits, di, &n)) return 1;
	TASK_CHECK(di[0].flags == FLAG_NOT_DECODABLE);
	TASK_CHECK(di[0].size == 1);
	TASK_CHECK(di[0].imm.byte == 0x8f);
	return 0;
}

/******************************* operands ***********************************/

static int operands_vpcmov_registers(void)
{
	_DInst di[16];
	_DecodedInst text;
	_CodeInfo ci;
	unsigned int n;

	if (decode_single(xop_registers, (int)sizeof(xop_registers), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opsNo == 4);
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM3, 128)) return 1;
	if (is_reg(&di[0], 2, R_XMM2, 128)) return 1;
	if (is_reg(&di[0], 3, R_XMM1, 128)) return 1;
	TASK_CHECK(di[0].usedRegistersMask == RM_SSE);
	TASK_CHECK((di[0].flags & FLAG_DST_WR) != 0);

	/* Text formatting describes the same instruction, not a parallel model. */
	setup_ci(&ci, xop_registers, (int)sizeof(xop_registers), Decode64Bits);
	distorm_format(&ci, &di[0], &text);
	TASK_CHECK(strcmp((const char*)text.mnemonic.p, "VPCMOV") == 0);
	TASK_CHECK(text.size == 6);
	return 0;
}

static int operands_vpcmov_w0_memory(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_vpcmov_w0_mem, (int)sizeof(xop_vpcmov_w0_mem), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opsNo == 4);
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM3, 128)) return 1;
	/* W=0: ModRM supplies SRC2 as the memory operand. */
	TASK_CHECK(di[0].ops[2].type == O_SMEM);
	TASK_CHECK(di[0].ops[2].index == R_RDI);
	TASK_CHECK(di[0].ops[2].size == 128);
	if (is_reg(&di[0], 3, R_XMM1, 128)) return 1;
	TASK_CHECK((di[0].usedRegistersMask & RM_DI) != 0);
	return 0;
}

static int operands_vpcmov_w1_swaps_memory(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_vpcmov_w1_mem, (int)sizeof(xop_vpcmov_w1_mem), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opsNo == 4);
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM2, 128)) return 1;
	/* W=1: tail register lands in SRC2, ModRM memory moves to SRC3. */
	if (is_reg(&di[0], 2, R_XMM1, 128)) return 1;
	TASK_CHECK(di[0].ops[3].type == O_SMEM);
	TASK_CHECK(di[0].ops[3].index == R_R8);
	TASK_CHECK(di[0].ops[3].size == 128);
	TASK_CHECK((di[0].usedRegistersMask & RM_R8) != 0);

	/* All-register W=1 form, explicit slot expectations. */
	if (decode_single(xop_vpcmov_w1_regs, (int)sizeof(xop_vpcmov_w1_regs), Decode64Bits, di, &n)) return 1;
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM1, 128)) return 1;
	if (is_reg(&di[0], 2, R_XMM3, 128)) return 1;
	if (is_reg(&di[0], 3, R_XMM2, 128)) return 1;
	return 0;
}

static int operands_vpcmov_256(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_vpcmov_256, (int)sizeof(xop_vpcmov_256), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opsNo == 4);
	if (is_reg(&di[0], 0, R_YMM4, 256)) return 1;
	if (is_reg(&di[0], 1, R_YMM3, 256)) return 1;
	if (is_reg(&di[0], 2, R_YMM2, 256)) return 1;
	if (is_reg(&di[0], 3, R_YMM1, 256)) return 1;
	TASK_CHECK(di[0].usedRegistersMask == RM_AVX);

	if (decode_single(xop_vpcmov_256_w1_mem, (int)sizeof(xop_vpcmov_256_w1_mem), Decode64Bits, di, &n)) return 1;
	if (is_reg(&di[0], 0, R_YMM4, 256)) return 1;
	TASK_CHECK(di[0].ops[3].type == O_SMEM);
	TASK_CHECK(di[0].ops[3].size == 256);
	TASK_CHECK(di[0].ops[3].index == R_R8);
	return 0;
}

static int operands_vpperm(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_vpperm, (int)sizeof(xop_vpperm), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPPERM);
	TASK_CHECK(di[0].size == 6);
	TASK_CHECK(di[0].opsNo == 4);
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM3, 128)) return 1;
	/* W=0: ModRM supplies SRC2, the tail byte high nibble supplies SRC3. */
	if (is_reg(&di[0], 2, R_XMM2, 128)) return 1;
	if (is_reg(&di[0], 3, R_XMM1, 128)) return 1;
	TASK_CHECK(di[0].usedRegistersMask == RM_SSE);

	/* W=1 all registers: tail and ModRM sources swap, exactly like VPCMOV. */
	if (decode_single(xop_vpperm_w1_regs, (int)sizeof(xop_vpperm_w1_regs), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPPERM);
	if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM3, 128)) return 1;
	if (is_reg(&di[0], 2, R_XMM1, 128)) return 1;
	if (is_reg(&di[0], 3, R_XMM2, 128)) return 1;

	/* W=1 memory form: the memory operand lands in SRC3 with real fields. */
	if (decode_single(xop_vpperm_w1_mem, (int)sizeof(xop_vpperm_w1_mem), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPPERM);
	TASK_CHECK(di[0].size == 7);
	if (is_reg(&di[0], 0, R_XMM11, 128)) return 1;
	if (is_reg(&di[0], 1, R_XMM10, 128)) return 1;
	if (is_reg(&di[0], 2, R_XMM9, 128)) return 1;
	TASK_CHECK(di[0].ops[3].type == O_SMEM);
	TASK_CHECK(di[0].ops[3].index == R_RAX);
	TASK_CHECK(di[0].ops[3].size == 128);
	TASK_CHECK(di[0].dispSize == 8);
	TASK_CHECK(di[0].disp == 0x40);
	return 0;
}

static int operands_vprot_imm_forms(void)
{
	static const unsigned char* blobs[] = {
		xop_vprotb_imm, xop_vprotw_imm, xop_vprotd_imm, xop_vprotq_imm
	};
	static const uint16_t ids[] = {I_VPROTB, I_VPROTW, I_VPROTD, I_VPROTQ};
	unsigned int i;

	for (i = 0; i < 4; i++) {
		_DInst di[16];
		unsigned int n;
		if (decode_single(blobs[i], 6, Decode64Bits, di, &n)) return 1;
		TASK_CHECK(di[0].opcode == ids[i]);
		TASK_CHECK(di[0].size == 6);
		TASK_CHECK(di[0].opsNo == 3);
		if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
		if (is_reg(&di[0], 1, R_XMM2, 128)) return 1;
		/* The final byte is a genuine imm8, kept in di->imm. */
		TASK_CHECK(di[0].ops[2].type == O_IMM);
		TASK_CHECK(di[0].ops[2].size == 8);
		TASK_CHECK(di[0].imm.byte == 9);
		TASK_CHECK((di[0].flags & FLAG_DST_WR) != 0);
	}
	return 0;
}

static int operands_vprot_vector_forms(void)
{
	static const unsigned char* blobs[] = {
		xop_vprotb_vec, xop_vprotw_vec, xop_vprotd_vec, xop_vprotq_vec
	};
	static const uint16_t ids[] = {I_VPROTB, I_VPROTW, I_VPROTD, I_VPROTQ};
	unsigned int i;

	for (i = 0; i < 4; i++) {
		_DInst di[16];
		unsigned int n;
		if (decode_single(blobs[i], 5, Decode64Bits, di, &n)) return 1;
		TASK_CHECK(di[0].opcode == ids[i]);
		TASK_CHECK(di[0].size == 5);
		TASK_CHECK(di[0].opsNo == 3);
		if (is_reg(&di[0], 0, R_XMM4, 128)) return 1;
		if (is_reg(&di[0], 1, R_XMM2, 128)) return 1;
		/* Vector count: VVVV is a register, there is no imm8 slot. */
		if (is_reg(&di[0], 2, R_XMM1, 128)) return 1;
		TASK_CHECK(di[0].imm.byte == 0);
	}
	return 0;
}

static int operands_high_regs_and_sib(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_high_sib, (int)sizeof(xop_high_sib), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPROTB);
	TASK_CHECK(di[0].size == 6);
	if (is_reg(&di[0], 0, R_XMM14, 128)) return 1;
	/* Complex memory: base R12, scaled index R13*4, 128 bit indirection. */
	TASK_CHECK(di[0].ops[1].type == O_MEM);
	TASK_CHECK(di[0].ops[1].index == R_R13);
	TASK_CHECK(di[0].ops[1].size == 128);
	TASK_CHECK(di[0].base == R_R12);
	TASK_CHECK(di[0].scale == 4);
	if (is_reg(&di[0], 2, R_XMM15, 128)) return 1;
	TASK_CHECK(di[0].usedRegistersMask == (RM_SSE | RM_R12 | RM_R13));
	return 0;
}

static int operands_gs_rip_relative(void)
{
	_DInst di[16];
	unsigned int n;

	if (decode_single(xop_gs_rip_imm, (int)sizeof(xop_gs_rip_imm), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPROTD);
	TASK_CHECK(di[0].size == 11);
	TASK_CHECK((di[0].flags & FLAG_RIP_RELATIVE) != 0);
	TASK_CHECK(SEGMENT_GET(di[0].segment) == R_GS);
	TASK_CHECK(di[0].ops[1].type == O_SMEM);
	TASK_CHECK(di[0].ops[1].index == R_RIP);
	TASK_CHECK(di[0].dispSize == 32);
	TASK_CHECK(di[0].disp == 0);
	TASK_CHECK(di[0].ops[2].type == O_IMM);
	TASK_CHECK(di[0].imm.byte == 7);
	return 0;
}

static int operands_address_override_and_32bit(void)
{
	_DInst di[16];
	unsigned int n;

	/* 0x67 in 64 bit mode forces a 32 bit address: [EDI], not a 64 bit base. */
	if (decode_single(xop_addr32_override, (int)sizeof(xop_addr32_override), Decode64Bits, di, &n)) return 1;
	TASK_CHECK(di[0].size == 7);
	TASK_CHECK(FLAG_GET_ADDRSIZE(di[0].flags) == Decode32Bits);
	TASK_CHECK(di[0].ops[2].type == O_SMEM);
	TASK_CHECK(di[0].ops[2].index == R_EDI);

	/* Native 32 bit mode: W still selects source placement. */
	if (decode_single(xop_32bit_w1_mem, (int)sizeof(xop_32bit_w1_mem), Decode32Bits, di, &n)) return 1;
	TASK_CHECK(di[0].opcode == I_VPCMOV);
	TASK_CHECK(di[0].ops[3].type == O_SMEM);
	TASK_CHECK(di[0].ops[3].index == R_EAX);
	TASK_CHECK(di[0].ops[3].size == 128);
	if (is_reg(&di[0], 2, R_XMM1, 128)) return 1;
	return 0;
}

/* The legacy text decoder must render the very same instructions. */
static int operands_text_decode_path(void)
{
	static unsigned char stream[sizeof(xop_registers) + sizeof(xop_vpperm) +
	                            sizeof(xop_vprotb_imm) + sizeof(xop_vprotb_vec) +
	                            sizeof(xop_vpcmov_w1_mem)];
	static const char* const mnemonics[] = {"VPCMOV", "VPPERM", "VPROTB", "VPROTB", "VPCMOV"};
	static const char* const operands_text[] = {
		"XMM4, XMM3, XMM2, XMM1",
		"XMM4, XMM3, XMM2, XMM1",
		"XMM4, XMM2, 0x9",
		"XMM4, XMM2, XMM1",
		"XMM4, XMM2, XMM1, DQWORD [R8]"
	};
	static const unsigned char sizes[] = {6, 6, 6, 5, 6};
	_DecodedInst out[16];
	unsigned int n = 0, p = 0, i;

	memcpy(stream + p, xop_registers, sizeof(xop_registers)); p += sizeof(xop_registers);
	memcpy(stream + p, xop_vpperm, sizeof(xop_vpperm)); p += sizeof(xop_vpperm);
	memcpy(stream + p, xop_vprotb_imm, sizeof(xop_vprotb_imm)); p += sizeof(xop_vprotb_imm);
	memcpy(stream + p, xop_vprotb_vec, sizeof(xop_vprotb_vec)); p += sizeof(xop_vprotb_vec);
	memcpy(stream + p, xop_vpcmov_w1_mem, sizeof(xop_vpcmov_w1_mem)); p += sizeof(xop_vpcmov_w1_mem);

	TASK_CHECK(distorm_decode(BASE_OFFSET, stream, (int)p, Decode64Bits, out, 16, &n)
	            == DECRES_SUCCESS);
	TASK_CHECK(n == 5);
	for (i = 0; i < n; i++) {
		TASK_CHECK(strcmp((const char*)out[i].mnemonic.p, mnemonics[i]) == 0);
		TASK_CHECK(strcmp((const char*)out[i].operands.p, operands_text[i]) == 0);
		TASK_CHECK(out[i].size == sizes[i]);
		/* The hex dump covers exactly the consumed instruction bytes. */
		TASK_CHECK(out[i].instructionHex.length == sizes[i] * 2u);
	}
	return 0;
}

/***************************** continuation ********************************/

/* Record of one decoded instruction for cross-checking chunked decoding. */
struct rec { _OffsetType addr; uint8_t size; uint16_t opcode; };

static int collect(const unsigned char* code, int len, _DecodeType dt,
                   unsigned int capacity, struct rec* out, unsigned int maxOut, unsigned int* count)
{
	_CodeInfo ci;
	unsigned int used = 0, total = 0;
	int pos = 0; /* Bytes of the source stream already consumed. */

	ci.codeOffset = BASE_OFFSET;
	ci.code = code;
	ci.codeLen = len;
	ci.dt = dt;
	ci.features = 0;
	while (pos < len) {
		_DInst di[16];
		unsigned int k;
		_DecodeResult r;
		TASK_CHECK(capacity <= 16);
		/* Keep virtual addresses cumulative across the chunked calls. */
		ci.codeOffset = BASE_OFFSET + (unsigned)pos;
		/* A full small buffer reports MEMORYERR but still makes progress. */
		r = distorm_decompose(&ci, di, capacity, &used);
		TASK_CHECK(r == DECRES_SUCCESS || r == DECRES_MEMORYERR);
		TASK_CHECK(used > 0);
		for (k = 0; k < used; k++) {
			TASK_CHECK(total < maxOut);
			out[total].addr = di[k].addr;
			out[total].size = di[k].size;
			out[total].opcode = di[k].opcode;
			total++;
		}
		/* Track stream position directly; nextOffset alone is per-call. */
		pos = (int)(ci.nextOffset - BASE_OFFSET);
		ci.code = code + pos;
		ci.codeLen = len - pos;
	}
	*count = total;
	return 0;
}

static int continuation_mixed_stream(void)
{
	static unsigned char stream[sizeof(plain_mov) + sizeof(xop_registers) +
	                            sizeof(plain_pop) + sizeof(plain_vex)];
	struct rec once[16], cap1[16], cap2[16];
	unsigned int n1 = 0, n2 = 0, n3 = 0, i;
	unsigned int p = 0;

	memcpy(stream + p, plain_mov, sizeof(plain_mov)); p += sizeof(plain_mov);
	memcpy(stream + p, xop_registers, sizeof(xop_registers)); p += sizeof(xop_registers);
	memcpy(stream + p, plain_pop, sizeof(plain_pop)); p += sizeof(plain_pop);
	memcpy(stream + p, plain_vex, sizeof(plain_vex)); p += sizeof(plain_vex);

	if (collect(stream, (int)p, Decode64Bits, 16, once, 16, &n1)) return 1;
	if (collect(stream, (int)p, Decode64Bits, 1, cap1, 16, &n2)) return 1;
	if (collect(stream, (int)p, Decode64Bits, 2, cap2, 16, &n3)) return 1;

	TASK_CHECK(n1 == 4);
	TASK_CHECK(n2 == n1 && n3 == n1);
	TASK_CHECK(once[0].opcode == I_MOV);
	TASK_CHECK(once[1].opcode == I_VPCMOV);
	TASK_CHECK(once[2].opcode == I_POP);
	TASK_CHECK(once[3].opcode == I_VADDPS);

	for (i = 0; i < n1; i++) {
		TASK_CHECK(cap1[i].addr == once[i].addr);
		TASK_CHECK(cap2[i].addr == once[i].addr);
		TASK_CHECK(cap1[i].size == once[i].size);
		TASK_CHECK(cap2[i].size == once[i].size);
		TASK_CHECK(cap1[i].opcode == once[i].opcode);
		TASK_CHECK(cap2[i].opcode == once[i].opcode);
	}
	/* Exact address and byte accounting across the whole stream. */
	TASK_CHECK(once[0].addr == BASE_OFFSET);
	TASK_CHECK(once[1].addr == BASE_OFFSET + 3);
	TASK_CHECK(once[2].addr == BASE_OFFSET + 9);
	TASK_CHECK(once[3].addr == BASE_OFFSET + 11);
	TASK_CHECK((unsigned)(once[3].addr - BASE_OFFSET) + once[3].size == p);
	return 0;
}

static int continuation_truncation(void)
{
	int cut;

	/* Every byte-wise truncation yields only single-byte DBs, never a half XOP. */
	for (cut = 1; cut < (int)sizeof(xop_registers); cut++) {
		_CodeInfo ci;
		_DInst di[16];
		unsigned int n, j;
		setup_ci(&ci, xop_registers, cut, Decode64Bits);
		TASK_CHECK(distorm_decompose(&ci, di, 16, &n) == DECRES_SUCCESS);
		TASK_CHECK(ci.nextOffset == BASE_OFFSET + (unsigned)cut);
		TASK_CHECK(n == (unsigned)cut);
		for (j = 0; j < n; j++) {
			TASK_CHECK(di[j].flags == FLAG_NOT_DECODABLE);
			TASK_CHECK(di[j].size == 1);
			TASK_CHECK(di[j].opsNo == 0);
		}
	}
	return 0;
}

static int continuation_invalid_does_not_pollute(void)
{
	static unsigned char stream[1 + sizeof(plain_mov)];
	_CodeInfo ci;
	_DInst di[16];
	unsigned int n;

	stream[0] = 0x8f;
	memcpy(stream + 1, plain_mov, sizeof(plain_mov));

	setup_ci(&ci, stream, (int)sizeof(stream), Decode64Bits);
	TASK_CHECK(distorm_decompose(&ci, di, 16, &n) == DECRES_SUCCESS);
	/* First byte is a DB, the following MOV is decoded intact right after it. */
	TASK_CHECK(di[0].flags == FLAG_NOT_DECODABLE);
	TASK_CHECK(di[0].size == 1);
	TASK_CHECK(di[1].opcode == I_MOV);
	TASK_CHECK(di[1].addr == BASE_OFFSET + 1);
	TASK_CHECK(di[1].size == sizeof(plain_mov));
	TASK_CHECK(di[1].ops[0].type == O_REG);
	TASK_CHECK(di[1].ops[0].index == R_RAX);
	TASK_CHECK(di[1].ops[1].type == O_REG);
	TASK_CHECK(di[1].ops[1].index == R_RBX);

	/* An unsupported map/opcode consumes its whole input and emits no XOP. */
	setup_ci(&ci, xop_unknown_opcode, (int)sizeof(xop_unknown_opcode), Decode64Bits);
	TASK_CHECK(distorm_decompose(&ci, di, 16, &n) == DECRES_SUCCESS);
	TASK_CHECK(ci.nextOffset == BASE_OFFSET + sizeof(xop_unknown_opcode));
	{
		unsigned int j, saw_xop = 0;
		for (j = 0; j < n; j++)
			if (di[j].opcode >= I_VPCMOV && di[j].opcode <= I_VPROTQ) saw_xop = 1;
		TASK_CHECK(!saw_xop);
	}
	return 0;
}

/*
 * An XOP instruction that sets extension bits (R/X/B) must not leak those
 * bits into a following ordinary instruction's prefix state.
 */
static int continuation_prefix_state_reset(void)
{
	static unsigned char stream[sizeof(xop_high_sib) + sizeof(plain_pop)];
	_CodeInfo ci;
	_DInst di[16];
	unsigned int n;

	memcpy(stream, xop_high_sib, sizeof(xop_high_sib));
	memcpy(stream + sizeof(xop_high_sib), plain_pop, sizeof(plain_pop));

	setup_ci(&ci, stream, (int)sizeof(stream), Decode64Bits);
	TASK_CHECK(distorm_decompose(&ci, di, 16, &n) == DECRES_SUCCESS);
	TASK_CHECK(n == 2);
	TASK_CHECK(di[0].opcode == I_VPROTB);
	TASK_CHECK(di[1].opcode == I_POP);
	/* No inherited REX.B: POP [RAX], index R_RAX (0), not R8 (8). */
	TASK_CHECK(di[1].ops[0].type == O_SMEM);
	TASK_CHECK(di[1].ops[0].index == R_RAX);
	TASK_CHECK(di[1].size == sizeof(plain_pop));
	TASK_CHECK(ci.nextOffset == BASE_OFFSET + sizeof(stream));
	return 0;
}

const struct task_case task_cases[] = {
	{"routing", "pop_low_map_kept", routing_pop_kept},
	{"routing", "xop_escape_claimed", routing_xop_claimed},
	{"routing", "unsupported_encodings_invalid", routing_unsupported_invalid},
	{"routing", "mode16_keeps_legacy_db", routing_16bit_legacy},

	{"operands", "vpcmov_register_order", operands_vpcmov_registers},
	{"operands", "vpcmov_w0_memory_slot", operands_vpcmov_w0_memory},
	{"operands", "vpcmov_w1_memory_swapped", operands_vpcmov_w1_swaps_memory},
	{"operands", "vpcmov_256_vectors", operands_vpcmov_256},
	{"operands", "vpperm_four_registers", operands_vpperm},
	{"operands", "vprot_imm8_count", operands_vprot_imm_forms},
	{"operands", "vprot_vector_count", operands_vprot_vector_forms},
	{"operands", "high_registers_sib_fields", operands_high_regs_and_sib},
	{"operands", "gs_rip_relative_imm", operands_gs_rip_relative},
	{"operands", "addr_override_and_32bit_w", operands_address_override_and_32bit},
	{"operands", "legacy_text_decode_path", operands_text_decode_path},

	{"continuation", "mixed_stream_chunked", continuation_mixed_stream},
	{"continuation", "bytewise_truncation", continuation_truncation},
	{"continuation", "invalid_then_normal", continuation_invalid_does_not_pollute},
	{"continuation", "prefix_state_reset_between", continuation_prefix_state_reset}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
