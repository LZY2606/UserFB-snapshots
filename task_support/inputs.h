#ifndef TASK_INPUTS_H
#define TASK_INPUTS_H
/* Handwritten static byte arrays; data only, never executed.
   XOP example agrees with LLVM test/MC/X86/xop-att.s VPCMOV example.
   Intel operand order: xmm4, xmm3, xmm2, xmm1. */
static const unsigned char xop_registers[]={0x8f,0xe8,0x60,0xa2,0xe2,0x10};
static const unsigned char plain_mov[]={0x48,0x89,0xd8};
static const unsigned char plain_pop[]={0x8f,0x00};
static const unsigned char plain_vex[]={0xc5,0xe8,0x58,0xcb};

/* Additional XOP contract material, verified against assembler output. */

/* VPCMOV W=0, ModRM source is memory: xmm4, xmm3, [rdi], xmm1. */
static const unsigned char xop_vpcmov_w0_mem[]={0x8f,0xe8,0x60,0xa2,0x27,0x10};
/* VPCMOV W=1, ModRM source moves to slot 3: xmm4, xmm2, xmm1, [r8]. */
static const unsigned char xop_vpcmov_w1_mem[]={0x8f,0xc8,0xe8,0xa2,0x20,0x10};
/* VPCMOV W=1 all registers: xmm4, xmm1(vvvv), xmm3(tail), xmm2(modrm). */
static const unsigned char xop_vpcmov_w1_regs[]={0x8f,0xe8,0xf0,0xa2,0xe2,0x30};
/* VPCMOV 256 bit: ymm4, ymm3, ymm2, ymm1. */
static const unsigned char xop_vpcmov_256[]={0x8f,0xe8,0x64,0xa2,0xe2,0x10};
/* VPCMOV 256 bit W=1 memory: ymm4, ymm2, ymm1, [r8]. */
static const unsigned char xop_vpcmov_256_w1_mem[]={0x8f,0xc8,0xec,0xa2,0x20,0x10};
/* VPPERM: xmm4, xmm3, xmm2, xmm1. */
static const unsigned char xop_vpperm[]={0x8f,0xe8,0x60,0xa3,0xe2,0x10};
/* VPPERM W=1 all registers: xmm4, xmm3, xmm1(tail), xmm2(modrm). */
static const unsigned char xop_vpperm_w1_regs[]={0x8f,0xe8,0xe0,0xa3,0xe2,0x10};
/* VPPERM W=1 memory: xmm11, xmm10, xmm9(tail), [rax+0x40](modrm). */
static const unsigned char xop_vpperm_w1_mem[]={0x8f,0x68,0xa8,0xa3,0x58,0x40,0x90};

/* VPROT imm8 forms (map 8, opcodes C0..C3), count 9 kept as a real imm8. */
static const unsigned char xop_vprotb_imm[]={0x8f,0xe8,0x78,0xc0,0xe2,0x09};
static const unsigned char xop_vprotw_imm[]={0x8f,0xe8,0x78,0xc1,0xe2,0x09};
static const unsigned char xop_vprotd_imm[]={0x8f,0xe8,0x78,0xc2,0xe2,0x09};
static const unsigned char xop_vprotq_imm[]={0x8f,0xe8,0x78,0xc3,0xe2,0x09};
/* VPROT vector count forms (map 9, opcodes 90..93), count in VVVV (xmm1). */
static const unsigned char xop_vprotb_vec[]={0x8f,0xe9,0x70,0x90,0xe2};
static const unsigned char xop_vprotw_vec[]={0x8f,0xe9,0x70,0x91,0xe2};
static const unsigned char xop_vprotd_vec[]={0x8f,0xe9,0x70,0x92,0xe2};
static const unsigned char xop_vprotq_vec[]={0x8f,0xe9,0x70,0x93,0xe2};

/* VPROTB vector with high registers and SIB: xmm14, [r12+r13*4], xmm15. */
static const unsigned char xop_high_sib[]={0x8f,0x09,0x00,0x90,0x34,0xac};
/* VPROTD imm8, GS segment override and RIP relative, count 7. */
static const unsigned char xop_gs_rip_imm[]={0x65,0x8f,0xe8,0x78,0xc2,0x2d,0x00,0x00,0x00,0x00,0x07};
/* VPCMOV with 0x67 address-size override in 64 bit mode: xmm0, xmm3, [edi], xmm1. */
static const unsigned char xop_addr32_override[]={0x67,0x8f,0xe8,0x60,0xa2,0x07,0x10};
/* Same instruction in native 32 bit decoding mode. */
static const unsigned char xop_32bit_w1_mem[]={0x8f,0xc8,0xe8,0xa2,0x20,0x10};

/* Invalid / unsupported material. */
static const unsigned char xop_unknown_opcode[]={0x8f,0xe8,0x60,0xa4,0xe2,0x10};
static const unsigned char xop_bad_map10[]={0x8f,0xea,0x60,0xa2,0xe2,0x10};
static const unsigned char xop_vperm_256[]={0x8f,0xe8,0x64,0xa3,0xe2,0x10};
/* Immediate VPROT with W=1 (b2=0xf0): reserved, must stay invalid. */
static const unsigned char xop_vprot_imm_w1[]={0x8f,0xe8,0xf0,0xc0,0xe2,0x09};
/* Immediate VPROT with a non-zero VVVV field (b2=0x70): likewise reserved. */
static const unsigned char xop_vprot_imm_bad_vvvv[]={0x8f,0xe8,0x70,0xc0,0xe2,0x09};
/* POP r/m with ModRM mod=11: pop rax, shares the 0x8F escape byte. */
static const unsigned char plain_pop_reg[]={0x8f,0xc0};
#endif
