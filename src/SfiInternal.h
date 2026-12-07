/***************************************************************************************************

  Zydis SFI - internal shared definitions between SfiGraph.c and SfiFlow.c.

  This header is private to the Zydis library sources; the public C ABI is declared in
  <Zydis/Sfi.h>.

***************************************************************************************************/

#ifndef ZYDIS_SFI_INTERNAL_H
#define ZYDIS_SFI_INTERNAL_H

#include <Zydis/Sfi.h>
#include <Zydis/Zydis.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Architectural 64-bit GPRs in encoding order: RAX..R15. */
#define SFI_ARCH_COUNT 16u
/* R14 (index 14) and R15 (index 15) are the trusted code/data bases. */
#define SFI_TRACKED_COUNT 14u
#define SFI_ARCH_R14 14u
#define SFI_ARCH_R15 15u

#define SFI_BUNDLE_SIZE 32u

/* The abstract lattice value of one ordinary GPR. */
typedef struct SfiVal_
{
    /* `ZYAN_TRUE` for a code pointer `CodeBase + offset`; `mask` is the offset mask. */
    ZyanBool ptr;
    /*
     * Upper bound of the possible 1-bits of the numeric value (scalar) or of the
     * offset (code pointer).
     */
    ZyanU64 mask;
} SfiVal;

/* A full register state; `valid == ZYAN_FALSE` means the node is unreachable. */
typedef struct SfiState_
{
    ZyanBool valid;
    SfiVal regs[SFI_TRACKED_COUNT];
} SfiState;

/* A register slice reference: architectural index plus bit offset/width inside the 64-bit reg. */
typedef struct SfiSlice_
{
    ZyanU8 arch;
    ZyanU8 lo;
    ZyanU8 width; /* 8, 16, 32 or 64 */
} SfiSlice;

/* Decoded and validated semantic operation kind. */
typedef enum SfiOpKind_
{
    SFI_OP_NONE = 0,
    SFI_OP_NOP,
    SFI_OP_MOV_REG_REG,
    SFI_OP_MOV_REG_IMM,
    SFI_OP_MOV_LOAD,   /* MOV dst-reg, [data window memory] */
    SFI_OP_MOV_STORE,  /* MOV [data window memory], src-reg */
    SFI_OP_MOVZX_REG,
    SFI_OP_MOVZX_MEM,
    SFI_OP_AND_IMM,
    SFI_OP_XOR_REG_REG,
    SFI_OP_ADD_IMM,
    SFI_OP_ADD_REG,
    SFI_OP_SUB_IMM,
    SFI_OP_SUB_REG,
    SFI_OP_LEA_CODE,   /* LEA reg, [r14 + ordinary scalar index] */
    SFI_OP_LEA_OTHER,  /* any other accepted LEA form: produces an unknown scalar */
    SFI_OP_CMP_REG,
    SFI_OP_CMP_IMM,
    SFI_OP_TEST_REG,
    SFI_OP_TEST_IMM,
    SFI_OP_JCC,
    SFI_OP_JMP_DIRECT,
    SFI_OP_JMP_INDIRECT
} SfiOpKind;

/* Branch class derived from the decoded mnemonic/operands. */
typedef enum SfiBranchKind_
{
    SFI_BRANCH_NONE = 0,
    SFI_BRANCH_JCC,
    SFI_BRANCH_DIRECT_JMP,
    SFI_BRANCH_INDIRECT_JMP
} SfiBranchKind;

/* Compact, validated semantic description of one instruction. */
typedef struct SfiSem_
{
    SfiOpKind op;
    SfiBranchKind branch;

    /* Destination slice for operations that write a register. */
    SfiSlice dst;
    /* Source register slice for register/register and register/memory forms. */
    SfiSlice src;
    /* Indirect JMP register. */
    SfiSlice jmp_reg;

    /* Width-correct immediate bit pattern (already masked to the destination width). */
    ZyanU64 imm_mask;

    /* Validated data-window memory form `[r15 + index + disp]`. */
    ZyanU8 mem_index_arch; /* 0xFF if the index is omitted */
    ZyanU8 mem_width;      /* access width in bytes: 1, 2, 4 or 8 */
    ZyanU64 mem_disp;      /* non-negative displacement */

    /* Validated special LEA form `[r14 + index]`. */
    ZyanU8 lea_index_arch;

    /* Direct branch target as a byte offset (only for JCC / direct JMP). */
    ZyanUSize target_offset;
} SfiSem;

/* One decoded instruction plus its graph edges. */
typedef struct SfiInsn_
{
    ZyanUSize offset;
    ZyanU8 length;
    ZydisMnemonic mnemonic;

    SfiSem sem;

    /* Instruction-level CFG successors (indices into `SfiGraph.insns`). */
    ZyanU8 succ_count;
    ZyanUSize succ[2];

    /*
     * Highest-priority preflight issue already detected for this instruction while
     * decoding/classifying, or `ZYDIS_SFI_SAFE` (0) when clean so far. The post
     * decode graph checks may refine it to BOUNDARY.
     */
    ZydisSfiReason pre_reason;
} SfiInsn;

/* The complete decoded graph. */
typedef struct SfiGraph_
{
    ZyanUSize length;
    ZyanU64 data_size;

    ZyanUSize count;
    ZyanUSize cap;
    SfiInsn* insns;

    /* Maps a byte offset to the instruction index starting there, or `(ZyanUSize)-1`. */
    ZyanUSize* start_index;

    /* Set when the linear decode stopped at an undecodable byte. */
    ZyanBool decode_failed;
    ZyanUSize decode_error_offset;
} SfiGraph;

/* Result of the abstract interpretation pass. */
typedef struct SfiFlowViolation_
{
    ZyanBool found;
    ZydisSfiReason reason; /* ZYDIS_SFI_DATA_WINDOW or ZYDIS_SFI_INDIRECT_TARGET */
    ZyanUSize offset;
} SfiFlowViolation;

/*
 * Runs the monotone fixed-point dataflow over the graph and scans all reachable
 * instructions for data-window and indirect-target violations.
 *
 * Returns `ZYAN_STATUS_SUCCESS` (with `violation.found` set according to the result)
 * or `ZYAN_STATUS_NOT_ENOUGH_MEMORY` on allocation failure.
 */
ZyanStatus SfiFlow_Run(const SfiGraph* graph, SfiFlowViolation* violation);

/* Frees all dynamic storage owned by the graph (the struct itself is caller-owned). */
void SfiGraph_Destroy(SfiGraph* graph);

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_SFI_INTERNAL_H */
