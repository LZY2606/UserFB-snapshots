# x86 emulation library

libx86emu is a small library to emulate x86 instructions. The focus here is not a complete emulation (go for qemu for this) but to cover enough for typical firmware blobs.

At the moment 'regular' 32-bit instructions are covered together with basic protected mode support.

Not done are fpu, mmx, or any of the other instruction set extensions.

The library lets you

  - intercept any memory access or directly map real memory ranges
  - intercept any i/o access, map real i/o ports, or block any real i/o
  - intercept any interrupt
  - provides hook to run after each instruction
  - recognizes a special x86 instruction that can trigger logging
  - has integrated logging to
    - trace code execution, including register content and decoded instruction
    - trace memory and i/o accesses
    - provide statistics about accessed memory locations, i/o ports, and interrupts

## Major versions

Programs should generally work fine with newer library versions without any changes (except re-compiling).

### Version 3

Extend API to include CPUID and MSR handlers.

### Version 2

Essentially the same API as version 1. The major difference is that version 2 is re-entrant (no global state variable).

### Version 1

Version 1 relies internally on a global variable `x86emu` holding the emulator state. It has been eliminated in version 2.

## Downloads

Get the latest version from the [openSUSE Build Service](https://software.opensuse.org/package/libx86emu).

## Examples

Have a look at this minimalistic [demo](demo/x86emu-demo.c) program.

The library is used by [hwinfo](https://github.com/openSUSE/hwinfo) to emulate Video BIOS (VBE) calls.

## API functions

### x86emu_new

Create new emulation object

    x86emu_t *x86emu_new(unsigned def_mem_perm, unsigned def_io_perm);

def_mem_perm are the default permissions for memory accesses, def_io_perm for io. See
x86emu_set_perm(), x86emu_set_io_perm().

Free object later with x86emu_done().

### x86emu_done

Delete emulation object

    x86emu_t *x86emu_done(x86emu_t *emu);

Frees all memory; returns NULL;

### x86emu_clone

Clone emulation object

    x86emu_t *x86emu_clone(x86emu_t *emu);

Creates a copy of emu. Free the copy later with x86emu_done().

### x86emu_reset

Reset cpu state

    void x86emu_reset(x86emu_t *emu);

Does a normal cpu reset (clear registers, set cs:eip).

### x86emu_run

Start emulation

    unsigned x86emu_run(x86emu_t *emu, unsigned flags);

Flags:

    X86EMU_RUN_TIMEOUT
    X86EMU_RUN_MAX_INSTR
    X86EMU_RUN_NO_EXEC
    X86EMU_RUN_NO_CODE
    X86EMU_RUN_LOOP

* `X86EMU_RUN_TIMEOUT`: set `emu->timeout` to max. seconds to run.
* `X86EMU_RUN_MAX_INSTR`: set `emu->max_instr` to max. instructions to emulate.

Return value indicates why `x86emu_run()` stopped (see flags).

### x86emu_stop

Stop emulation

    void x86emu_stop(x86emu_t *emu);

Use this function in callbacks (e.g. interrupt handler) to tell the emulator
to stop. The emulator returns from `x86emu_run()` when the current instruction
has been finished.

### x86emu_set_log

Set log buffer

    void x86emu_set_log(x86emu_t *emu, char *buffer, unsigned buffer_size, x86emu_flush_func_t flush);
    typedef void (* x86emu_flush_func_t)(x86emu_t *emu, char *buf, unsigned size);

If the log buffer is full, `flush()` is called (if not NULL). The buffer is freed in `x86emu_done()`.

The log buffer must be larger than 1024 bytes.

### x86emu_log

Write to log

    void x86emu_log(x86emu_t *emu, const char *format, ...) __attribute__ ((format (printf, 1, 2)));


### x86emu_clear_log

Clear log

  unsigned x86emu_clear_log(x86emu_t *emu, int flush);

Clear log buffer. If flush != 0, write current log via flush() function (see x86emu_set_log()).

Returns buffer size.

### x86emu_dump

Dump emulator state

  void x86emu_dump(x86emu_t *emu, int flags);

Flags:

    X86EMU_DUMP_REGS
    X86EMU_DUMP_MEM
    X86EMU_DUMP_ACC_MEM
    X86EMU_DUMP_INV_MEM
    X86EMU_DUMP_ATTR
    X86EMU_DUMP_ASCII
    X86EMU_DUMP_IO
    X86EMU_DUMP_INTS
    X86EMU_DUMP_TIME

Writes emulator state to log.

### x86emu_set_perm

Memory permissions

    void x86emu_set_perm(x86emu_t *emu, unsigned start, unsigned end, unsigned perm);

`perm` is a bitmask of:

    X86EMU_PERM_R
    X86EMU_PERM_W
    X86EMU_PERM_X
    X86EMU_PERM_VALID
    X86EMU_ACC_R
    X86EMU_ACC_W
    X86EMU_ACC_X
    X86EMU_ACC_INVALID

* `X86EMU_PERM_{R,W,X}`: memory is readable, writable, executable
* `X86EMU_PERM_VALID`: memory has been initialized (say, been written to)
* `X86EMU_ACC_{R,W,X}`: memory has been read, written, executed
* `X86EMU_ACC_INVALID`: there was an invalid access (e.g. tried to read but not readable)

### x86emu_set_page

Direct memory access

    void x86emu_set_page(x86emu_t *emu, unsigned offset, void *address);

Map memory area of `X86EMU_PAGE_SIZE` size at address into emulator at offset. offset
must be `X86EMU_PAGE_SIZE` aligned, address needs not.

Memory permissions still apply (via `x86emu_set_perm()`).

If address is NULL, switch back to emulated memory.

### x86emu_set_io_perm

io permissions

    void x86emu_set_io_perm(x86emu_t *emu, unsigned start, unsigned end, unsigned perm);

`perm`: see `x86emu_set_perm()`.

### x86emu_reset_access_stats

Reset memory access statistics

    void x86emu_reset_access_stats(x86emu_t *emu);

Resets the `X86EMU_ACC_*` bits for the whole memory (see `x86emu_set_perm()`).

### x86emu_set_code_handler

Execution hook

    x86emu_code_handler_t x86emu_set_code_handler(x86emu_t *emu, x86emu_code_handler_t handler);
    typedef int (* x86emu_code_handler_t)(x86emu_t *emu);

If defined, the function is called before a new instruction is decoded and
emulated. If logging is enabled the current cpu state has already been
logged. If the function returns a value != 0, the emulation is stopped.

### x86emu_set_intr_handler

Set interrupt handler

    x86emu_intr_handler_t x86emu_set_intr_handler(x86emu_t *emu, x86emu_intr_handler_t handler);
    typedef int (* x86emu_intr_handler_t)(x86emu_t *emu, u8 num, unsigned type);

type:

    INTR_TYPE_SOFT
    INTR_TYPE_FAULT

and bitmask of:

    INTR_MODE_RESTART
    INTR_MODE_ERRCODE

If defined, the interrupt handler is called at the start of the interrupt
handling procedure. The handler should return 1 to indicate the interrupt
handling is complete and the emulator can skip its own interrupt processing
or 0 to indicate the emulator should continue with normal interrupt processing.

### x86emu_set_memio_handler

Set alternative callback function that handles memory and io accesses

    x86emu_memio_handler_t x86emu_set_memio_handler(x86emu_t *emu, x86emu_memio_handler_t handler);

    typedef unsigned (* x86emu_memio_handler_t)(x86emu_t *emu, u32 addr, u32 *val, unsigned type);

type: one of

    X86EMU_MEMIO_8
    X86EMU_MEMIO_16
    X86EMU_MEMIO_32
    X86EMU_MEMIO_8_NOPERM

and one of:

    X86EMU_MEMIO_R
    X86EMU_MEMIO_W
    X86EMU_MEMIO_X
    X86EMU_MEMIO_I
    X86EMU_MEMIO_O

Returns old function.

### x86emu_set_cpuid_handler

Execution hook

    x86emu_cpuid_handler_t x86emu_set_cpuid_handler(x86emu_t *emu, x86emu_cpuid_handler_t handler);
    typedef void (* x86emu_cpuid_handler_t)(x86emu_t *emu);

Set a callback function that handles the CPUID instruction.
Allows the user to use the host's CPUID or provide a custom implementation
to emulate a specific CPU.

Returns old function.

There's no default implementation. Without the handler installed the programm
will raise an #UD exception.

### x86emu_set_rdmsr_handler

Execution hook

    x86emu_rdmsr_handler_t x86emu_set_rdmsr_handler(x86emu_t *emu, x86emu_rdmsr_handler_t handler);
    typedef void (* x86emu_rdmsr_handler_t)(struct x86emu_s *);

Set alternative callback function that handles the RDMSR instruction.
Allows the user to use the host's MSR or provide a custom implementation
to emulate a specific platform.

Returns old function.

The default callback function uses the *msr* array in the *x86emu_t* structure
to read MSRs from and updates the *msr_perm* array.

### x86emu_set_wrmsr_handler

Execution hook

    x86emu_wrmsr_handler_t x86emu_set_wrmsr_handler(x86emu_t *emu, x86emu_wrmsr_handler_t handler);
    typedef void (* x86emu_wrmsr_handler_t)(struct x86emu_s *);

Set alternative callback function that handles the WRMSR instruction.
Allows the user to use the host's MSR or provide a custom implementation
to emulate a specific platform.

Returns old function.

The default callback function uses the *msr* array in the *x86emu_t* structure
to write MSRs to and updates the *msr_perm* array.

### x86emu_intr_raise

Raise an interrupt

    void x86emu_intr_raise(x86emu_t *emu, u8 intr_nr, unsigned type, unsigned err);

The interrupt is handled before the next instruction. For type see
`x86emu_set_intr_func()`; if `INTR_MODE_ERRCODE` is set, err is the error
code pushed to the stack.

### memory access functions

    unsigned x86emu_read_byte(x86emu_t *emu, unsigned addr);
    unsigned x86emu_read_byte_noperm(x86emu_t *emu, unsigned addr);
    unsigned x86emu_read_word(x86emu_t *emu, unsigned addr); 
    unsigned x86emu_read_dword(x86emu_t *emu, unsigned addr);
    void x86emu_write_byte(x86emu_t *emu, unsigned addr, unsigned val); 
    void x86emu_write_byte_noperm(x86emu_t *emu, unsigned addr, unsigned val); 
    void x86emu_write_word(x86emu_t *emu, unsigned addr, unsigned val); 
    void x86emu_write_dword(x86emu_t *emu, unsigned addr, unsigned val);

Convenience functions to access emulator memory. Memory access restrictions
(see `x86emu_set_perm()`) apply except for `x86emu_*_noperm()` which do not
check permissions.

### x86emu_set_seg_register

Set segment register

    void x86emu_set_seg_register(x86emu_t *emu, sel_t *seg, u16 val);
    R_CS_SEL, R_DS_SEL, R_ES_SEL, R_FS_SEL, R_GS_SEL, R_SS_SEL

Example:

  x86emu_set_seg_register(emu, emu->x86.R_CS_SEL, 0x7c0);


## Schedulable external IRQ replay (real mode)

The library now ships an opt-in, deterministic scheduler for external
maskable interrupts.  It runs **inside the real execution loop**
(`x86emu_run_loop()` in `decode.c`, shared by `x86emu_run()` and
`x86emu_irq_run()`): events are delivered through the existing real-mode
IVT lookup, stack frame push (`PUSH FLAGS/CS/IP`), `IF`/`TF` clear and
`IRET` path — the test harness never patches `EIP` to fake a handler.

When the IRQ queue is not enabled (`emu->irq == NULL`, the default for
`x86emu_new()`), the loop and every opcode behave exactly as before; the
original `task_support/baseline.c` still passes unchanged.

### Event queue and logical clock

An event is the triple `{ due, vector, id }` (public type
`x86emu_irq_event_t`):

* `due` is the zero-based **logical commit count** at/after which the
  event may be delivered.  The clock starts at `0` and persists across
  `x86emu_irq_run()` calls.
* `id` must be unique among queued events; ids are only used to identify
  deliveries.
* Events are copied into a per-emulator dynamic array.  Selection is by
  smallest `due`; ties keep enqueue order (stable).  Each event is
  delivered exactly once and then removed.
* Counting rules (a "commit unit"):
  - every ordinary instruction adds `1` after it commits;
  - `REP MOVS/STOS/LODS/CMPS/SCAS` adds `1` **per completed element**,
    so an IRQ can be taken between elements with the partial state
    (done reads/writes and index updates kept, remaining `CX/ECX`
    visible);
  - a zero-count `REP` counts as one no-op unit;
  - interrupt delivery itself is not counted; instructions inside an IRQ
    handler are counted normally.
* Before the next commit unit the queue is polled.  If `IF=0` (or the
  IA-32 interrupt window is still open), the event stays queued: it is
  neither dropped nor does the library force `IF`.
* Delivery of a mid-`REP` IRQ pushes a return `CS:IP` pointing at the
  **REP prefix** (so `IRET` re-executes the remaining repeat with the
  surviving count); if the repeat already ended by count or
  `REPE/REPNE` condition, the return address is the following
  instruction.  `IRET` restores `IF`; backlogged events are delivered at
  the next boundary.

### Interrupt window (IA-32 restart semantics)

* `STI` opens the one-instruction window only when `IF` transitions
  `0 -> 1`.  A second `STI` with `IF` already set opens no new window, so
  `STI; STI` cannot defer a pending IRQ past the third instruction.
* A successful `MOV SS` or `POP SS` also opens the window.
* The window is consumed by the commit of the next ordinary instruction;
  if that instruction is a `REP`, the first successfully committed
  element is the consumption/delivery boundary (not the end of the whole
  repeat); the zero-count `REP` no-op boundary consumes it as well.
* A still-open window meeting another `MOV SS`/`POP SS` is the
  uncommitted chained-SS case: `x86emu_irq_run()` returns
  `X86EMU_IRQ_R_SS_CHAIN` **before** the second SS load's side effects
  (SS/SP unchanged).  The delayed-CLI/SS behavior of individual CPUs is
  not modeled beyond this committed rule.
* Ordinary `INT` instructions and raised exceptions keep their existing
  priority and path; the external queue never masks them.

### C API

```c
#define X86EMU_IRQ_OK             0
#define X86EMU_IRQ_EINVAL         1
#define X86EMU_IRQ_ENOMEM         2
#define X86EMU_IRQ_DUP_ID         3
#define X86EMU_IRQ_UNSUPPORTED    4   /* protocol is real-mode only */

#define X86EMU_IRQ_R_BUDGET       1u  /* per-run commit-unit budget used up */
#define X86EMU_IRQ_R_STOP         2u  /* explicit x86emu_stop() */
#define X86EMU_IRQ_R_HLT_WAIT     3u  /* HLT committed, no wakeable event */
#define X86EMU_IRQ_R_SS_CHAIN     4u  /* MOV SS/POP SS with open SS window */
#define X86EMU_IRQ_R_UNSUPPORTED  5u
#define X86EMU_IRQ_R_ERROR        6u

typedef struct { u64 due; u64 id; unsigned vector; } x86emu_irq_event_t;

int      x86emu_irq_enable(x86emu_t *emu);
int      x86emu_irq_queue_add(x86emu_t *emu, const x86emu_irq_event_t *event);
int      x86emu_irq_add(x86emu_t *emu, u64 due, unsigned vector, u64 id);

unsigned x86emu_irq_run(x86emu_t *emu, u64 budget);
u64      x86emu_irq_clock(const x86emu_t *emu);
unsigned x86emu_irq_queued(const x86emu_t *emu);
unsigned x86emu_irq_delivered(const x86emu_t *emu);
u64      x86emu_irq_last_id(const x86emu_t *emu);
unsigned x86emu_irq_last_vector(const x86emu_t *emu);
unsigned x86emu_irq_last_reason(const x86emu_t *emu);
```

`x86emu_irq_run(emu, budget)` executes at most `budget` commit units for
**that run** and returns one of the `X86EMU_IRQ_R_*` reasons.  Budget
exhaustion has priority over event delivery: when the cap is reached at a
boundary the call returns `X86EMU_IRQ_R_BUDGET` without delivering; the
full state (registers, partial `REP` continuation, window flag, clock,
queue) is preserved, and a later call with a fresh budget first services
events that were already allowed.  `x86emu_stop()` (e.g. from a callback)
always terminates the run with `X86EMU_IRQ_R_STOP` and is never
auto-woken by queued events.  `HLT` with `IF=1` and queued events advances
the logical clock to the earliest event's `due`, delivers it and resumes
after the HLT; with no wakeable event it returns `X86EMU_IRQ_R_HLT_WAIT`
instead of busy-looping (a later run with newly added events wakes the
parked HLT).

Invalid arguments, duplicate ids or allocation failure leave the queue
unchanged (no partial enqueue).  In protected mode (`CR0.PE=1`) enable,
enqueue and run all return `X86EMU_IRQ_UNSUPPORTED` /
`X86EMU_IRQ_R_UNSUPPORTED`; the protocol is implemented for real mode
only (16/32-bit operand/address prefixes inside real mode are supported).

Queue state is deep-copied by `x86emu_clone()` (clone and original have
independent queues) and cleared by `x86emu_reset()` and freed by
`x86emu_done()`.

### In-memory replay routine and regression suite

The C in-memory replay routine and the regression table live in
`tests/irq_replay.c` (no Python or network service).  It assembles a
real-mode environment in emulator memory (code, source/destination
buffers, IVT, and a hand-written recorder IVT handler at `0x4000` that
records vector, remaining `CX/SI/DI`, pushed return `CS:IP`, flags and a
target-buffer snapshot into a record area at `0x5000`).  The required
minimal trace is `IF=1; CX=4; REP MOVSB` with event `{due=2,
vector=0x30}`: the recorder sees two bytes copied, `CX=2` and return
`CS:IP = REP` start; after `IRET` all four bytes are copied exactly once.
The explicit control `IF=0; STI; REP MOVSB; CX=4; due=1` is replayed both
with a full budget and with budgets `1 + 1 + rest`; both deliver before
the second element with identical records (`CX=3`, one byte written).

Build and run the grouped assertions:

```sh
bash task_support/run.sh target
```

This compiles `task_support/driver.c tests/irq_replay.c *.c` and runs the
cases grouped as `queue`, `windows`, `rep`, `lifecycle`; the script
requires each group to print a non-empty
`GROUP <group> cases=… checks=… COMPLETE` line and ends with
`TARGET_COMPLETE cases=…`.  The plain baseline (`bash task_support/run.sh`
or `bash task_support/run.sh baseline`) still builds and runs the original
`task_support/baseline.c` REP/IVT/IRET checks.

## Debug instruction

If the `X86EMU_TRACE_DEBUG` flags is set, the emulator interprets a special debug instruction:

    db 0x67, 0xeb, LEN, DATA...

which is basically a short jump with address size prefix (an instruction normally not
used). LEN is the size of DATA.

DATA can be:

    db 0x01
    db STRING

Print STRING to log. STRING is not 0-zerminated.

    db 0x02
    dd flags

Set trace flags.

    db 0x03
    dd flags

Clear trace flags.

    db 0x04
    dd flags

Dump emulator state. For flags, see `x86emu_dump()`.

    db 0x05

Reset memory access stats. See `x86emu_reset_access_stats()`.

## openSUSE Development

To build, simply run `make`. Install with `make install`.

Basically every new commit into the master branch of the repository will be auto-submitted
to all current SUSE products. No further action is needed except accepting the pull request.

Submissions are managed by a SUSE internal [jenkins](https://jenkins.io) node in the InstallTools tab.

Each time a new commit is integrated into the master branch of the repository,
a new submit request is created to the openSUSE Build Service. The devel project
is [system:install:head](https://build.opensuse.org/package/show/system:install:head/libx86emu).

`*.changes` and version numbers are auto-generated from git commits, you don't have to worry about this.

The spec file is maintained in the Build Service only. If you need to change it for the `master` branch,
submit to the
[devel project](https://build.opensuse.org/package/show/system:install:head/libx86emu)
in the build service directly.

Development happens exclusively in the `master` branch. The branch is used for all current products.

You can find more information about the changes auto-generation and the
tools used for jenkis submissions in the [linuxrc-devtools
documentation](https://github.com/openSUSE/linuxrc-devtools#opensuse-development).
