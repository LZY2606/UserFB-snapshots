/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Offline SFI validation test cases.

  Groups:
    windows   - data window proofs (masking, access widths, displacement, partial writes)
    entries   - bundle roots, branches, loops and indirect-jump targets
    registers - per-register bit masks, pointer identity and reserved registers

  This file provides only the registered test cases; the driver in task_support/driver.c owns
  main().

***************************************************************************************************/

#include "../task_support/check.h"

#include <Zydis/Zydis.h>
#include <string.h>

/* ============================================================================================== */
/* Helpers                                                                                        */
/* ============================================================================================== */

#define SFI_LEN     32u
#define SFI_LEN_2   64u

/**
 * Fills a code buffer with NOPs and plants a self-jump in its final two bytes, so ordinary
 * control flow never falls past the last byte.
 */
static void sfi_seal(ZyanU8* code, ZyanUSize length)
{
    memset(code, 0x90, length);
    code[length - 2u] = 0xEB;
    code[length - 1u] = 0xFE;
}

static int sfi_validate(const ZyanU8* code, ZyanUSize length, ZyanU64 data_size,
    ZydisSfiReport** out)
{
    ZydisSfiReport* report = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSfiValidate(code, length, data_size, &report)));
    TASK_CHECK(report != ZYAN_NULL);
    *out = report;
    return 0;
}

static int sfi_expect_safe(const ZyanU8* code, ZyanUSize length, ZyanU64 data_size)
{
    ZydisSfiReport* report = ZYAN_NULL;
    TASK_CHECK(sfi_validate(code, length, data_size, &report) == 0);
    TASK_CHECK(report->safe == ZYAN_TRUE);
    TASK_CHECK(report->reason == ZYDIS_SFI_SAFE);
    TASK_CHECK(report->offset == 0u);
    ZydisSfiFree(report);
    return 0;
}

static int sfi_expect_fail(const ZyanU8* code, ZyanUSize length, ZyanU64 data_size,
    ZydisSfiReason reason, ZyanUSize offset)
{
    ZydisSfiReport* report = ZYAN_NULL;
    TASK_CHECK(sfi_validate(code, length, data_size, &report) == 0);
    TASK_CHECK(report->safe == ZYAN_FALSE);
    TASK_CHECK(report->reason == reason);
    TASK_CHECK(report->offset == offset);
    ZydisSfiFree(report);
    return 0;
}

/* ============================================================================================== */
/* windows group                                                                                  */
/* ============================================================================================== */

/* A proven-zero index and an in-window store and load are accepted. */
static int windows_safe_load_store(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x49; code[3] = 0x8B; code[4] = 0x07;                 // mov rax, [r15]
    code[5] = 0x41; code[6] = 0x89; code[7] = 0x47; code[8] = 0x18; // mov [r15+24], eax
    sfi_expect_safe(code, SFI_LEN, 32u);
    return 0;
}

/* A 4-byte store at displacement 29 reaches byte 32 of a 32-byte window. */
static int windows_store_overrun(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;
    code[2] = 0x41; code[3] = 0x89; code[4] = 0x47; code[5] = 0x1D; // mov [r15+29], eax
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 2u);
    return 0;
}

/* The AND mask bounds the index; window size decides whether mask + width fit. */
static int windows_and_mask(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x48; code[1] = 0x25; code[2] = 0x1F;
    code[3] = 0x00; code[4] = 0x00; code[5] = 0x00;                 // and rax, 0x1f
    code[6] = 0x49; code[7] = 0x8B; code[8] = 0x04; code[9] = 0x07; // mov rax, [r15+rax]
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 6u);
    sfi_expect_safe(code, SFI_LEN, 64u);
    return 0;
}

/* Clearing the upper 32 bits does not prove a 32-bit value fits a smaller data window. */
static int windows_eax_clear_high(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0xB8; code[1] = 0xFF; code[2] = 0xFF;
    code[3] = 0xFF; code[4] = 0xFF;                                 // mov eax, 0xffffffff
    code[5] = 0x49; code[6] = 0x8B; code[7] = 0x04; code[8] = 0x07; // mov rax, [r15+rax]
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 5u);
    sfi_expect_fail(code, SFI_LEN, 1073741824u, ZYDIS_SFI_DATA_WINDOW, 5u);
    return 0;
}

/* An AH write only changes bits 8..15 and leaves the surrounding bits unconstrained. */
static int windows_ah_overwrite(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0xB4; code[3] = 0x01;             // mov ah, 1
    code[4] = 0x49; code[5] = 0x8B; code[6] = 0x04; code[7] = 0x07; // mov rax, [r15+rax]
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 4u);
    return 0;
}

/* The memory operand width, not the destination width, bounds the access. */
static int windows_movzx_width(void)
{
    ZyanU8 byte_code[SFI_LEN];
    sfi_seal(byte_code, SFI_LEN);
    byte_code[0] = 0x48; byte_code[1] = 0x25; byte_code[2] = 0x1F;
    byte_code[3] = 0x00; byte_code[4] = 0x00; byte_code[5] = 0x00;  // and rax, 0x1f
    byte_code[6] = 0x41; byte_code[7] = 0x0F; byte_code[8] = 0xB6;
    byte_code[9] = 0x04; byte_code[10] = 0x07;                      // movzx eax, byte [r15+rax]
    sfi_expect_safe(byte_code, SFI_LEN, 32u);                        // 31 + 1 == 32

    ZyanU8 word_code[SFI_LEN];
    sfi_seal(word_code, SFI_LEN);
    memcpy(word_code, byte_code, 11u);
    word_code[8] = 0xB7;                                            // movzx eax, word [...]
    sfi_expect_fail(word_code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 6u); // 31 + 2 > 32
    return 0;
}

/* Facts proven in one bundle do not survive an external-entry merge at the next bundle root. */
static int windows_bundle_root_reset(void)
{
    ZyanU8 code[SFI_LEN_2];
    sfi_seal(code, SFI_LEN_2);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[32] = 0x49; code[33] = 0x8B;
    code[34] = 0x04; code[35] = 0x07;            // mov rax, [r15+rax]
    sfi_expect_fail(code, SFI_LEN_2, 64u, ZYDIS_SFI_DATA_WINDOW, 32u);
    return 0;
}

/* A displacement equal to the window size can never be in bounds, even with no index. */
static int windows_huge_displacement(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x49; code[1] = 0x8B; code[2] = 0x87;
    code[3] = 0x00; code[4] = 0x00; code[5] = 0x00; code[6] = 0x40; // mov rax, [r15+0x40000000]
    sfi_expect_fail(code, SFI_LEN, 1073741824u, ZYDIS_SFI_DATA_WINDOW, 0u);
    return 0;
}

/* ============================================================================================== */
/* entries group                                                                                  */
/* ============================================================================================== */

/* A self-built, aligned code pointer drives a safe indirect jump. */
static int entries_safe_indirect(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x49; code[3] = 0x8D; code[4] = 0x04; code[5] = 0x06; // lea rax, [r14+rax]
    code[6] = 0xFF; code[7] = 0xE0;             // jmp rax
    sfi_expect_safe(code, SFI_LEN, 32u);
    return 0;
}

/* A direct jump that skips the masking instruction reaches the load with an unknown index. */
static int entries_direct_skip_mask(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0xEB; code[1] = 0x06;             // jmp 8
    code[2] = 0x48; code[3] = 0x25; code[4] = 0x1F;
    code[5] = 0x00; code[6] = 0x00; code[7] = 0x00;                 // and rax, 0x1f
    code[8] = 0x49; code[9] = 0x8B; code[10] = 0x04; code[11] = 0x07; // mov rax, [r15+rax]
    sfi_expect_fail(code, SFI_LEN, 64u, ZYDIS_SFI_DATA_WINDOW, 8u);
    return 0;
}

/* A conditional branch keeps both edges; when both paths mask before the load it is safe. */
static int entries_jcc_both_edges(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x74; code[1] = 0x02;             // jz 4
    code[2] = 0x31; code[3] = 0xC0;             // xor eax, eax
    code[4] = 0x49; code[5] = 0x8B; code[6] = 0x07; // mov rax, [r15]
    sfi_expect_safe(code, SFI_LEN, 32u);
    return 0;
}

/* When the taken edge skips the mask, the join loses the proven zero bits. */
static int entries_jcc_join_unknown(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x74; code[1] = 0x06;             // jz 8
    code[2] = 0x48; code[3] = 0x25; code[4] = 0x1F;
    code[5] = 0x00; code[6] = 0x00; code[7] = 0x00;                 // and rax, 0x1f
    code[8] = 0x49; code[9] = 0x8B; code[10] = 0x04; code[11] = 0x07;
    sfi_expect_fail(code, SFI_LEN, 64u, ZYDIS_SFI_DATA_WINDOW, 8u);
    return 0;
}

/* The loop back-edge is analyzed to a fixed point; a too-narrow window still fails. */
static int entries_loop_invalidation(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x49; code[3] = 0x8B; code[4] = 0x04; code[5] = 0x07; // mov rax, [r15+rax]
    code[6] = 0x48; code[7] = 0x25; code[8] = 0x1F;
    code[9] = 0x00; code[10] = 0x00; code[11] = 0x00;               // and rax, 0x1f
    code[12] = 0xEB; code[13] = 0xF4;            // jmp 2 (back edge)
    sfi_expect_safe(code, SFI_LEN, 64u);
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 2u);
    return 0;
}

/* Falling through the last byte is a boundary error. */
static int entries_fall_off_end(void)
{
    ZyanU8 code[SFI_LEN];
    memset(code, 0x90, sizeof(code));
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_BOUNDARY, 31u);
    return 0;
}

/* A direct branch target outside the code range is a boundary error. */
static int entries_branch_out_of_range(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0xEB; code[1] = 0x20;             // jmp +32 -> offset 34
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_BOUNDARY, 0u);
    return 0;
}

/* A plain integer, even with a proven value, is not an indirect-jump target. */
static int entries_scalar_indirect(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0xFF; code[3] = 0xE0;             // jmp rax
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_INDIRECT_TARGET, 2u);
    return 0;
}

/* A narrow write strips code-pointer identity even though it writes zero. */
static int entries_narrow_identity_loss(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x49; code[3] = 0x8D; code[4] = 0x04; code[5] = 0x06; // lea rax, [r14+rax]
    code[6] = 0xB0; code[7] = 0x00;             // mov al, 0
    code[8] = 0xFF; code[9] = 0xE0;             // jmp rax
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_INDIRECT_TARGET, 8u);
    return 0;
}

/* Every bundle start is a root; a mask built inside the bundle still proves the jump. */
static int entries_second_bundle_root(void)
{
    ZyanU8 code[SFI_LEN_2];
    sfi_seal(code, SFI_LEN_2);
    code[32] = 0x31; code[33] = 0xC0;           // xor eax, eax
    code[34] = 0x49; code[35] = 0x8D;
    code[36] = 0x04; code[37] = 0x06;            // lea rax, [r14+rax]
    code[38] = 0xFF; code[39] = 0xE0;            // jmp rax
    sfi_expect_safe(code, SFI_LEN_2, 32u);
    return 0;
}

/* ============================================================================================== */
/* registers group                                                                                */
/* ============================================================================================== */

/* A 64-bit self XOR yields zero; an 8-bit self XOR leaves the other bits unknown. */
static int registers_self_xor(void)
{
    ZyanU8 full[SFI_LEN];
    sfi_seal(full, SFI_LEN);
    full[0] = 0x48; full[1] = 0x31; full[2] = 0xC0; // xor rax, rax
    full[3] = 0x49; full[4] = 0x8B;
    full[5] = 0x04; full[6] = 0x07;                  // mov rax, [r15+rax]
    sfi_expect_safe(full, SFI_LEN, 64u);

    ZyanU8 partial[SFI_LEN];
    sfi_seal(partial, SFI_LEN);
    partial[0] = 0x30; partial[1] = 0xC0;           // xor al, al
    partial[2] = 0x49; partial[3] = 0x8B;
    partial[4] = 0x04; partial[5] = 0x07;
    sfi_expect_fail(partial, SFI_LEN, 64u, ZYDIS_SFI_DATA_WINDOW, 2u);
    return 0;
}

/* ADD and SUB conservatively discard known zero bits, even for immediate zero. */
static int registers_add_discards(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x83; code[3] = 0xC0; code[4] = 0x00; // add eax, 0
    code[5] = 0x49; code[6] = 0x8B; code[7] = 0x04; code[8] = 0x07;
    sfi_expect_fail(code, SFI_LEN, 64u, ZYDIS_SFI_DATA_WINDOW, 5u);
    return 0;
}

/* A non-self XOR makes the written slice unknown. */
static int registers_nonself_xor(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;             // xor eax, eax
    code[2] = 0x31; code[3] = 0xD8;             // xor eax, ebx
    code[4] = 0x49; code[5] = 0x8B; code[6] = 0x04; code[7] = 0x07;
    sfi_expect_fail(code, SFI_LEN, 64u, ZYDIS_SFI_DATA_WINDOW, 4u);
    return 0;
}

/* A full 64-bit MOV is the only operation that preserves code-pointer identity. */
static int registers_mov_keeps_identity(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x31; code[1] = 0xC0;
    code[2] = 0x49; code[3] = 0x8D; code[4] = 0x04; code[5] = 0x06; // lea rax, [r14+rax]
    code[6] = 0x48; code[7] = 0x89; code[8] = 0xC3; // mov rbx, rax
    code[9] = 0xFF; code[10] = 0xE3;            // jmp rbx
    sfi_expect_safe(code, SFI_LEN, 32u);
    return 0;
}

/* R14/R15 and every alias are read-only. */
static int registers_reserved_writes(void)
{
    ZyanU8 r14[SFI_LEN];
    sfi_seal(r14, SFI_LEN);
    r14[0] = 0x41; r14[1] = 0x89; r14[2] = 0xC6; // mov r14, rax
    sfi_expect_fail(r14, SFI_LEN, 32u, ZYDIS_SFI_RESERVED_WRITE, 0u);

    ZyanU8 r15d[SFI_LEN];
    sfi_seal(r15d, SFI_LEN);
    r15d[0] = 0x45; r15d[1] = 0x31; r15d[2] = 0xFF; // xor r15d, r15d
    sfi_expect_fail(r15d, SFI_LEN, 32u, ZYDIS_SFI_RESERVED_WRITE, 0u);

    ZyanU8 r14b[SFI_LEN];
    sfi_seal(r14b, SFI_LEN);
    r14b[0] = 0x41; r14b[1] = 0xB6; r14b[2] = 0x00; // mov r14b, 0
    sfi_expect_fail(r14b, SFI_LEN, 32u, ZYDIS_SFI_RESERVED_WRITE, 0u);
    return 0;
}

/* Reading a trusted base through an ordinary MOV yields an unknown scalar. */
static int registers_read_base_unknown(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x4C; code[1] = 0x89; code[2] = 0xF8; // mov rax, r15
    code[3] = 0x49; code[4] = 0x8B; code[5] = 0x04; code[6] = 0x07;
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 3u);
    return 0;
}

/* Unsupported mnemonics and forms are rejected rather than treated as safe. */
static int registers_unsupported_forms(void)
{
    ZyanU8 ret_code[SFI_LEN];
    sfi_seal(ret_code, SFI_LEN);
    ret_code[0] = 0xC3;                        // ret
    sfi_expect_fail(ret_code, SFI_LEN, 32u, ZYDIS_SFI_UNSUPPORTED, 0u);

    ZyanU8 seg_code[SFI_LEN];
    sfi_seal(seg_code, SFI_LEN);
    seg_code[0] = 0x64; seg_code[1] = 0x90;    // fs nop
    sfi_expect_fail(seg_code, SFI_LEN, 32u, ZYDIS_SFI_UNSUPPORTED, 0u);

    ZyanU8 base_code[SFI_LEN];
    sfi_seal(base_code, SFI_LEN);
    base_code[0] = 0x48; base_code[1] = 0x8B; base_code[2] = 0x03; // mov rax, [rbx]
    sfi_expect_fail(base_code, SFI_LEN, 32u, ZYDIS_SFI_UNSUPPORTED, 0u);
    return 0;
}

/* Undecodable bytes are reported as decode errors with no false safety. */
static int registers_decode_error(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0xC7;                            // truncated ModRM instruction
    ZydisSfiReport* report = ZYAN_NULL;
    TASK_CHECK(sfi_validate(code, SFI_LEN, 32u, &report) == 0);
    TASK_CHECK(report->safe == ZYAN_FALSE);
    TASK_CHECK(report->reason == ZYDIS_SFI_DECODE);
    TASK_CHECK(report->offset == 0u);
    TASK_CHECK(report->instruction_count == 0u);
    ZydisSfiFree(report);
    return 0;
}

/* MOVZX zeroes the upper destination bits; the narrow mask bounds a later byte load. */
static int registers_movzx_zero_extend(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    code[0] = 0x0F; code[1] = 0xB6; code[2] = 0xC0; // movzx eax, al
    code[3] = 0x41; code[4] = 0x8A; code[5] = 0x04; code[6] = 0x07; // mov al, [r15+rax]
    sfi_expect_safe(code, SFI_LEN, 256u);
    sfi_expect_fail(code, SFI_LEN, 32u, ZYDIS_SFI_DATA_WINDOW, 3u);
    return 0;
}

/* Invalid arguments never produce a report. */
static int registers_invalid_arguments(void)
{
    ZyanU8 code[SFI_LEN];
    sfi_seal(code, SFI_LEN);
    ZydisSfiReport* report = (ZydisSfiReport*)1;
    TASK_CHECK(ZydisSfiValidate(ZYAN_NULL, SFI_LEN, 32u, &report) ==
        ZYAN_STATUS_INVALID_ARGUMENT);
    TASK_CHECK(report == ZYAN_NULL);
    report = (ZydisSfiReport*)1;
    TASK_CHECK(ZydisSfiValidate(code, 33u, 32u, &report) ==
        ZYAN_STATUS_INVALID_ARGUMENT);
    TASK_CHECK(report == ZYAN_NULL);
    TASK_CHECK(ZydisSfiValidate(code, SFI_LEN, 33u, &report) ==
        ZYAN_STATUS_INVALID_ARGUMENT);
    TASK_CHECK(report == ZYAN_NULL);
    ZydisSfiFree(ZYAN_NULL);
    return 0;
}

/* ============================================================================================== */
/* Registration                                                                                   */
/* ============================================================================================== */

const struct task_case task_cases[] =
{
    { "windows",   "safe_load_store",        windows_safe_load_store      },
    { "windows",   "store_overrun",          windows_store_overrun        },
    { "windows",   "and_mask",               windows_and_mask             },
    { "windows",   "eax_clear_high",         windows_eax_clear_high       },
    { "windows",   "ah_overwrite",           windows_ah_overwrite         },
    { "windows",   "movzx_width",            windows_movzx_width          },
    { "windows",   "bundle_root_reset",      windows_bundle_root_reset    },
    { "windows",   "huge_displacement",      windows_huge_displacement    },

    { "entries",   "safe_indirect",          entries_safe_indirect        },
    { "entries",   "direct_skip_mask",       entries_direct_skip_mask     },
    { "entries",   "jcc_both_edges",         entries_jcc_both_edges       },
    { "entries",   "jcc_join_unknown",       entries_jcc_join_unknown     },
    { "entries",   "loop_invalidation",      entries_loop_invalidation    },
    { "entries",   "fall_off_end",           entries_fall_off_end         },
    { "entries",   "branch_out_of_range",    entries_branch_out_of_range  },
    { "entries",   "scalar_indirect",        entries_scalar_indirect      },
    { "entries",   "narrow_identity_loss",   entries_narrow_identity_loss },
    { "entries",   "second_bundle_root",     entries_second_bundle_root   },

    { "registers", "self_xor",               registers_self_xor           },
    { "registers", "add_discards",           registers_add_discards       },
    { "registers", "nonself_xor",            registers_nonself_xor        },
    { "registers", "mov_keeps_identity",     registers_mov_keeps_identity },
    { "registers", "reserved_writes",        registers_reserved_writes    },
    { "registers", "read_base_unknown",      registers_read_base_unknown  },
    { "registers", "unsupported_forms",      registers_unsupported_forms  },
    { "registers", "decode_error",           registers_decode_error       },
    { "registers", "movzx_zero_extend",      registers_movzx_zero_extend  },
    { "registers", "invalid_arguments",      registers_invalid_arguments  },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
