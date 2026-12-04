# rp++: a fast ROP gadget finder for PE/ELF/Mach-O x86/x64/ARM/ARM64 binaries

![Builds](https://github.com/0vercl0k/rp/workflows/Builds/badge.svg)

## Overview

**rp++** or **rp** is a C++ [ROP](https://en.wikipedia.org/wiki/Return-oriented_programming) gadget finder for [PE](https://docs.microsoft.com/en-us/windows/win32/debug/pe-format)/[ELF](https://en.wikipedia.org/wiki/Executable_and_Linkable_Format)/[Mach-O](https://en.wikipedia.org/wiki/Mach-O) executables and x86/x64/ARM/ARM64 architectures.

<p align='center'>
<img src='pics/rp.gif'>
</p>

## Finding ROP gadgets

To find ROP gadget you need to specify a file with the `--file` / `-f` option and use the `--rop` / `-r` option specifying the maximum the number of instructions in the gadget:

<p align='center'>
<img src='pics/rp-r.gif'>
</p>

You can customize the base address of the module with the `--va` option (if you pass a base of `0`, then you get relative offsets) and you can also use the `--raw` option to analyze raw code dumps.

## Finding pointers

Oftentimes when building ROP chains, you might need to find pointers to integers with specific values. To look for those, you can use the `--search-int` option like in the below:

<p align='center'>
<img src='pics/rp-sint.gif'>
</p>

Other times, you might need to find pointers to specific strings. To look for those, you can use the `--search-hexa` option like in the below:

<p align='center'>
<img src='pics/rp-shexa.gif'>
</p>

You can also use the `--va` option to specify your own base address.

## Planning an x64 load chain (`--chain`)

Beyond listing gadgets, rp++ can plan an x64 load chain without ever executing
machine code. Pass a line-oriented plan file with `--chain <plan>`; the normal
gadget search still runs and the planner only re-decodes addresses that the
production searcher found, classifying instructions from the disassembler's
operand structures rather than matching disassembly text. A JSON document is
printed on stdout (diagnostics go to stderr).

```
goal rdi 0x1122334455667788   # required final register value (repeatable)
keep rbx                      # keep the register's entry value (repeatable)
value 0x4141414141414141      # a constant allowed in payload words (1..8 unique)
terminal 0xdeadbeefcafebabe   # final return address (exactly one)
bad 00 0a                     # forbidden payload bytes (optional)
max_gadgets 0x4               # 0x1..0x6 (exactly one)
max_states 0x186a0            # 0x1..0x30d40 (exactly one)
```

Supported gadget operations are `POP r64` (never RSP), `MOV r64,r64`,
`XCHG r64,r64`, same-register `XOR` clears, `MOV r32,imm32` (the 32-bit write
zeroes the high half), `NOP`, non-negative 8-byte-aligned `ADD RSP,imm` and
near `RET` / `RET imm16`. A fragment containing any other instruction (or an
internal branch) does not participate. Search results minimize gadget count,
then payload size, then the lexicographic order of the payload word sequence;
the status is `ok`, `no_solution` or `budget_exhausted`. The same interface is
available to embedders through `src/rp/chain.hpp`.

## Build

You can find shell scripts in [src/build](src/build) for every supported platforms; below is the Linux example:

```
src/build$ chmod u+x ./build-release.sh && ./build-release.sh
-- The C compiler identification is GNU 9.3.0
-- The CXX compiler identification is GNU 9.3.0
[...]
[16/16] Linking CXX executable rp-lin-x64
```

## Authors

* Axel '[0vercl0k](https://twitter.com/0vercl0k)' Souchet
