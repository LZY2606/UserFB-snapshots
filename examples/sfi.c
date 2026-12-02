/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Offline SFI validation demo.

  Two code sequences are validated without executing them. Both mask an index and dereference
  `[r15 + index]`; only the first keeps the proven access inside the data window. The program
  inspects the owned reports and prints `SFI_DEMO_OK` when the verdicts match the model.

***************************************************************************************************/

#include <Zydis/Zydis.h>
#include <stdio.h>
#include <string.h>

#define CODE_SIZE       32u
#define DATA_WINDOW     64u

/*
 * Builds a sealed code buffer:
 *   and  rax, mask        ; bound the possible index bits
 *   mov  rax, [r15+rax]   ; one explicit data-window access
 *   ... NOP padding ...
 *   jmp  $                ; terminate control flow inside the code
 */
static void build_code(ZyanU8* code, ZyanU32 mask)
{
    memset(code, 0x90, CODE_SIZE);

    // and rax, imm32 (REX.W 25 id)
    code[0] = 0x48;
    code[1] = 0x25;
    code[2] = (ZyanU8)(mask & 0xFFu);
    code[3] = (ZyanU8)((mask >> 8) & 0xFFu);
    code[4] = (ZyanU8)((mask >> 16) & 0xFFu);
    code[5] = (ZyanU8)((mask >> 24) & 0xFFu);

    // mov rax, [r15+rax] (REX.B+W 8B /0 with SIB)
    code[6] = 0x49;
    code[7] = 0x8B;
    code[8] = 0x04;
    code[9] = 0x07;

    // jmp $ (self-jump in the final two bytes)
    code[CODE_SIZE - 2u] = 0xEB;
    code[CODE_SIZE - 1u] = 0xFE;
}

static const char* reason_name(ZydisSfiReason reason)
{
    switch (reason)
    {
    case ZYDIS_SFI_SAFE:            return "SAFE";
    case ZYDIS_SFI_DECODE:          return "DECODE";
    case ZYDIS_SFI_BOUNDARY:        return "BOUNDARY";
    case ZYDIS_SFI_UNSUPPORTED:     return "UNSUPPORTED";
    case ZYDIS_SFI_RESERVED_WRITE:  return "RESERVED_WRITE";
    case ZYDIS_SFI_DATA_WINDOW:     return "DATA_WINDOW";
    case ZYDIS_SFI_INDIRECT_TARGET: return "INDIRECT_TARGET";
    default:                        return "UNKNOWN";
    }
}

static void print_report(const char* title, const ZydisSfiReport* report)
{
    printf("%s: safe=%d reason=%s offset=%zu instructions=%zu\n", title,
        (int)report->safe, reason_name(report->reason), report->offset,
        report->instruction_count);
}

int main(void)
{
    ZyanU8 acceptable[CODE_SIZE];
    ZyanU8 overrun[CODE_SIZE];

    // Index mask 0x1f: largest byte offset is 31, qword access ends at byte 39 < 64.
    build_code(acceptable, 0x1Fu);
    // Index mask 0x3f: largest byte offset is 63, qword access ends at byte 71 >= 64.
    build_code(overrun, 0x3Fu);

    ZydisSfiReport* good_report = ZYAN_NULL;
    ZydisSfiReport* bad_report = ZYAN_NULL;

    if (!ZYAN_SUCCESS(ZydisSfiValidate(acceptable, CODE_SIZE, DATA_WINDOW, &good_report)) ||
        !good_report)
    {
        fprintf(stderr, "validation of the acceptable sequence failed to produce a report\n");
        return 1;
    }
    if (!ZYAN_SUCCESS(ZydisSfiValidate(overrun, CODE_SIZE, DATA_WINDOW, &bad_report)) ||
        !bad_report)
    {
        fprintf(stderr, "validation of the overrun sequence failed to produce a report\n");
        ZydisSfiFree(good_report);
        return 1;
    }

    print_report("acceptable", good_report);
    print_report("overrun", bad_report);

    int ok = 1;
    if (good_report->safe != ZYAN_TRUE ||
        good_report->reason != ZYDIS_SFI_SAFE ||
        good_report->offset != 0u)
    {
        ok = 0;
    }
    if (bad_report->safe != ZYAN_FALSE ||
        bad_report->reason != ZYDIS_SFI_DATA_WINDOW ||
        bad_report->offset != 6u)
    {
        ok = 0;
    }

    ZydisSfiFree(good_report);
    ZydisSfiFree(bad_report);

    if (!ok)
    {
        fprintf(stderr, "SFI demo verdicts did not match the expected proofs\n");
        return 1;
    }

    puts("SFI_DEMO_OK");
    return 0;
}
