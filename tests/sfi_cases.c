/*
 * tests/sfi_cases.c - TASK_CHECK-registered SFI validator cases.
 *
 * This file defines the `task_cases` table consumed by task_support/driver.c (which
 * provides main). It exercises the public ZydisSfi C ABI with hand-built x86-64
 * byte windows and checks exact verdicts, reasons and first offending offsets.
 *
 * The three groups are:
 *   windows   - argument validation and the data-window proof
 *   entries   - linear decode, bundle/branch boundaries and bundle-root entries
 *   registers - the abstract register-mask/identity rules and indirect targets
 */

#include "task_support/check.h"

#include <Zydis/Sfi.h>

#include <stdint.h>
#include <string.h>

/* ============================================================================================== */
/* Tiny code builder                                                                              */
/* ============================================================================================== */

typedef struct
{
    unsigned char* data;
    size_t length;
    size_t capacity;
} CodeBuilder;

static void cb_init(CodeBuilder* cb, unsigned char* storage, size_t capacity)
{
    cb->data = storage;
    cb->length = 0;
    cb->capacity = capacity;
}

static void cb_byte(CodeBuilder* cb, unsigned char value)
{
    if (cb->length < cb->capacity)
    {
        cb->data[cb->length] = value;
    }
    ++cb->length;
}

static void cb_raw(CodeBuilder* cb, const unsigned char* bytes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        cb_byte(cb, bytes[i]);
    }
}

static void cb_i32_le(CodeBuilder* cb, int32_t value)
{
    cb_byte(cb, (unsigned char)(value & 0xFF));
    cb_byte(cb, (unsigned char)((uint32_t)value >> 8) & 0xFF);
    cb_byte(cb, (unsigned char)((uint32_t)value >> 16) & 0xFF);
    cb_byte(cb, (unsigned char)((uint32_t)value >> 24) & 0xFF);
}

/* Emit a near direct JMP (E9) to an absolute offset. */
static void cb_jmp32(CodeBuilder* cb, size_t target)
{
    size_t opcode_offset = cb->length;
    cb_byte(cb, 0xE9);
    cb_i32_le(cb, (int32_t)(target - (opcode_offset + 5u)));
}

/* Emit a short conditional Jcc (opcode in 0x70..0x7F) to an absolute offset. */
static void cb_jcc8(CodeBuilder* cb, unsigned char opcode, size_t target)
{
    size_t opcode_offset = cb->length;
    cb_byte(cb, opcode);
    cb_byte(cb, (unsigned char)(int8_t)(target - (opcode_offset + 2u)));
}

static void cb_nops(CodeBuilder* cb, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        cb_byte(cb, 0x90);
    }
}

/* Pad with NOPs up to total-5 and append a terminal direct JMP back to offset 0. */
static void cb_finish_loop0(CodeBuilder* cb, size_t total)
{
    while (cb->length < total - 5u)
    {
        cb_nops(cb, 1);
    }
    cb_jmp32(cb, 0);
}

/* ============================================================================================== */
/* Verification helpers                                                                           */
/* ============================================================================================== */

static int expect_report(const unsigned char* code, size_t length, ZyanU64 data_size,
    ZydisSfiReason reason, ZyanUSize offset, ZyanUSize instruction_count)
{
    ZydisSfiReport* report = NULL;
    ZyanStatus status = ZydisSfiValidate(code, (ZyanUSize)length, data_size, &report);
    TASK_CHECK(ZYAN_SUCCESS(status));
    TASK_CHECK(report != NULL);
    TASK_CHECK(report->reason == reason);
    TASK_CHECK(report->offset == offset);
    TASK_CHECK(report->instruction_count == instruction_count);
    TASK_CHECK(report->safe == (reason == ZYDIS_SFI_SAFE ? ZYAN_TRUE : ZYAN_FALSE));
    if (reason == ZYDIS_SFI_SAFE)
    {
        TASK_CHECK(report->offset == 0);
    }
    ZydisSfiFree(report);
    return 0;
}

static int expect_invalid_argument(const unsigned char* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport** report)
{
    ZyanStatus status = ZydisSfiValidate(code, length, data_size, report);
    TASK_CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    TASK_CHECK(*report == NULL);
    return 0;
}

/* ============================================================================================== */
/* Group: windows                                                                                 */
/* ============================================================================================== */

static int case_windows_arg_validation(void)
{
    static unsigned char big_code[65536];
    unsigned char code32[32];
    unsigned char code64[64];
    ZydisSfiReport* report = (ZydisSfiReport*)0xDEADBEEF;
    memset(code32, 0x90, sizeof(code32));
    memset(code64, 0x90, sizeof(code64));
    memset(big_code, 0x90, sizeof(big_code));

    /* Accepted boundary sizes return SUCCESS with an owned report. */
    TASK_CHECK(ZYAN_SUCCESS(ZydisSfiValidate(code32, 32, 32, &report)));
    TASK_CHECK(report != NULL);
    ZydisSfiFree(report);
    report = NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSfiValidate(code64, 64, 1073741824ULL, &report)));
    TASK_CHECK(report != NULL);
    ZydisSfiFree(report);
    report = NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSfiValidate(big_code, 65536, 1024, &report)));
    TASK_CHECK(report != NULL);
    ZydisSfiFree(report);
    report = NULL;

    /* Null code with a supplied output pointer. */
    TASK_CHECK(expect_invalid_argument(NULL, 32, 32, &report) == 0);

    /* Invalid code lengths: below minimum, non-power-of-two, above maximum. */
    TASK_CHECK(expect_invalid_argument(code32, 0, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 16, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 31, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 33, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 100, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 65535, 32, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 65537, 32, &report) == 0);

    /* Invalid data window sizes. */
    TASK_CHECK(expect_invalid_argument(code32, 32, 1, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 32, 31, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 32, 33, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 32, 1000, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 32, 1073741825ULL, &report) == 0);
    TASK_CHECK(expect_invalid_argument(code32, 32, 2147483648ULL, &report) == 0);

    /* A null output pointer is itself an invalid argument. */
    TASK_CHECK(ZydisSfiValidate(code32, 32, 32, NULL) == ZYAN_STATUS_INVALID_ARGUMENT);

    /* Free accepts null and repeated use is not required to be safe beyond that. */
    ZydisSfiFree(NULL);
    return 0;
}

/*
 * Safe sequence: AND-style mask via MOV EAX, immediate 0x1F0; a 4-byte MOV load
 * from [R15+RAX] reaches 0x1F4 <= 4096.
 */
static int case_windows_safe_mask_within(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0xF0, 0x01, 0x00, 0x00}, 5);
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 21);
}

/*
 * Exact-window proofs: M=0 with a 4-byte access at disp 0 in a 32-byte window
 * (4 <= 32), and M=0 with disp 28 plus a 4-byte access (28+4 == 32).
 */
static int case_windows_exact_edge(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x31, 0xC0}, 2);                 /* XOR EAX,EAX */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x04, 0x07}, 4);   /* MOV EAX,[R15+RAX] */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 32, ZYDIS_SFI_SAFE, 0, 24) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x31, 0xC0}, 2);                 /* XOR EAX,EAX */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x4C, 0x07, 0x1C}, 5); /* MOV ECX,[R15+RAX+28] */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 32, ZYDIS_SFI_SAFE, 0, 23);
}

/* The basic out-of-window proof: mask 0x1000 plus a 4-byte access exceeds 4096. */
static int case_windows_over_data_window(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0x00, 0x10, 0x00, 0x00}, 5);
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 5, 21);
}

/*
 * MOVZX proof must use the real memory access width (1 byte here), not the wider
 * destination width: mask 0x1F0 + 1 stays inside 4096.
 */
static int case_windows_movzx_uses_memory_width(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x25, 0xF0, 0x01, 0x00, 0x00}, 5); /* AND EAX,0x1F0 */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x0F, 0xB6, 0x0C, 0x07}, 5); /* MOVZX ECX,BYTE [R15+RAX] */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 20);
}

/* A 64-bit store with a proven small mask is accepted. */
static int case_windows_safe_qword_store(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x31, 0xC0}, 2);                  /* XOR EAX,EAX */
    cb_raw(&cb, (const unsigned char[]){0x49, 0x89, 0x14, 0x07}, 4);    /* MOV [R15+RAX],RDX */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 32, ZYDIS_SFI_SAFE, 0, 24);
}

/* ============================================================================================== */
/* Group: entries                                                                                  */
/* ============================================================================================== */

/* Thirty NOPs followed by an undecodable 0F FF pair: DECODE at offset 30. */
static int case_entries_decode_failure(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_nops(&cb, 30);
    cb_raw(&cb, (const unsigned char[]){0x0F, 0xFF}, 2);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DECODE, 30, 30);
}

/*
 * 28 NOPs then a 5-byte MOV at offset 28 whose last byte is at offset 32: it
 * crosses the 32-byte bundle boundary -> BOUNDARY at offset 28.
 */
static int case_entries_bundle_crossing(void)
{
    unsigned char storage[128];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_nops(&cb, 28);
    cb_raw(&cb, (const unsigned char[]){0xB8, 0xF0, 0x01, 0x00, 0x00}, 5); /* offset 28..32 */
    cb_nops(&cb, 31);                                                       /* offsets 33..63 */
    TASK_CHECK(cb.length == 64);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_BOUNDARY, 28, 60);
}

/* A direct JMP whose target lands in the middle of the following instruction. */
static int case_entries_bad_direct_target(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_jmp32(&cb, 7);                                      /* offset 0, target 7 */
    cb_raw(&cb, (const unsigned char[]){0x25, 0xF0, 0x01, 0x00, 0x00}, 5); /* offset 5..9 */
    cb_nops(&cb, 22);                                       /* offset 10..31 */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_BOUNDARY, 0, 24);
}

/* Thirty-two NOPs: the last instruction falls through past the end. */
static int case_entries_fallthrough_end(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_nops(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_BOUNDARY, 31, 32);
}

/*
 * Offset 32 is a bundle root whose first instruction is a memory load. The external
 * root state makes the index unknown, so the access is rejected at offset 32 even
 * though offset 0 contains only NOPs.
 */
static int case_entries_bundle_root_is_entry(void)
{
    unsigned char storage[128];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_nops(&cb, 32);                                      /* offsets 0..31 */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4); /* offset 32 root load */
    cb_nops(&cb, 23);                                       /* offsets 36..58 */
    cb_jmp32(&cb, 0);                                       /* offset 59 terminal */
    TASK_CHECK(cb.length == 64);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 32, 57);
}

/*
 * Cross-block mask inheritance (safe): a mask formed in bundle 0 is carried by a
 * direct JMP to offset 40 (a non-root instruction inside bundle 1), while the bundle
 * root at offset 32 is sealed with its own unconditional JMP to offset 0 and the
 * NOP chain at 37..39 is unreachable. The sink at 40 proves the window and the
 * terminal direct JMP at 59 loops back to the sink.
 */
static int case_entries_cross_block_inherit_safe(void)
{
    unsigned char storage[128];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0xF0, 0x01, 0x00, 0x00}, 5); /* 0: MOV EAX,0x1F0 */
    cb_jmp32(&cb, 40);                                      /* 5: JMP 40 */
    cb_nops(&cb, 22);                                       /* 10..31 */
    cb_jmp32(&cb, 0);                                       /* 32: root JMP 0 */
    cb_nops(&cb, 3);                                        /* 37..39 (dead) */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4); /* 40: sink */
    cb_nops(&cb, 15);                                       /* 44..58 */
    cb_jmp32(&cb, 40);                                      /* 59: terminal JMP 40 */
    TASK_CHECK(cb.length == 64);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 45);
}

/* A window filled with NOPs and terminated by a direct JMP to offset 0 is safe. */
static int case_entries_terminal_direct_jmp_safe(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 28);
}

/* ============================================================================================== */
/* Group: registers                                                                                */
/* ============================================================================================== */

/*
 * Canonical safe indirect jump: MOV EAX,0 (proven zero offset), LEA RAX,[R14+RAX]
 * produces a code pointer with mask 0 (below length 32 and 32-aligned), NOPs preserve
 * it and the terminal JMP RAX is accepted.
 */
static int case_registers_lea_indirect_safe(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0x00, 0x00, 0x00, 0x00}, 5); /* 0 MOV EAX,0 */
    cb_raw(&cb, (const unsigned char[]){0x49, 0x8D, 0x04, 0x06}, 4);       /* 5 LEA RAX,[R14+RAX] */
    cb_nops(&cb, 21);                                        /* 9..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 24);
}

/*
 * A proven 0x20 offset (32-aligned, below code length 64) builds a code pointer in
 * bundle 0; a direct JMP carries it to the terminal indirect JMP at offset 62 in
 * bundle 1, bypassing the contaminated bundle root at 32.
 */
static int case_registers_crossblock_pointer_safe(void)
{
    unsigned char storage[128];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0x20, 0x00, 0x00, 0x00}, 5); /* 0 MOV EAX,0x20 */
    cb_raw(&cb, (const unsigned char[]){0x49, 0x8D, 0x04, 0x06}, 4);       /* 5 LEA */
    cb_jmp32(&cb, 62);                                      /* 9 JMP 62 */
    cb_nops(&cb, 18);                                       /* 14..31 */
    cb_jmp32(&cb, 0);                                       /* 32 root JMP 0 */
    cb_nops(&cb, 25);                                       /* 37..61 (dead) */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 62 JMP RAX */
    TASK_CHECK(cb.length == 64);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 48);
}

/* Self-XOR zeroing the full 64-bit index feeds the LEA proof. */
static int case_registers_self_xor_zero_lea_safe(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x48, 0x31, 0xC0}, 3);            /* 0 XOR RAX,RAX */
    cb_raw(&cb, (const unsigned char[]){0x49, 0x8D, 0x04, 0x06}, 4);      /* 3 LEA RAX,[R14+RAX] */
    cb_nops(&cb, 23);                                       /* 7..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_SAFE, 0, 26);
}

/*
 * Direct skip of the mask setup: the JZ at offset 0 has a taken edge straight to
 * the sink at 16 carrying the unknown root state, while the fallthrough path forms
 * mask 0x1F0 at offset 2. The join at 16 is unknown -> DATA_WINDOW at 16.
 */
static int case_registers_skip_mask_join(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_jcc8(&cb, 0x74, 16);                                 /* 0 JZ 16 */
    cb_raw(&cb, (const unsigned char[]){0x25, 0xF0, 0x01, 0x00, 0x00}, 5); /* 2 AND EAX,0x1F0 */
    cb_nops(&cb, 9);                                        /* 7..15 */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);      /* 16 sink */
    cb_nops(&cb, 10);                                       /* 20..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 16, 23);
}

/*
 * Loop invalidation: the ADD RAX,RAX in the loop body conservatively makes RAX
 * unknown; the back edge joins that coarse fact into the loop header and the exit
 * sink at offset 10 therefore cannot prove the window -> DATA_WINDOW at 10 after
 * the fixed point (not after a single sweep).
 */
static int case_registers_loop_fixedpoint_invalidates(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0xF0, 0x01, 0x00, 0x00}, 5); /* 0 MOV EAX,0x1F0 */
    cb_raw(&cb, (const unsigned char[]){0x48, 0x01, 0xC0}, 3);            /* 5 ADD RAX,RAX */
    cb_jcc8(&cb, 0x75, 5);                                  /* 8 JNZ 5 (back edge) */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);      /* 10 exit sink */
    cb_nops(&cb, 16);                                       /* 14..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 10, 21);
}

/*
 * AH overwrite: after AND EAX,0x1F0 the mask is 0x1F0; `MOV AH,0xFF` replaces bits
 * 8..15 with all-one possibilities and preserves bits 4..7, widening the mask to
 * 0xFFF0. The 4-byte access at offset 7 then exceeds the 4096 window.
 */
static int case_registers_ah_overwrite(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x25, 0xF0, 0x01, 0x00, 0x00}, 5); /* 0 AND EAX,0x1F0 */
    cb_raw(&cb, (const unsigned char[]){0xB4, 0xFF}, 2);                  /* 5 MOV AH,0xFF */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);       /* 7 sink */
    cb_nops(&cb, 19);                                       /* 11..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 7, 23);
}

/*
 * EAX zero-extension is not a smaller window: MOV EAX,0xFFFF zeroes the high 32
 * bits, but the low mask 0xFFFF plus a 4-byte access ends at 65539 > 65536.
 */
static int case_registers_eax_zeroextend_still_over(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0xFF, 0xFF, 0x00, 0x00}, 5); /* 0 MOV EAX,0xFFFF */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);       /* 5 sink width 4 */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 65536, ZYDIS_SFI_DATA_WINDOW, 5, 21);
}

/*
 * Narrow write destroys code-pointer identity: LEA builds a tagged pointer with
 * mask 0x20, then `MOV AL,0` partially overwrites the tagged register; the identity is
 * lost and the terminal JMP RAX at offset 30 is rejected as INDIRECT_TARGET.
 */
static int case_registers_narrow_write_kills_pointer(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xB8, 0x20, 0x00, 0x00, 0x00}, 5); /* 0 MOV EAX,0x20 */
    cb_raw(&cb, (const unsigned char[]){0x49, 0x8D, 0x04, 0x06}, 4);       /* 5 LEA */
    cb_nops(&cb, 19);                                       /* 9..27 */
    cb_raw(&cb, (const unsigned char[]){0xB0, 0x00}, 2);                  /* 28 MOV AL,0 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);                  /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_INDIRECT_TARGET, 30, 23);
}

/* A plain scalar AND-masked integer is not a code pointer even with a "nice" range. */
static int case_registers_scalar_mask_not_pointer(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x25, 0x00, 0x00, 0x00, 0x00}, 5); /* 0 AND EAX,0 */
    cb_nops(&cb, 25);                                       /* 5..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);   /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_INDIRECT_TARGET, 30, 27);
}

/* Writes to R14/R15 or any alias are RESERVED_WRITE, including 32-bit aliases. */
static int case_registers_reserved_bases(void)
{
    unsigned char storage[64];
    CodeBuilder cb;

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x49, 0x89, 0xC6}, 3);            /* MOV R14,RAX */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_RESERVED_WRITE, 0, 26) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x49, 0x89, 0xC7}, 3);            /* MOV R15,RAX */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_RESERVED_WRITE, 0, 26) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x45, 0x31, 0xF6}, 3);            /* XOR R14D,R14D */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_RESERVED_WRITE, 0, 26);
}

/* RET and disallowed register-register AND are UNSUPPORTED structural errors. */
static int case_registers_unsupported_forms(void)
{
    unsigned char storage[64];
    CodeBuilder cb;

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xC3}, 1);                        /* RET at 0 */
    cb_nops(&cb, 30);
    cb_raw(&cb, (const unsigned char[]){0xC3}, 1);                        /* RET at 31 */
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_UNSUPPORTED, 0, 32) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x48, 0x21, 0xC8}, 3);            /* AND RAX,RCX (not allowed) */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_UNSUPPORTED, 0, 26) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xD0}, 2);                 /* CALL RAX */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_UNSUPPORTED, 0, 27);
}

/* A memory-indirect JMP is unsupported rather than treated as an ordinary jump. */
static int case_registers_memory_indirect_jmp_unsupported(void)
{
    unsigned char storage[64];
    CodeBuilder cb;
    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x41, 0xFF, 0x24, 0x07}, 4);     /* JMP [R15+RAX] */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_UNSUPPORTED, 0, 25);
}

/*
 * Reading a trusted base through an ordinary MOV yields an unknown scalar:
 * MOV RAX,R14 cannot manufacture a code pointer (terminal JMP RAX rejected), and
 * MOV RAX,R15 used as a data index makes the window proof fail at the load.
 */
static int case_registers_read_base_is_unknown(void)
{
    unsigned char storage[64];
    CodeBuilder cb;

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x4C, 0x89, 0xF0}, 3);          /* MOV RAX,R14 */
    cb_nops(&cb, 27);                                       /* 3..29 */
    cb_raw(&cb, (const unsigned char[]){0xFF, 0xE0}, 2);    /* 30 JMP RAX */
    TASK_CHECK(cb.length == 32);
    TASK_CHECK(expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_INDIRECT_TARGET, 30, 29) == 0);

    cb_init(&cb, storage, sizeof(storage));
    cb_raw(&cb, (const unsigned char[]){0x4C, 0x89, 0xF8}, 3);          /* MOV RAX,R15 */
    cb_raw(&cb, (const unsigned char[]){0x41, 0x8B, 0x0C, 0x07}, 4);    /* 3 MOV ECX,[R15+RAX] */
    cb_finish_loop0(&cb, 32);
    TASK_CHECK(cb.length == 32);
    return expect_report(cb.data, cb.length, 4096, ZYDIS_SFI_DATA_WINDOW, 3, 23);
}

/* ============================================================================================== */
/* Case table                                                                                     */
/* ============================================================================================== */

const struct task_case task_cases[] =
{
    { "windows", "arg_validation",                case_windows_arg_validation },
    { "windows", "safe_mask_within_window",        case_windows_safe_mask_within },
    { "windows", "exact_window_edge",               case_windows_exact_edge },
    { "windows", "over_data_window",             case_windows_over_data_window },
    { "windows", "movzx_uses_memory_width",      case_windows_movzx_uses_memory_width },
    { "windows", "safe_qword_store",              case_windows_safe_qword_store },

    { "entries", "decode_failure",                 case_entries_decode_failure },
    { "entries", "bundle_crossing",               case_entries_bundle_crossing },
    { "entries", "bad_direct_target",            case_entries_bad_direct_target },
    { "entries", "fallthrough_end",              case_entries_fallthrough_end },
    { "entries", "bundle_root_is_entry",          case_entries_bundle_root_is_entry },
    { "entries", "cross_block_inherit_safe",      case_entries_cross_block_inherit_safe },
    { "entries", "terminal_direct_jmp_safe",     case_entries_terminal_direct_jmp_safe },

    { "registers", "lea_indirect_safe",           case_registers_lea_indirect_safe },
    { "registers", "crossblock_pointer_safe",     case_registers_crossblock_pointer_safe },
    { "registers", "self_xor_zero_lea_safe",      case_registers_self_xor_zero_lea_safe },
    { "registers", "skip_mask_join",              case_registers_skip_mask_join },
    { "registers", "loop_fixedpoint_invalidates", case_registers_loop_fixedpoint_invalidates },
    { "registers", "ah_overwrite",                case_registers_ah_overwrite },
    { "registers", "eax_zeroextend_still_over",   case_registers_eax_zeroextend_still_over },
    { "registers", "narrow_write_kills_pointer",  case_registers_narrow_write_kills_pointer },
    { "registers", "scalar_mask_not_pointer",     case_registers_scalar_mask_not_pointer },
    { "registers", "reserved_bases",              case_registers_reserved_bases },
    { "registers", "read_base_is_unknown",        case_registers_read_base_is_unknown },
    { "registers", "unsupported_forms",           case_registers_unsupported_forms },
    { "registers", "memory_indirect_jmp",         case_registers_memory_indirect_jmp_unsupported },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
