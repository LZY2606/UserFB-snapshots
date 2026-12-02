# Offline SFI contract

This is a deliberately small software fault isolation model, not a full x86 verifier. No guest code is executed. Trusted host setup supplies R14=CodeBase and R15=DataBase; both ranges are disjoint, do not wrap, and the data range is accessible. Other registers are unconstrained at every 32-byte bundle start.

Expose `include/Zydis/Sfi.h` and include it from the normal umbrella header. Define:

```c
typedef enum ZydisSfiReason_ {
 ZYDIS_SFI_SAFE, ZYDIS_SFI_DECODE, ZYDIS_SFI_BOUNDARY,
 ZYDIS_SFI_UNSUPPORTED, ZYDIS_SFI_RESERVED_WRITE,
 ZYDIS_SFI_DATA_WINDOW, ZYDIS_SFI_INDIRECT_TARGET
} ZydisSfiReason;
typedef struct ZydisSfiReport_ {
 ZyanBool safe;
 ZyanUSize offset;
 ZydisSfiReason reason;
 ZyanUSize instruction_count;
} ZydisSfiReport;
ZyanStatus ZydisSfiValidate(const ZyanU8* code, ZyanUSize length,
 ZyanU64 data_size, ZydisSfiReport** report);
void ZydisSfiFree(ZydisSfiReport* report);
```

Length must be a power of two in [32,65536]; data_size a power of two in [32,1073741824]. Null arguments or invalid sizes return ZYAN_STATUS_INVALID_ARGUMENT and set a supplied output pointer to null. Allocation failures return ZYAN_STATUS_NOT_ENOUGH_MEMORY with null output. A completed analysis, including unsafe or malformed guest code, returns ZYAN_STATUS_SUCCESS and an owned report. Free accepts null. Safe reports have reason SAFE and offset zero. The report does not borrow the input bytes.

Preflight decodes linearly in LONG_64/STACK_WIDTH_64. No instruction may cross a bundle. Every direct branch target must be an instruction start inside the range; relative arithmetic is signed and checked. A Jcc has taken and fallthrough edges; direct JMP has only its target; indirect JMP has no ordinary successors. Every other instruction falls through. A fallthrough beyond the last byte fails BOUNDARY. RET and CALL are not allowed. All bundle starts are roots, not merely offset zero. Reachable loops are legal; there is no iteration cutoff masquerading as success.

Preflight failures are determined by smallest offending instruction offset. If two reasons occur at that offset use DECODE, BOUNDARY, UNSUPPORTED, RESERVED_WRITE in that order. instruction_count counts successfully decoded instructions before the first undecodable byte, or all instructions when decoding completes. Decode all bytes before doing flow checks. Structural errors anywhere are errors even when the containing instruction is unreachable. Once preflight passes, find the least reachable offset violating data or indirect-target safety; DATA_WINDOW precedes INDIRECT_TARGET on a tie.

Supported forms use ordinary GPR aliases and normal default flags behavior. Allowed legacy operand-size/REX prefixes are interpreted by Zydis; LOCK, REP/REPE/REPNE, segment overrides, address-size override and vector/extended-GPR forms are unsupported. Ignore no operand: hidden writes to a reserved register also fail. R14/R15 and all aliases may be read but never written.

- MOV: register/register, register/immediate, and one explicit memory operand with scalar size 1,2,4,8 bytes. Memory-to-memory, segment/control/debug registers are unsupported.
- MOVZX: GPR destination, 8/16-bit GPR or memory source, destination wider than source.
- AND: GPR destination with immediate; XOR: same-width GPRs. ADD/SUB: GPR destination with same-width GPR or immediate.
- LEA: 64-bit GPR destination with ordinary 64-bit address operand. It never accesses memory. Only the special CodeBase form below yields pointer identity; other LEAs produce an unknown scalar.
- CMP/TEST: register/register or register/immediate, no explicit memory.
- NOP: no effective operation, including conventional multi-byte NOP addressing syntax; it never accesses memory.
- Ordinary Jcc: relative immediate. JMP: relative immediate or 64-bit GPR. No memory-indirect JMP, far transfers, LOOP or JRCXZ.

Each GPR state is either scalar mask M (all possible numeric values have no 1 bits outside M) or code-pointer mask M (CodeBase + offset, with offset having no 1 bits outside M). Scalar unknown is UINT64_MAX. At join, scalar/scalar combines by bitwise OR; pointer/pointer combines their offset masks by OR; mixed kinds become scalar unknown. Unreachable has no state. At every bundle root merge scalar unknown for each ordinary GPR, even if internal predecessors carry better facts. The reserved bases are trusted identities, not ordinary scalar or code-pointer register values. Reading a base through ordinary MOV gives unknown scalar.

For scalar values, reading a subregister selects its corresponding bits. Immediate values use the true destination width, including sign extension. MOV copies the source mask into the written slice; MOVZX additionally sets the upper destination bits to zero. A 32-bit GPR write always zeros the high 32 bits. 8/16-bit writes preserve the other bits; AH/BH/CH/DH address bits 8..15. Writing a slice of a tagged code pointer first loses its identity and treats its old scalar bits as unknown, then applies the normal slice write. Only full 64-bit MOV of a tagged pointer preserves its identity. AND clears bits excluded by the width-correct immediate. XOR of exactly the same architectural register slice yields zero; other XOR, ADD and SUB make the written slice unknown. These deliberately conservative rules apply even to ADD zero. CMP, TEST, NOP and branches preserve register facts; Jcc does not refine them from flags.

A memory access must be ordinary 64-bit `[r15 + index + disp]`, scale 1, displacement >=0, no segment override. An omitted index means zero. An index must be a scalar GPR64; tagged pointers are not data offsets. Accept iff its mask M satisfies M+disp+access_bytes <= data_size, checked without arithmetic wrap. The access width comes from the memory operand, not the destination width of MOVZX. No negative displacement proof is required by this model.

LEA yields a code pointer only for exact 64-bit `[r14 + index]`, scale1 and displacement0, with an ordinary GPR64 scalar index whose mask is less than length and has its low five bits clear. Its destination receives pointer identity plus that offset mask. LEA using an already tagged index is not this form. Only a tagged register with those offset bounds and alignment proves an indirect JMP safe. A scalar AND-masked integer alone is insufficient, as is a tagged pointer after a narrow write. No actual CodeBase value is needed.

Solve the graph to a fixed point before choosing flow errors. Do not report a temporarily unsafe state before later safe predecessors have been processed, and do not keep a temporarily safe result after a clobbering predecessor joins. The answer is independent of queue ordering. Reports are proofs within this specified abstract model; a rejection need not be a concrete exploit.
