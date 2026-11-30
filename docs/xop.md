# AMD XOP support in diStorm

This note describes the subset of the AMD XOP instruction set that the
handwritten decoder in `src/xop.c` understands, how the bytes are interpreted,
and the operand order exposed through the public `_DInst` model.

The decoder only **reads** bytes. It never executes machine code and does not
require the host processor to support XOP. The same `_DInst` results feed
`distorm_decompose`, `distorm_decode` and `distorm_format`, so structural
decomposition, legacy text decoding and formatting always describe one
instruction; there is no separate string-only entry point.

## Supported instructions and modes

Only 32-bit (`Decode32Bits`) and 64-bit (`Decode64Bits`) modes are supported.
In 16-bit mode (`Decode16Bits`) the XOP escape is not recognized at all and the
previous behavior (invalid byte handling) is preserved.

| Instruction | Escape map | Opcode | Forms | Vector length |
|-------------|-----------:|-------:|-------|---------------|
| `VPCMOV` | 8 | `A2` | register / memory, W selects source placement | 128 and 256 bit |
| `VPPERM` | 8 | `A3` | register / memory, W selects source placement | 128 bit |
| `VPROTB` | 9 / 8 | `90` / `C0` | vector count / imm8 count | 128 bit |
| `VPROTW` | 9 / 8 | `91` / `C1` | vector count / imm8 count | 128 bit |
| `VPROTD` | 9 / 8 | `92` / `C2` | vector count / imm8 count | 128 bit |
| `VPROTQ` | 9 / 8 | `93` / `C3` | vector count / imm8 count | 128 bit |

Every supported encoding uses `pp = 00`. Other XOP map/opcode combinations,
illegal `W`/`L` combinations, and the reserved immediate VPROT encodings are
rejected and continue through the existing invalid-byte path; they never leave
a half-filled `_DInst`.

## The 0x8F escape and the POP overlap

The XOP escape is the three-byte sequence `8F ib1 ib2`. Byte `0x8F` is also the
ordinary `POP r/m16/m32/m64` opcode. It is treated as an XOP prefix **only**
when the low five bits of `ib1` (the map selector) are 8 or higher:

- low five bits < 8: normal `POP` decoding, untouched;
- low five bits 8..31: XOP escape, which is only accepted for the map/opcode
  pairs listed above.

A REX prefix immediately before `0x8F` carries no meaning for XOP (the escape
byte supplies its own inverted R/X/B fields) and is ignored; the VEX prefixes
`C4`/`C5` cannot be combined with the XOP escape. Legacy prefixes (`66`, `F2`,
`F3`, segment overrides, `67`) may still precede the escape; `67` changes the
effective address size exactly as it does for ordinary instructions.

## Fields of the escape

```
8F  |~R|~X|~B| map(5)|   |W| ~vvvv |L|pp|
```

- `map` selects map 8 or map 9.
- `W` selects source placement for `VPCMOV` and `VPPERM`, and distinguishes
  the two VPROT forms. In 32-bit mode `W` is still honored; only the R/X/B
  extension bits are unavailable there.
- `L = 1` selects 256-bit vectors for `VPCMOV`; `VPPERM` and the VPROT family
  require `L = 0`.
- The inverted `vvvv` field names a vector register.
- R/X/B extend ModRM.reg, the SIB index and ModRM.r/m (and the addressing
  fields) to registers 8..15 in 64-bit mode.

## Operand order (Intel syntax)

All operands are stored in Intel order: destination first, then sources. Each
operand keeps its normal `type`/`index`/`size`; memory operands use `O_SMEM`/
`O_MEM` with accurate `base`, `scale`, `disp`/`dispSize`, segment and
`FLAG_RIP_RELATIVE`. `usedRegistersMask` and `FLAG_DST_WR` reflect the operands
that are actually present.

### VPCMOV

`VPCMOV dest, src1, src2, src3`

- `dest` is ModRM.reg, `src1` is the `vvvv` register.
- `W = 0`: `src2` is ModRM (register or memory), `src3` is the vector register
  in the **high nibble of the trailing byte**.
- `W = 1`: `src3` is ModRM (register or memory), `src2` is the trailing-byte
  register. The memory operand therefore moves between source slots as a real
  field, not merely as text.

The trailing byte is consumed only after ModRM, SIB and any displacement, so
the following instruction never loses alignment. Its high nibble is a register
selector, never a displayed immediate.

### VPPERM

`VPPERM dest, src1(vvvv), src2, src3`

Four 128-bit operands. It uses the **same W-controlled source swap as
VPCMOV**: with `W = 0` the ModRM operand (register or m128) is `src2` and the
trailing-byte register is `src3`; with `W = 1` they exchange places. The
trailing byte's high nibble is always a register selector, never an immediate,
and `L` must be zero.

### VPROTB/W/D/Q

- Immediate form (map 8, opcodes `C0..C3`, `W = 0`, `vvvv = 0000`):
  `VPROTx dest, src(ModRM reg/m128), imm8`. The final byte is a genuine `O_IMM`
  immediate kept in `di->imm`.
- Vector-count form (map 9, opcodes `90..93`):
  `VPROTx dest, src(ModRM reg/m128), count(vvvv)`. The count is a vector
  register; there is no immediate byte.

## Examples

```text
8F E8 60 A2 E2 10                VPCMOV XMM4, XMM3, XMM2, XMM1
8F E8 60 A2 27 10                VPCMOV XMM4, XMM3, [RDI], XMM1      ; W=0
8F C8 E8 A2 20 10                VPCMOV XMM4, XMM2, XMM1, [R8]       ; W=1
8F E8 64 A2 E2 10                VPCMOV YMM4, YMM3, YMM2, YMM1
8F E8 60 A3 E2 10                VPPERM XMM4, XMM3, XMM2, XMM1
8F 68 A8 A3 58 40 90             VPPERM XMM11, XMM10, XMM9, [RAX+0x40]    ; W=1
8F E8 78 C0 E2 09                VPROTB XMM4, XMM2, 0x9
8F E9 70 90 E2                   VPROTB XMM4, XMM2, XMM1
8F 09 00 90 34 AC                VPROTB XMM14, [R12+R13*4], XMM15
65 8F E8 78 C2 2D 00 00 00 00 07 VPROTD XMM5, GS:[RIP], 0x7
```

The first example is the canonical six-byte `VPCMOV` used by the contract
tests.
