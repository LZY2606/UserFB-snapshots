/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Symbolic provenance ("source lifting") extension for straight-line AVX-512 data
  filtering snippets.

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
 * Symbolic source-lifting for straight-line x86-64 AVX-512 compaction snippets.
 *
 * This module does not execute machine code and never dereferences host pointers. It decodes a
 * linear byte stream with @ref ZydisDecoderDecodeFull and builds a self-contained expression
 * graph that records where every 32-bit vector lane, every mask bit and every memory dword
 * comes from.
 *
 * ## Source leaves
 *
 * Each of the following is a distinct, identified leaf:
 *
 * - the 16 dword lanes of every entry vector register (`ZMM0`..`ZMM31`),
 * - the 16 bits of every entry mask register (`K0`..`K7`); entry mask values are symbolic
 *   variables, never concrete values,
 * - every aligned four-byte cell inside a user supplied memory region.
 *
 * A concrete zero is represented by a dedicated node kind, not by a leaf.
 *
 * ## The expression graph
 *
 * The graph (@ref ZydisSourceGraph) is built once, without enumerating entry-mask combinations
 * and without forking an execution trace per mask value. Logical mask operations, prefix
 * popcounts, rank selection and conditional sources are first-class nodes. The same graph can be
 * evaluated repeatedly with different concrete entry-mask assignments.
 *
 * ## Supported instructions
 *
 * - `KMOVW` between mask registers,
 * - `KANDW`/`KORW`/`KXORW`/`KNOTW`,
 * - `KSHIFTLW`/`KSHIFTRW` (immediate count),
 * - `VMOVDQU32` register form (merging and zeroing, masked and unmasked),
 * - `VPCOMPRESSD`/`VPEXPANDD` register and memory forms,
 *
 * in 128/256/512-bit vector widths. Any other instruction fails the append call with
 * @ref ZYDIS_STATUS_SRC_UNSUPPORTED. Memory operands must be RIP-relative or disp32-only
 * (no base/index registers); everything else fails with @ref ZYDIS_STATUS_SRC_ADDRESSING.
 */

#ifndef ZYDIS_SYMBOL_SOURCES_H
#define ZYDIS_SYMBOL_SOURCES_H

#include <Zycore/Types.h>
#include <Zydis/Defines.h>
#include <Zydis/Status.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Constants                                                                                      */
/* ============================================================================================== */

/**
 * Number of 32-bit lanes in a 512-bit vector (the canonical width tracked per register).
 */
#define ZYDIS_SRC_MAX_LANES         16u

/**
 * Number of mask registers (`K0`..`K7`).
 */
#define ZYDIS_SRC_MASK_REGISTERS    8u

/**
 * Number of meaningful bits in a mask register value.
 */
#define ZYDIS_SRC_MASK_BITS         16u

/**
 * Default upper bound for the number of graph nodes. Exceeding a configured bound fails the
 * mutating call with @ref ZYDIS_STATUS_SRC_LIMIT; no truncated graph is ever produced.
 */
#define ZYDIS_SRC_DEFAULT_NODE_LIMIT    65536u

/**
 * Default upper bound for the number of recorded instruction states.
 */
#define ZYDIS_SRC_DEFAULT_STATE_LIMIT   4096u

/**
 * Default upper bound for the number of tracked memory regions.
 */
#define ZYDIS_SRC_DEFAULT_REGION_LIMIT  64u

/* ============================================================================================== */
/* Status codes                                                                                   */
/* ============================================================================================== */

/**
 * The instruction at the reported offset is not part of the supported instruction set.
 */
#define ZYDIS_STATUS_SRC_UNSUPPORTED \
    ZYAN_MAKE_STATUS(1u, ZYAN_MODULE_ZYDIS, 0x20u)

/**
 * The memory operand uses an addressing mode that cannot be resolved to a constant address
 * (anything other than RIP-relative or disp32-only).
 */
#define ZYDIS_STATUS_SRC_ADDRESSING \
    ZYAN_MAKE_STATUS(1u, ZYAN_MODULE_ZYDIS, 0x21u)

/**
 * A memory access does not fall entirely inside a single supplied, aligned memory region, is not
 * four-byte aligned, or two supplied regions overlap/wrap.
 */
#define ZYDIS_STATUS_SRC_MEMORY_RANGE \
    ZYAN_MAKE_STATUS(1u, ZYAN_MODULE_ZYDIS, 0x22u)

/**
 * A configured resource limit (nodes, states, regions) was reached. The graph is left unchanged.
 */
#define ZYDIS_STATUS_SRC_LIMIT \
    ZYAN_MAKE_STATUS(1u, ZYAN_MODULE_ZYDIS, 0x23u)

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/**
 * Defines the @ref ZydisSourceNodeKind enum.
 */
typedef enum ZydisSourceNodeKind_
{
    /** Invalid (zero-initialized) node. Index 0 always has this kind. */
    ZYDIS_SRC_NODE_INVALID = 0,
    /** Entry vector lane leaf. Fields: `reg_id` (0..31), `lane` (0..15). */
    ZYDIS_SRC_NODE_VECTOR_LEAF,
    /**
     * Entry mask-bit leaf. One node per bit: fields `reg_id` (0..7) and `bit` (0..15) uniquely
     * identify the symbolic variable.
     */
    ZYDIS_SRC_NODE_MASK_LEAF,
    /** Entry memory dword leaf. Field: `cell_id` as returned by @ref ZydisSourceGraphMemoryCell. */
    ZYDIS_SRC_NODE_MEMORY_LEAF,
    /** The deterministic data value zero. */
    ZYDIS_SRC_NODE_ZERO,

    /** A constant mask bit. `flags` is 0 (constant zero) or 1 (constant one). */
    ZYDIS_SRC_NODE_MASK_CONST,
    /** Mask bit: logical AND of mask-bit nodes `child[0]` and `child[1]`. */
    ZYDIS_SRC_NODE_MASK_AND,
    /** Mask bit: logical OR of mask-bit nodes `child[0]` and `child[1]`. */
    ZYDIS_SRC_NODE_MASK_OR,
    /** Mask bit: logical XOR of mask-bit nodes `child[0]` and `child[1]`. */
    ZYDIS_SRC_NODE_MASK_XOR,
    /** Mask bit: logical NOT of mask-bit node `child[0]`. */
    ZYDIS_SRC_NODE_MASK_NOT,
    /**
     * Mask bit: one output bit of a logical 16-bit shift. `child[0]` is the source mask-bit
     * node, `shift` the immediate count and `flags` bit 0 the direction (0 = left, 1 = right).
     * Shifted-in positions use an @ref ZYDIS_SRC_NODE_MASK_CONST zero node instead.
     */
    ZYDIS_SRC_NODE_MASK_SHIFT,
    /**
     * Mask word: bundles the 16 mask-bit nodes `child[0..15]` of one mask-register version so
     * prefix popcounts can reference them.
     */
    ZYDIS_SRC_NODE_MASK_WORD,

    /**
     * Integer value: prefix popcount of mask word `child[0]`, counted over the low `lane`
     * bits (`lane` is the exclusive upper bound, 0..16).
     */
    ZYDIS_SRC_NODE_RANK,
    /**
     * Mask bit: evaluates to one exactly when rank node `child[0]` equals the constant stored
     * in `lane`. Used to route compaction destinations.
     */
    ZYDIS_SRC_NODE_RANK_EQ,
    /**
     * Data: element selection from an array node. `child[0]` is an @ref
     * ZYDIS_SRC_NODE_VECTOR or @ref ZYDIS_SRC_NODE_MEMORY_SNAPSHOT node and `child[1]` is an
     * integer-producing rank node. For memory arrays, `reg_id` holds the region id and
     * `cell_id` holds the global base cell; the selected global cell is `cell_id + rank`.
     */
    ZYDIS_SRC_NODE_SELECT,
    /**
     * Data: conditional source. When mask-bit node `child[0]` evaluates to one, the value is
     * data node `child[1]`, otherwise data node `child[2]`.
     */
    ZYDIS_SRC_NODE_COND,
    /**
     * Data: an ordered array of dword value nodes. `child[0..child_count-1]` are the element
     * expressions in index order. Used for whole-register versions and compaction scratch
     * arrays.
     */
    ZYDIS_SRC_NODE_VECTOR,
    /**
     * Memory region version.
     *
     * An entry-version node has one child per region cell (the @ref
     * ZYDIS_SRC_NODE_MEMORY_LEAF nodes in ascending address order); when a region holds more
     * than 16 cells the entry node has no children and cells resolve directly to their leaves.
     * A write-version node has its previous version in `parent`, the first replaced global
     * cell id in `cell_id`, and the replacement value nodes in `child[0..child_count-1]`
     * (consecutive cells); every other cell is inherited from the previous version.
     */
    ZYDIS_SRC_NODE_MEMORY_SNAPSHOT,

    /** Maximum value of this enum. */
    ZYDIS_SRC_NODE_MAX_VALUE = ZYDIS_SRC_NODE_MEMORY_SNAPSHOT,
} ZydisSourceNodeKind;

/**
 * A single immutable expression-graph node.
 *
 * Node indices are stable for the lifetime of the graph and are returned by every query. Child
 * indices always refer to nodes created earlier; the graph is acyclic and ordered.
 */
typedef struct ZydisSourceNode_
{
    /** The node kind. */
    ZydisSourceNodeKind kind;
    /** Number of child node indices (0..3 for scalar nodes, up to 16 for array nodes). */
    ZyanU8 child_count;
    /** Child node indices. */
    ZyanU32 child[16];
    /** Previous-version node index for chained memory snapshots (zero otherwise). */
    ZyanU32 parent;
    /** Vector register id (0..31), region id, or mask register id depending on the kind. */
    ZyanU8 reg_id;
    /** Lane index, rank prefix width, or rank-equality constant depending on the kind. */
    ZyanU8 lane;
    /** Mask bit index. */
    ZyanU8 bit;
    /** Shift immediate for @ref ZYDIS_SRC_NODE_MASK_SHIFT. */
    ZyanU8 shift;
    /** Generic flag word (mask constant value, shift direction). */
    ZyanU8 flags;
    /** Memory cell id, or the global base cell of a memory snapshot / select node. */
    ZyanU32 cell_id;
} ZydisSourceNode;

/**
 * A memory region: a non-wrapping, four-byte aligned virtual address range.
 */
typedef struct ZydisSourceMemoryRegion_
{
    /** Inclusive start virtual address (four-byte aligned). */
    ZyanU64 base;
    /** Length in bytes (a positive multiple of four). */
    ZyanU64 size;
} ZydisSourceMemoryRegion;

/**
 * Tunable resource limits. Passing zero for a field selects the corresponding default.
 */
typedef struct ZydisSourceLimits_
{
    /** Maximum number of graph nodes. */
    ZyanU32 max_nodes;
    /** Maximum number of recorded instruction states. */
    ZyanU32 max_states;
    /** Maximum number of memory regions. */
    ZyanU32 max_regions;
} ZydisSourceLimits;

/**
 * Opaque handle to a self-contained provenance expression graph and its version tables.
 */
typedef struct ZydisSourceGraph_ ZydisSourceGraph;

/**
 * Result of evaluating a data node with concrete entry-mask values.
 */
typedef struct ZydisSourceEvalResult_
{
    /** `ZYAN_TRUE`, if the expression deterministically evaluates to zero. */
    ZyanBool is_zero;
    /** Valid when `is_zero` is false and the value resolves to a single leaf. */
    ZyanBool is_leaf;
    /** Leaf kind (one of the vector/mask/memory leaf kinds) when `is_leaf` is true. */
    ZydisSourceNodeKind leaf_kind;
    /** Register id for vector/mask leaves. */
    ZyanU8 leaf_reg_id;
    /** Lane for vector leaves, bit index for mask leaves. */
    ZyanU8 leaf_lane;
    /** Cell id for memory leaves. */
    ZyanU32 leaf_cell_id;
} ZydisSourceEvalResult;

/* ============================================================================================== */
/* Construction and destruction                                                                   */
/* ============================================================================================== */

/**
 * Creates an empty source graph.
 *
 * @param   regions Pointer to an array of non-overlapping, aligned memory regions (may be `NULL`
 *                  when `region_count` is zero).
 * @param   region_count Number of regions.
 * @param   limits  Resource limits, or `NULL` for the defaults.
 * @param   graph   Receives the newly created graph.
 *
 * @return  A zyan status code. @ref ZYDIS_STATUS_SRC_MEMORY_RANGE on invalid regions,
 *          @ref ZYDIS_STATUS_SRC_LIMIT when the region count exceeds the configured bound.
 *
 * The graph owns all its storage and keeps no reference to `regions` after the call returns.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphCreate(const ZydisSourceMemoryRegion* regions,
    ZyanUSize region_count, const ZydisSourceLimits* limits, ZydisSourceGraph** graph);

/**
 * Destroys the graph and releases all memory it owns.
 *
 * @param   graph   The graph, or `NULL` (the call is a no-op in that case).
 */
ZYDIS_EXPORT void ZydisSourceGraphDestroy(ZydisSourceGraph* graph);

/**
 * Decodes one instruction and appends its effect to the graph.
 *
 * @param   graph           The graph.
 * @param   buffer          The instruction bytes (straight-line x86-64 code).
 * @param   length          Number of available bytes in `buffer`.
 * @param   runtime_address The virtual address of the instruction (used for RIP-relative math).
 * @param   consumed        Receives the number of instruction bytes consumed (may be `NULL`).
 *
 * @return  A zyan status code. On any failure the graph is left exactly as it was before the call.
 *
 * @retval ZYDIS_STATUS_SRC_UNSUPPORTED  The mnemonic/shape is not supported. Query the failing
 *                                       byte offset with @ref ZydisSourceGraphGetLastOffset.
 * @retval ZYDIS_STATUS_SRC_ADDRESSING   An unsupported memory addressing mode was encountered.
 * @retval ZYDIS_STATUS_SRC_MEMORY_RANGE A constant memory address escapes every supplied region or
 *                                       is misaligned.
 * @retval ZYDIS_STATUS_SRC_LIMIT        A resource limit was reached.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphAppend(ZydisSourceGraph* graph, const void* buffer,
    ZyanUSize length, ZyanU64 runtime_address, ZyanUSize* consumed);

/* ============================================================================================== */
/* Introspection                                                                                  */
/* ============================================================================================== */

/**
 * Returns the byte offset (relative to the buffers passed to @ref ZydisSourceGraphAppend) of the
 * last failed instruction, or a negative value when the last append succeeded.
 */
ZYDIS_EXPORT ZyanI64 ZydisSourceGraphGetLastOffset(const ZydisSourceGraph* graph);

/**
 * Returns the number of nodes currently stored in the graph.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetNodeCount(const ZydisSourceGraph* graph,
    ZyanUSize* count);

/**
 * Returns the number of successfully appended instructions (states).
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetStateCount(const ZydisSourceGraph* graph,
    ZyanUSize* count);

/**
 * Copies the node with the given index into `node_out`.
 *
 * @return  @ref ZYAN_STATUS_OUT_OF_RANGE when `index` is not a valid node index.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetNode(const ZydisSourceGraph* graph, ZyanU32 index,
    ZydisSourceNode* node_out);

/**
 * Returns the node index producing mask register `reg_id` bit `bit` after instruction state
 * `state` (0-based; state zero is the entry state).
 *
 * The returned index is always a mask-bit node. `bit` values outside 0..15 yield
 * @ref ZYAN_STATUS_OUT_OF_RANGE. Mask writes define all 16 low bits; higher conceptual bits are
 * zero and read back as a constant-zero node.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetMaskNode(const ZydisSourceGraph* graph,
    ZyanUSize state, ZyanU8 reg_id, ZyanU8 bit, ZyanU32* node_index);

/**
 * Returns the node index producing vector register `reg_id` lane `lane` after state `state`.
 *
 * Lanes 0..15 always have a defined node; lanes above the last written width resolve to a zero
 * node.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetVectorNode(const ZydisSourceGraph* graph,
    ZyanUSize state, ZyanU8 reg_id, ZyanU8 lane, ZyanU32* node_index);

/**
 * Maps the virtual address of a four-byte cell to its global cell id.
 *
 * @return  @ref ZYDIS_STATUS_SRC_MEMORY_RANGE when the address is not an aligned cell inside a
 *          supplied region.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphMemoryCell(const ZydisSourceGraph* graph, ZyanU64 address,
    ZyanU32* cell_id);

/**
 * Resolves a global cell id after state `state` to the value node currently stored there.
 *
 * Region versions are chained, so overlapping stores and offset loads always forward from the
 * latest version; cells never written evaluate to their @ref ZYDIS_SRC_NODE_MEMORY_LEAF node.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphGetMemoryNode(const ZydisSourceGraph* graph,
    ZyanUSize state, ZyanU32 cell_id, ZyanU32* node_index);

/* ============================================================================================== */
/* Repeated evaluation with concrete entry masks                                                  */
/* ============================================================================================== */

/**
 * Evaluates a mask-bit node under a concrete assignment of the entry mask registers.
 *
 * @param   graph       The graph.
 * @param   node_index  A mask-bit node index.
 * @param   entry_masks Eight 16-bit values; `entry_masks[k]` is the concrete value of entry
 *                      mask register `Kk`. `K0` is only consulted when `K0` is used as an ordinary
 *                      mask-register operand by a K instruction; vector masking with `K0` means
 *                      "all selected" and never reads these bits.
 * @param   value       Receives the bit value (0 or 1).
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphEvalMask(const ZydisSourceGraph* graph, ZyanU32 node_index,
    const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS], ZyanU8* value);

/**
 * Evaluates a data-producing node (lane or memory cell) under a concrete entry-mask assignment.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphEvalLane(const ZydisSourceGraph* graph, ZyanU32 node_index,
    const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS], ZydisSourceEvalResult* result);

/**
 * Convenience wrapper: evaluates one memory cell after state `state` under a concrete assignment.
 */
ZYDIS_EXPORT ZyanStatus ZydisSourceGraphEvalMemory(const ZydisSourceGraph* graph, ZyanUSize state,
    ZyanU32 cell_id, const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS],
    ZydisSourceEvalResult* result);

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_SYMBOL_SOURCES_H */
