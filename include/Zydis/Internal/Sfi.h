/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Original Author : Florian Bernd

 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.

***************************************************************************************************/

/**
 * @file
 * Internal types shared between the structural SFI graph builder and the abstract flow
 * interpreter. Not part of the public API.
 */

#ifndef ZYDIS_INTERNAL_SFI_H
#define ZYDIS_INTERNAL_SFI_H

#include <Zycore/Defines.h>
#include <Zycore/Types.h>
#include <Zydis/Decoder.h>
#include <Zydis/DecoderTypes.h>
#include <Zydis/Sfi.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Constants                                                                                      */
/* ============================================================================================== */

#define ZYDIS_SFI_BUNDLE_SIZE       32u
#define ZYDIS_SFI_GPR_COUNT         16u
#define ZYDIS_SFI_NO_EDGE           ((ZyanUSize)-1)

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/**
 * The abstract interpretation lattice for a single GPR.
 */
typedef enum ZydisSfiFactKind_
{
    /**
     * No value reaches this register (unreachable path).
     */
    ZYDIS_SFI_FACT_UNREACHABLE,
    /**
     * Ordinary integer whose possible 1-bits are subset of the mask.
     */
    ZYDIS_SFI_FACT_SCALAR,
    /**
     * `CodeBase + offset`, where the possible 1-bits of the offset are subset of the mask.
     */
    ZYDIS_SFI_FACT_POINTER
} ZydisSfiFactKind;

/**
 * One abstract GPR value.
 */
typedef struct ZydisSfiFact_
{
    ZyanU8 kind;
    ZyanU64 mask;
} ZydisSfiFact;

/**
 * The successor topology of a decoded instruction.
 */
typedef enum ZydisSfiEdgeKind_
{
    /**
     * No ordinary successors (indirect jump).
     */
    ZYDIS_SFI_EDGE_NONE,
    /**
     * Single fallthrough edge.
     */
    ZYDIS_SFI_EDGE_FALL,
    /**
     * Conditional branch: fallthrough and taken edge.
     */
    ZYDIS_SFI_EDGE_COND,
    /**
     * Direct unconditional jump: taken edge only.
     */
    ZYDIS_SFI_EDGE_DIRECT_JMP
} ZydisSfiEdgeKind;

/**
 * One decoded instruction plus its graph edges.
 */
typedef struct ZydisSfiNode_
{
    ZyanUSize offset;
    ZyanU8 length;
    ZyanU8 edge_kind;
    ZyanU8 is_bundle_root;
    ZyanUSize fall_target;
    ZyanUSize taken_target;
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
} ZydisSfiNode;

/**
 * The fully decoded program under analysis.
 */
typedef struct ZydisSfiProgram_
{
    const ZyanU8* code;
    ZyanUSize length;
    ZyanU64 data_size;
    ZydisDecoder decoder;
    ZydisSfiNode* nodes;
    ZyanUSize node_count;
    ZyanUSize node_capacity;
} ZydisSfiProgram;

/* ============================================================================================== */
/* Exported internal functions                                                                    */
/* ============================================================================================== */

/**
 * Decodes every byte and applies all structural (preflight) checks, filling the report on the
 * first structural failure.
 *
 * @return  A zyan status code. Only allocation failures produce an error status; every
 *          structural finding is reported through the report.
 */
ZyanStatus ZydisSfiGraphBuild(ZydisSfiProgram* program, const ZyanU8* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport* report);

/**
 * Runs the fixed-point abstract interpretation and selects the least reachable data-window or
 * indirect-target violation.
 */
ZyanStatus ZydisSfiFlowAnalyze(ZydisSfiProgram* program, ZydisSfiReport* report);

/**
 * Releases all memory owned by the program.
 */
void ZydisSfiProgramDestroy(ZydisSfiProgram* program);

/* ============================================================================================== */
/* Inline helpers                                                                                 */
/* ============================================================================================== */

/**
 * @return `ZYAN_TRUE` if the register is an ordinary GPR (RAX..R15 and aliases), excluding the
 *         APX extended GPRs.
 */
static inline ZyanBool ZydisSfiIsOrdinaryGpr(ZydisRegister reg)
{
    const ZydisRegisterClass cls = ZydisRegisterGetClass(reg);
    switch (cls)
    {
    case ZYDIS_REGCLASS_GPR8:
    case ZYDIS_REGCLASS_GPR16:
    case ZYDIS_REGCLASS_GPR32:
    case ZYDIS_REGCLASS_GPR64:
        break;
    default:
        return ZYAN_FALSE;
    }
    // The 8-bit register class numbers R8B..R31B as ids 12..31, so identity is always judged
    // through the enclosing 64-bit register (ids 0..15 for the ordinary GPR file).
    const ZydisRegister enclosing =
        ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg);
    if (ZydisRegisterGetClass(enclosing) != ZYDIS_REGCLASS_GPR64)
    {
        return ZYAN_FALSE;
    }
    const ZyanI8 id = ZydisRegisterGetId(enclosing);
    return (id >= 0) && ((ZyanU8)id < ZYDIS_SFI_GPR_COUNT);
}

/**
 * @return The index (0..15) of the 64-bit GPR enclosing the given ordinary GPR alias.
 */
static inline ZyanU8 ZydisSfiGprIndex(ZydisRegister reg)
{
    return (ZyanU8)ZydisRegisterGetId(
        ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg));
}

/**
 * @return `ZYAN_TRUE` if the register aliases R14 or R15.
 */
static inline ZyanBool ZydisSfiIsReserved(ZydisRegister reg)
{
    if (!ZydisSfiIsOrdinaryGpr(reg))
    {
        return ZYAN_FALSE;
    }
    const ZyanU8 id = ZydisSfiGprIndex(reg);
    return (id == 14) || (id == 15);
}

/**
 * @return `ZYAN_TRUE` if the register is the high-byte form AH/BH/CH/DH.
 */
static inline ZyanBool ZydisSfiIsHighByte(ZydisRegister reg)
{
    switch (reg)
    {
    case ZYDIS_REGISTER_AH:
    case ZYDIS_REGISTER_CH:
    case ZYDIS_REGISTER_DH:
    case ZYDIS_REGISTER_BH:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

/**
 * Selects the logical destination and source operand of an instruction by data-flow role.
 * Hidden operands (RFLAGS, RIP) are ignored. Implicit accumulator destinations count as the
 * destination. For LEA the address-generation memory operand is the source even though it
 * carries no read action. For read-only CMP/TEST the two read operands become dst/src.
 */
static inline void ZydisSfiLogicalPair(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, const ZydisDecodedOperand** dst,
    const ZydisDecodedOperand** src)
{
    *dst = ZYAN_NULL;
    *src = ZYAN_NULL;

    const ZydisDecodedOperand* reads[ZYDIS_MAX_OPERAND_COUNT];
    ZyanU8 read_count = 0;

    for (ZyanU8 i = 0; i < insn->operand_count; ++i)
    {
        if (ops[i].visibility == ZYDIS_OPERAND_VISIBILITY_HIDDEN)
        {
            continue;
        }
        if ((ops[i].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) && !*dst)
        {
            *dst = &ops[i];
        }
        if (ops[i].actions & ZYDIS_OPERAND_ACTION_MASK_READ)
        {
            reads[read_count++] = &ops[i];
        }
    }

    for (ZyanU8 i = 0; i < read_count; ++i)
    {
        if (reads[i] != *dst)
        {
            *src = reads[i];
            break;
        }
    }

    if (!*src)
    {
        // LEA address operands have no read action.
        for (ZyanU8 i = 0; i < insn->operand_count; ++i)
        {
            if ((ops[i].visibility != ZYDIS_OPERAND_VISIBILITY_HIDDEN) &&
                (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY))
            {
                *src = &ops[i];
                break;
            }
        }
    }

    if (!*dst && (read_count >= 2u))
    {
        // CMP/TEST: two read-only operands.
        *dst = reads[0];
        *src = reads[1];
    }
}

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_INTERNAL_SFI_H */
