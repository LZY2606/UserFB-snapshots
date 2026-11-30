/*
xop_example.c

Small, self-contained C99 example for the AMD XOP support added to diStorm.
It decodes a static byte buffer (never executed) and shows that:
  - the 0x8F escape is split between ordinary POP and XOP instructions,
  - decomposition fills the public _DInst operand model, including a W=1
    memory operand that moves to the correct source slot,
  - distorm_format renders the same instruction as text.

Build from the repository root with the production sources:
  cc -std=c99 -I. -Iinclude examples/xop_example.c src/[all .c files] -o xop_example
*/

#include <stdio.h>
#include <string.h>

#include "../include/distorm.h"

/* VPCMOV W=1: xmm4, xmm2, xmm1, [r8] (memory is the fourth operand). */
static const unsigned char vpcmov_w1_mem[] = {0x8f, 0xc8, 0xe8, 0xa2, 0x20, 0x10};
/* Ordinary POP r/m64: the same first byte 0x8F, low map keeps the POP route. */
static const unsigned char pop_rm[] = {0x8f, 0x00};
/* VPROTB with a real imm8 count: xmm4, xmm2, 0x9. */
static const unsigned char vprotb_imm[] = {0x8f, 0xe8, 0x78, 0xc0, 0xe2, 0x09};

static const char* operand_type_name(unsigned int type)
{
	switch (type) {
		case O_REG: return "O_REG";
		case O_IMM: return "O_IMM";
		case O_SMEM: return "O_SMEM";
		case O_MEM: return "O_MEM";
		case O_DISP: return "O_DISP";
		default: return "other";
	}
}

int main(void)
{
	static unsigned char buffer[sizeof(vpcmov_w1_mem) + sizeof(pop_rm) +
	                            sizeof(vprotb_imm)];
	_CodeInfo ci;
	_DInst instructions[16];
	unsigned int used = 0, i, j, pos = 0;
	int rc = 0;

	memcpy(buffer + pos, vpcmov_w1_mem, sizeof(vpcmov_w1_mem));
	pos += (int)sizeof(vpcmov_w1_mem);
	memcpy(buffer + pos, pop_rm, sizeof(pop_rm));
	pos += (int)sizeof(pop_rm);
	memcpy(buffer + pos, vprotb_imm, sizeof(vprotb_imm));
	pos += (int)sizeof(vprotb_imm);

	memset(&ci, 0, sizeof(ci));
	ci.code = buffer;
	ci.codeLen = pos;
	ci.codeOffset = 0x1000;
	ci.dt = Decode64Bits;

	if (distorm_decompose(&ci, instructions, 16, &used) != DECRES_SUCCESS) {
		printf("decompose failed\n");
		return 1;
	}

	printf("decoded %u instructions from %u bytes\n\n", used, (unsigned)pos);
	for (i = 0; i < used; i++) {
		_DecodedInst text;
		const _DInst* d = &instructions[i];

		distorm_format(&ci, d, &text);
		printf("addr=0x%04llx size=%u text: %s %s\n",
		       (unsigned long long)d->addr, d->size,
		       text.mnemonic.p, text.operands.p);

		for (j = 0; j < d->opsNo; j++) {
			printf("  operand %u: %s index=%u size=%u\n",
			       j, operand_type_name(d->ops[j].type),
			       d->ops[j].index, d->ops[j].size);
		}
		if (d->opsNo && d->ops[d->opsNo - 1].type == O_IMM)
			printf("  immediate value: 0x%x\n", (unsigned)d->imm.byte);
		printf("\n");
	}

	/* The whole buffer must have been consumed. */
	if (ci.nextOffset != ci.codeOffset + pos) rc = 1;
	return rc;
}
