# Fixed public-width modular exponentiation — schedule guarantee and verification

This directory contains the verification target `target.c` (registered through
`task_review/check.h` / `task_review/driver.c`) for the new LibTomMath entry
point implemented in `mp_fixed_exptmod.c` and declared in `tommath.h`:

```c
typedef struct mp_fixed_expt_ctx mp_fixed_expt_ctx;
mp_err mp_fixed_expt_init(mp_fixed_expt_ctx **ctx, const mp_int *modulus,
                          int mod_limbs /* N */, int exp_bits /* W */);
void   mp_fixed_expt_clear(mp_fixed_expt_ctx *ctx);
mp_err mp_fixed_exptmod(mp_fixed_expt_ctx *ctx, const mp_int *base,
                        const mp_int *exp, mp_int *out);
/* audit entry used by task_checks/target.c: */
mp_err mp_fixed_exptmod_traced(..., mp_fexpt_trace *tr);
```

The legacy generic `mp_exptmod` is untouched and is used as the cross-check
oracle.  The same `task_checks/target.c` is built and run twice by
`task_review/run.sh`, once with `-DMP_32BIT` (28-bit digits, `mp_digit` =
`uint32_t`, `mp_word` = `uint64_t`) and once with `-DMP_64BIT` (60-bit
digits, `mp_digit` = `uint64_t`, `mp_word` = 128-bit).

## 1. What is fixed by the source schedule

A context is bound to a public positive odd modulus and two public widths:

- `N = mod_limbs`: every fixed-width limb loop runs over exactly `N` limbs
  (the modulus is zero-padded to `N`; `modulus->used <= N` is checked);
- `W = exp_bits`: every call walks exactly `W` exponent bit positions, from
  bit `W-1` down to bit `0` of the fixed-width exponent buffer.

For every call the compute phase performs, in this order:

1. Preparation (inspection/copy only): reject negative base/exponent,
   `base >= modulus`, `exp->used > ceil(W/MP_DIGIT_BIT)` or
   `mp_count_bits(exp) > W`; copy base and exponent into fixed context
   buffers; seed the accumulator with `R mod m` (`R = B^N`,
   `B = 2^MP_DIGIT_BIT`, precomputed at init).
2. One fixed Montgomery conversion of the base:
   `bas = MONT_MUL(base, R^2 mod m)` — one `N×N` product kernel plus one
   fixed Montgomery reduction.
3. Exactly `W` bit steps.  Each step always:
   - emits one `EV_BIT` record at position `bp = W-1..0`;
   - computes the square with the **same** fixed `N×N` multiply kernel and
     the same fixed reduction (there is no trimmed `mp_sqr`/`mp_mul` path
     keyed off `used`);
   - always computes the conditional product `t = MONT_MUL(r, bas)`;
   - selects `r = bit ? t : r` with a branchless masked limb move over
     exactly `N` limbs (`EV_CSEL_EXP`); the exponent bit only feeds the
     mask `0 - bit`.
4. One final fixed Montgomery reduction of `r` to cancel the `R` factor
   (`EV_*` with phase `MP_FEXPT_PH_FINAL`), including the conditional
   subtraction.
5. Finalization (deliberately outside the fixed schedule): `mp_grow(out,N)`,
   copy `N` limbs, `mp_clamp` to canonical form.  For the test widths the
   initialized output already has `MP_DEFAULT_DIGIT_COUNT` limbs, so this
   step does not allocate in the checks; the contract allows the grow.

The fixed Montgomery reduction (`fexpt_red_core`) uses:

- exactly `N` outer steps;
- exactly `N` inner multiply-accumulate iterations per outer step
  (`EV_RED_MAC`, indices `(ix, iy, ix+iy)`);
- a fixed carry-propagation range of `N-ix+1` slots per outer step covering
  positions `ix+N .. 2N` (`EV_RED_CARRY`), replacing the generic reducer's
  data-dependent `while (carry)` loop;
- a fixed `N`-limb subtraction (`EV_CONDSUB`) and a fixed `N`-limb masked
  selection (`EV_CSEL_RES`) that performs the single conditional subtraction
  `z -= m` when `z >= m`, with no branch on the comparison result.

There is **no window table** and no exponent-derived table index, no
selection of window size from `mp_count_bits(exp)`, and no skipping of
leading zero bits: an exponent `0` (all `W` bits zero), `1` (only the last
bit set), a sparse top-bit pattern and `2^W-1` all execute the same loop
counts and the same index trajectory.

All work storage (`m`, `rmod`, `r2`, `bin`, `e`, `r`, `bas`, `t`, `d`,
`u[2N+2]`) is allocated once by `mp_fixed_expt_init`; the compute and traced
cores contain no heap allocation.  `mp_fixed_expt_clear` zeroes every limb
buffer with `MP_FREE_DIGS`/`s_mp_zero_buf` (and zeroes the context struct)
before freeing.

## 2. What the tests actually measure

`task_checks/target.c` registers six cases in the three required groups via
`task_cases[]`/`task_case_count`; `task_review/driver.c` supplies `main` and
requires every group to run at least one case that executes `TASK_CHECK`.

- `normal/hand_computable_results`: `5^13 mod 97 = 29`,
  `3^7 mod 101 = 66`, `2^8 mod 257 = 256`, `7^5 mod 13 = 11`,
  `4^3 mod 7 = 1`.
- `normal/legacy_crosscheck_vectors`: 13 deterministic rows (small integers
  and fixed hex multi-limb moduli/exponents up to ~196 bits) compared with
  the untouched `mp_exptmod`, plus hand expectations on the small rows and
  a heavily padded `N=6` row.  Widths are chosen portably from
  `mp_count_bits` and the compiled `MP_DIGIT_BIT`, so the same source runs
  under both digit configs.
- `boundary/required_edge_semantics`: modulus `1` with bases `0` and
  exponents `0/1/2/5/0xFFFFFFFF` at `N=1` and `N=3` (all results `0`);
  exponent `0` returns `1` for small and multi-limb moduli; base `0`/`1`;
  base `m-1` with even/odd exponents.  Note the legacy entry has a degenerate
  `mp_exptmod(0,0,1)` quirk returning `1`; the new entry follows the stated
  spec and returns `0` for modulus `1` in every legal case.
- `boundary/validation_aliasing_contract`: bad widths/moduli are rejected at
  init with `*ctx = NULL`; oversized/negative exponents and out-of-range
  bases fail the per-call preparation with `MP_VAL` while the output
  sentinel is unchanged and the context stays reusable; `out` aliasing
  `base` or `exp` is verified against a pre-computed legacy result; NULL
  arguments and `mp_fixed_expt_clear(NULL)` are safe; 16 init/use/clear
  cycles cross-check results.
- `compatibility/trace_trajectory_invariance`: the traced real core records
  one `mp_fexpt_event{kind,phase,i,j,k}` per limb-loop site into a
  caller-allocated log (capacity from
  `mp_fixed_expt_trace_capacity`, exact for the schedule).  For fixed
  `(N,W)` it runs several different exponents (including `0`, `1`, a sparse
  top bit, alternating and all-ones) and asserts the event streams are
  byte-identical (`memcmp`) in length and every index field, for three
  geometries: `(N=7|5, W=64)` multi-limb (N depends on the digit config),
  `(N=2,W=16)` and `(N=1,W=4)`.  Every traced result is also compared with
  `mp_exptmod` (and the `N=1` case with the hand value `7^15 mod 13 = 5`).
- `compatibility/trace_counts_and_indices`: for one `(N=2,W=16)` call with
  exponent `0xA5` (actual bit length 8), the test independently models the
  schedule and asserts exact per-kind counts (`BIT=16`, `MUL_MAC=132`,
  `MUL_CARRY=66`, `RED_MAC=136`, `RED_CARRY=170`, `CONDSUB=68`,
  `CSEL_RES=68`, `CSEL_EXP=32`; total 688) and phase-resolved counts
  (base-conversion / 16 squares / 16 conditional multiplies / final
  reduction).  It then validates the whole index trajectory against the
  fixed loop geometry: bit positions strictly `W-1..0`, product and
  reduction MAC `(i,j,k=i+j)` cycling in row-major `N×N` order, the exact
  carry-slot `(ix,k,pos=ix+N+k)` pattern, and `0..N-1` order for every
  select/subtract limb.  This is deliberately much stronger than comparing
  total multiplication call counts.

Observed on this machine (Apple clang 21, arm64, macOS) via
`bash task_review/run.sh` (fresh CMake Release builds per config, the
`task_review/bin/cc` wrapper attaching `task_review/driver.c`):

```
MP_32BIT: TASK_REVIEW_COMPLETE cases=6   (normal checks=61, boundary=188, compatibility=125)
MP_64BIT: TASK_REVIEW_COMPLETE cases=6   (normal checks=61, boundary=188, compatibility=125)
```

The same target+driver was also built and run with
`-fsanitize=address,undefined` under both `-DMP_32BIT` and `-DMP_64BIT` with
no diagnostics and all cases passing.

## 3. Scope of the guarantee — what is NOT proven

The guarantee above is a **source-level schedule and index/data-flow
guarantee**, verified by instrumenting the actual compiled loops of the
library object and comparing their recorded iteration counts and index
trajectories.  It does **not** establish:

- **Compiler behaviour.** The compiler (here Apple clang, at CMake Release
  `-O3 -funroll-loops` for the library and `-O0` for the test driver in the
  supplied script) may inline, unroll, vectorise, reorder or turn the
  branchless masked selections into conditional moves or even data-dependent
  branches.  The test proves the source loops and the instrumented call
  trajectory, not the exact machine instruction schedule; a different
  compiler version, flags (`-O2`, LTO, `-fPIC`, …) or architecture could
  generate different code.  No timing or instruction-trace comparison is
  performed.
- **CPU/microarchitectural behaviour.** Fixed source indices do not imply
  constant execution time or absence of leakage through caches, branch
  predictors, speculative execution, store-to-load forwarding, operand-dependent
  multiplier latency, frequency scaling or scheduling.  The run is on one
  arm64 CPU; no measurement on x86/other microarchitectures or under
  contention is made.  These are out of scope for this task.
- **Side channels and secret handling.** The interface protects the exponent
  from *scheduling* influence at the source level (no window/skip/table
  indexing); it is not a formally verified constant-time implementation and
  does not claim resistance to timing, power, cache or fault attacks.  Base
  and modulus are explicitly public inputs and are not protected.
- **The audit instrumentation itself.** The trace path adds event stores to
  a test-owned buffer; the equality claim is about the index records emitted
  by the real loop sites, not about the uninstrumented binary's timing.
- **Width limits / resource exhaustion.** Widths are positive `int`s with
  overflow-safe size checks and allocation-failure handling; very large
  advertised widths can still demand large workspaces and long runtimes, and
  no explicit upper bound beyond integer overflow is imposed.
- **Concurrency.** One context reuses a single scratch workspace; concurrent
  calls on the same context are not supported (the host must serialize or use
  one context per thread).
- **The sandbox/temp workaround used during authoring.** The supplied scripts
  call bare `mktemp`, which on the authoring sandbox resolved to the
  sandbox-denied platform darwin-user temp directory; verification was run
  with a local `mktemp` shim on `PATH` redirecting temp creation into the
  repository.  In a normal shell/CI environment the stock `mktemp` is used
  unchanged.
