# Aften AC-3 coupling example

`coupling_encode.c` is a small, self-contained C example for the AC-3 high-frequency
coupling extension added to this Aften tree. It encodes a continuous stereo
stream with coupling enabled, writes one AC-3 frame after another to an output
file, and decodes the result with the bundled `vendor/a52dec` decoder to
report how many blocks used coupling.

## What coupling does

For ordinary stereo (acmod = `A52_ACMOD_STEREO`, no LFE) at 44.1/48 kHz in
CBR 128/192/256 kbps with `bwcode = 60` and block switching off, the high
frequency range selected by `cplbegf`/`cplendf` is encoded as one shared
coupling spectrum instead of two independent channel spectra:

- the range is `[cplbegf*12 + 37, cplendf*12 + 73)` MDCT bins;
- consecutive 12-bin subbands are merged into pairs (an odd tail stays alone);
- each band carries per-channel coupling coordinates
  (`mstrcplco`/`cplcoexp`/`cplcomant`) derived from the original L/R spectral
  amplitude relationship;
- the right channel may be sign-flipped per band with the standard
  `phsflg` bit, so anti-phase material is reconstructed with the correct sign
  instead of cancelling;
- the shared spectrum gets real exponents, masking/BAP and quantized
  mantissas, and its ternary/quinary mantissa groups share the AC-3 read-order
  grouping state with the low-frequency L/R mantissas.

Setting `use_coupling = 0` (the `aften_set_defaults()` default) leaves the
original encoder path and byte output unchanged; `cplbegf`/`cplendf` are
ignored in that mode.

## Build

From the repository root, first build the two static archives:

```sh
bash task_support/build.sh
```

Then compile the example (the same flags used by `task_support/run.sh target`):

```sh
cc -std=gnu99 -O2 -DMAX_NUM_THREADS=1 -DHAVE_INTTYPES_H \
   -I. -Ilibaften -Ivendor/a52dec/include -Ivendor/a52dec/liba52 \
   examples/coupling_encode.c \
   .task-build/libaften.a .task-build/liba52.a -lm \
   -o .task-build/coupling_example
```

`task_support/build.sh` also builds this example into
`.task-build/coupling_example`.

## Run

```sh
.task-build/coupling_example [output.ac3] [frames] [kbps] [cplbegf] [cplendf]
```

Defaults: `.task-build/coupling_example.ac3 12 192 0 15`.

Examples:

```sh
# mandated test geometry: full coupled range, 192 kbps
.task-build/coupling_example out.ac3 12 192 0 15

# default frequency-code defaults (cplbegf=6, cplendf=12)
.task-build/coupling_example out.ac3 8 192 6 12

# tightest supported rate; the encoder selects D45 coupling exponents
.task-build/coupling_example out-128.ac3 8 128 0 15

# 256 kbps with the finest coupling exponent strategy
.task-build/coupling_example out-256.ac3 8 256 0 15
```

The program prints one line per encoded frame (`frame N: <bytes> bytes`) and a
final decode summary, e.g.

```
frame 0: 768 bytes
...
wrote .task-build/coupling_example.ac3: 9216 bytes, 12 frames, 72/72 blocks coupled, decode errors=0, rms=...
coupling example OK
```

A non-zero exit means encoding or the continuous liba52 decode check failed
(including any block returning a parse error or zero coupled blocks).

## API notes

The new parameters live in `AftenEncParams` (see `libaften/aften-types.h`):

```c
e.params.use_coupling = 1;   /* 0 (default) = original path */
e.params.cplbegf = 0;        /* 0..6, default 6 */
e.params.cplendf = 15;       /* cplbegf..15, default 12 */
```

`aften_encode_init()` validates the supported envelope and returns non-zero
for illegal combinations (wrong channel layout, LFE, 32 kHz, unsupported
bitrate, `bwcode != 60`, block switching on, or out-of-range codes). The
context parameters are not modified by initialization. Frames are fed with
`aften_encode_frame(ctx, out, interleaved_float, 1536)`; a shorter final
count is allowed for the tail and a final `count = 0` call performs draining
(returning 0 when no extra frame is produced in the scalar single-thread
build).

The automated coverage lives in `tests/coupling_cases.c` (groups
`spectrum`, `syntax`, `budget`, `compat`), run by:

```sh
bash task_support/run.sh target
```
