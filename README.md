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


## Schedulable external maskable IRQ replay (real mode)

The library can additionally replay a *scheduled* external IRQ stream
inside the real execution loop: events `{due, vector, id}` are copied
into a per-emulator queue and delivered through the existing real-mode
IVT / push-frame / `IRET` path — the caller never rewrites EIP to fake
a handler jump.

The feature is **opt-in**. A freshly created emulator has no IRQ state
(`emu->irq == NULL`); without `x86emu_irq_enable()` every hook is a
no-op and `x86emu_run()` behaves exactly as before (the shipped
`task_support/baseline` regression still passes unchanged). Only real
mode (`CR0.PE == 0`) is supported; in protected mode the new entry
points return `X86EMU_IRQ_E_MODE` / `X86EMU_IRQ_R_MODE` and no partial
protocol runs.

### API

```c
typedef struct x86emu_irq_event {
    uint64_t due;      /* logical commit count at which the event is due, from 0 */
    uint8_t  vector;   /* real-mode IVT vector 0..255 */
    uint64_t id;       /* unique correlation id among queued events */
} x86emu_irq_event_t;

int      x86emu_irq_enable(x86emu_t *emu);
int      x86emu_irq_add(x86emu_t *emu, const x86emu_irq_event_t *ev);
int      x86emu_irq_add_batch(x86emu_t *emu, const x86emu_irq_event_t *evs, size_t n);
size_t   x86emu_irq_pending(x86emu_t *emu);
uint64_t x86emu_irq_count(x86emu_t *emu);

unsigned x86emu_run_irq(x86emu_t *emu, uint64_t budget, x86emu_irq_info_t *info);
```

`x86emu_irq_enable/add/add_batch` return `X86EMU_IRQ_OK` or one of
`X86EMU_IRQ_E_PARAM`, `X86EMU_IRQ_E_NOMEM`, `X86EMU_IRQ_E_MODE`,
`X86EMU_IRQ_E_DUP_ID`, `X86EMU_IRQ_E_DISABLED`. `add_batch` validates
all ids against the queue and within the batch and performs capacity
growth **before** appending, so a bad argument or allocation failure
enqueues nothing. Events are copied by value; mutating the caller's
struct after `add` has no effect.

`x86emu_run_irq()` runs the same execution core with a per-call cap on
**committable units** (`budget = (uint64_t)-1` means unlimited). It
returns one of:

| reason | meaning |
|---|---|
| `X86EMU_IRQ_R_BUDGET` | the per-run unit budget was exhausted (checked first; no event is delivered on that stop) |
| `X86EMU_IRQ_R_HALT` | `HLT` committed with no wakeable event (or IF=0); a wait reason, never a busy loop |
| `X86EMU_IRQ_R_STOP` | explicit `x86emu_stop()` (including callback/memory-error stops); sticky across later runs |
| `X86EMU_IRQ_R_CHAIN` | a `MOV SS`/`POP SS` met a still-open interrupt window; the chain is rejected before the SS side effect |
| `X86EMU_IRQ_R_MODE` / `X86EMU_IRQ_R_PARAM` | unsupported mode / bad argument |

`x86emu_irq_info_t` reports `reason`, the persisted `count`, `units`
consumed in the just-finished run, lifetime/run `delivered`, `pending`,
`next_due` and the last delivered `last_vector/last_id`. Calling
`x86emu_run_irq()` again continues from the exact state: the queue, the
logical count, the window and the remaining REP count are not cleared.
After adding budget, already-allowed due events are serviced before the
next commit unit.

### Logical execution count

The counter starts at 0 and is never reset by a run slice:

- every ordinary instruction adds **1** after it commits;
- `REP MOVS/STOS/LODS/CMPS/SCAS` adds **1 per completed element**
  (each element boundary is a delivery point);
- a zero-count `REP` (`CX/ECX == 0`) is one no-op unit (`+1`);
- interrupt delivery itself adds **0**; instructions executed inside an
  IVT handler are counted like any other instruction.

An event is eligible when `due <= count`. Delivery order is
`(due, enqueue sequence)`: earliest due first, and for equal due the
original enqueue order; each event is delivered exactly once and then
removed. While `IF == 0` or the interrupt window is open, a due event
stays pending (it is never dropped and IF is never forced).

### IA-32 restart / interrupt-window semantics

- `STI` opens the one-instruction window only on a real `IF 0 -> 1`
  edge. An `STI` executed while IF is already 1 opens no new window, so
  `STI; STI` cannot push a pending IRQ past the third instruction.
- A successful `MOV SS` or `POP SS` also opens the window.
- The window is consumed by the **next commit unit**: after an ordinary
  instruction commits; at the first successfully committed REP element
  when the next instruction is a REP (the boundary is *not* after the
  whole REP); and at the zero-count REP no-op boundary. A budget pause
  before a unit commits does not consume the window; once the first
  element has committed the cleared window is remembered across run
  slices and never re-opened.
- If `MOV SS`/`POP SS` is encountered while a window is still valid,
  the run stops with `X86EMU_IRQ_R_CHAIN` before that instruction's
  side effects. Consecutive SS-load latency is intentionally not
  extended in this revision. The legacy `x86emu_run()` path has none of
  these checks and is unchanged.
- Once the window is consumed, an IRQ may be delivered between REP
  elements. Completed reads/writes and index updates are retained and
  the remaining `CX/ECX` is visible to the handler. The pushed return
  `CS:IP` points at the **prefix-bearing REP start** (the core's
  `saved_cs/saved_eip` with `INTR_MODE_RESTART`). If the repetition
  already ended by count or by the `REPE/REPNE` condition, the return
  address is the following instruction. `IRET` resumes only the
  remaining elements — completed elements are never replayed and no
  window is reconstructed. After `IRET` restores IF, a backlog event is
  offered at the next commit boundary (one delivery per boundary; the
  handler runs to `IRET` first).
- Direction flag, 16/32-bit address and data sizes, segment overrides
  and `REPE/REPNE` termination all keep the emulator's existing
  semantics. Ordinary `INT n` and raised faults own their boundary
  first and are not masked by the external queue.

### HLT versus explicit stop

With the capability enabled, after `HLT` has committed and `IF` is set,
a queued event may wake it: the logical clock is advanced to the
earliest event's `due` (this jump charges no commit units), the event is
delivered through the IVT and execution resumes after HLT. With no
wakeable event (or `IF == 0`) the run returns `X86EMU_IRQ_R_HALT`
instead of spinning. `x86emu_stop()` (called by application code or
the emulator's error paths) is a genuine explicit stop: it is recorded
as `X86EMU_IRQ_R_STOP` and no event can wake it on later calls.

### Lifecycle

`x86emu_clone()` deep-copies the IRQ queue and scheduler state (in
addition to the memory and I/O state), so the two emulators' queues and
counters are independent. `x86emu_reset()` frees the IRQ state and
returns to the disabled default; `x86emu_done()` frees it.

### In-memory replay routine and regression suite

`tests/irq_replay.c` contains the C in-memory replay routine used by the
regression cases: it assembles a small recorder ISR in emulated memory,
wires the real IVT entries, copies the event queue in, drives one or
more budget slices and reads back the records the ISR wrote — the
interrupt-time remaining count, return `CS:IP` and a snapshot of the
target buffer. It exports `task_cases`/`task_case_count` and uses
`task_support/check.h`; there is no `main` in that file.

Run the whole target suite with:

    bash task_support/run.sh target

This builds the library, compiles
`task_support/driver.c tests/irq_replay.c *.c` and executes the cases
in four groups — `queue`, `windows`, `rep`, `lifecycle` — requiring real
assertions in every group and printing
`GROUP <group> cases=N checks=M COMPLETE` and
`TARGET_COMPLETE cases=25`. The ordinary baseline is still run with
`bash task_support/run.sh baseline`.

The suite covers, among others:

- the minimal case `IF=1`, `CX=4`, `REP MOVSB`, `due=2`: the recorder
  sees the first two bytes written and `CX=2`, returns to the REP
  start, and after `IRET` exactly four copies land;
- the control `IF=0; STI; REP MOVSB`, `CX=4`, `due=1`, compared between
  one generous run and the split budgets `1 + 1 + rest`: both deliver
  before the second element at logical count 2 with `CX=3` and only
  the first byte written, with byte-identical handler records and final
  memory;
- `STI; STI` (no window refresh), isolated `MOV SS`/`POP SS`
  windows, and consecutive SS-load rejection (`MOV SS; MOV SS` and
  `POP SS; POP SS`, plus `STI; MOV SS`);
- `DF=1` backward overlapping `MOVSB`; all five REP string operations
  per-element counting; 16/32-bit address/data sizes and a segment
  override; `REPE CMPSB` condition termination returning to the
  following instruction;
- same-`due` two-event FIFO ordering and exactly-once delivery; queue
  copy-in, duplicate-id/atomic-batch/parameter/protected-mode errors;
- `HLT` future-due wake and `IF=0` wait; explicit `x86emu_stop` not
  being woken; clone independence; reset cleanup; and ordinary `INT`
  coexistence with the IRQ queue.

A minimal usage sketch:

```c
x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
/* ... set segment registers, load code/data and the IVT handler ... */

x86emu_irq_enable(e);
x86emu_irq_event_t ev = { .due = 2, .vector = 0x40, .id = 1 };
x86emu_irq_add(e, &ev);

x86emu_irq_info_t info;
unsigned why = x86emu_run_irq(e, (uint64_t)-1, &info);
/* why == X86EMU_IRQ_R_HALT when the program reached its final HLT */

x86emu_done(e);
```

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
