# x264 HRD end-to-end regression

This directory adds an independent auditor that proves the HRD signalling and
`hrd_timing` values emitted by the encoder actually match the delivered
Annex-B bitstream.  Nothing in the auditor uses x264 internals, its bitstream
read/write helpers, the encoder trace numbers as expected values, or encoder
statistics: every checked quantity is rebuilt from the bytes handed over.

## Layout

| Path | Purpose |
| --- | --- |
| `tools/hrd_audit.h` | Public audit API and result struct. |
| `tools/hrd_audit.c` | Standalone Annex-B parser, SPS/VUI/SEI reader and HRD model. |
| `tools/hrd_audit_main.c` | Command line front end. |
| `examples/hrd_roundtrip.c` | Produces a non-zero CBR stream plus its trace for auditing. |
| `tests/hrd_audit_cases.c` | Syntax / Clock / Production regression cases (no `main`). |
| `task_support/mutate.c` | Fixed-anchor, exactly-once source mutation helper. |
| `task_support/mutations.sh` | Builds three isolated mutant encoder copies and rejects each. |
| `task_support/run.sh` | One-shot build, example, audit, regression and baseline driver. |

Run everything with:

```sh
bash task_support/run.sh target
```

It rebuilds the fixed production library, builds the tool/tests/example, runs
`examples/hrd_roundtrip.c`, audits its output with the standalone tool, runs
the full `Syntax`/`Clock`/`Production` regression, builds and rejects the three
mutant encoders, and finally runs the normal encoding baseline.

## Standalone tool

```sh
.task-build/hrd_audit <stream.264> <trace.tsv>
```

Exit codes:

* `0` - full conformance; prints
  `HRD_AUDIT_OK access_units=N buffering_periods=N filler_nals=N reordered=N`
* `1` - audit failure; prints `HRD_MISMATCH au=N reason=...` on stderr
* `2` - operational error (bad arguments, unreadable file, out of memory)

The C entry point is:

```c
int x264_hrd_audit_files( const char *annexb, const char *trace,
                          struct x264_hrd_audit_result *result );
```

`result` is zeroed before any work and only populated after the whole input
verifies.  A return of `0` means the entire input reconciled; any failure is
negative.

## Trace format

The trace is a headerless text file, one line per **actually output** access
unit.  Encode calls that emit no NAL units write no line; pictures returned
while draining the encoder with a `NULL` input still write a line.

Each line has seven whitespace-separated fields:

| # | Field | Type | Meaning |
| - | ----- | ---- | ------- |
| 1 | output index | integer | Consecutive 0-based output (coded) order. |
| 2 | PTS | integer | Display-order picture timestamp, in timebase units. |
| 3 | DTS | integer | Coded-order timestamp, in timebase units. |
| 4 | `cpb_initial_arrival_time` | seconds | First CPB arrival time of the AU. |
| 5 | `cpb_final_arrival_time` | seconds | Final CPB arrival time of the AU. |
| 6 | `cpb_removal_time` | seconds | CPB removal (decoding) time. |
| 7 | `dpb_output_time` | seconds | DPB output (display) time. |

Times are seconds rendered with 17 significant digits (`%.17g`).  The first
three columns are integers; the remaining four are floating point.  Blank
lines, missing or extra rows, duplicated or out-of-range PTS/DTS and illegal
numeric fields all cause an explicit failure rather than being skipped.

## What the auditor reconstructs

1. Splits Annex-B start codes (3- and 4-byte), removes emulation-prevention
   bytes and validates every NAL's RBSP framing.
2. Parses SPS/VUI timing and NAL HRD parameters, buffering-period SEI and
   pic-timing SEI, and the AUD primary picture type and VCL slice type.
3. Delimits complete access units by AUD, with the final AU closed at end of
   file.
4. Counts every delivered byte toward AU cost: headers, SEI, start codes,
   emulation-prevention expansion and filler NALs included.
5. Rebuilds the H.264 Annex C arrival, removal and display clocks from the SEI
   syntax and the SPS tick.  CBR uses continuous arrival; VBR additionally
   enforces the earliest-arrival constraint.  A buffering-period switch updates
   the delay parameters without resetting the global timeline.
6. Checks CPB occupancy at every arrival peak and removal boundary so the
   buffer neither underflows nor exceeds its capacity.
7. Compares the four rebuilt clocks against the trace row by row with a
   tolerance no greater than `1e-7` seconds, binds DTS to the removal clock and
   PTS to the display clock, and cross-checks AUD picture type against the
   actual slice type.

## Support scope

Supported:

* 8-bit, progressive, I420 (`frame_mbs_only_flag = 1`)
* single-CPB NAL HRD, both CBR and VBR
* fixed rational frame rate (`fixed_frame_rate_flag = 1`, no VFR)
* one AUD per access unit, repeated SPS/PPS parameter sets
* ordinary I/P/B pictures including normal B-pyramid reordering
* filler data NAL units

Explicitly unsupported and rejected:

* interlaced coding (MBAFF/PAFF)
* variable frame rate input
* intra refresh
* picture timing SEI `pic_struct` / clock timestamp signalling
* multiple CPB specifications, VCL HRD, cropping and other out-of-scope VUI

## Production mutation regression

`task_support/mutations.sh` makes three independent private source copies.
Each copy applies exactly one fixed-anchor replacement (the helper fails if
the anchor is missing or occurs more than once), builds a real static library,
runs a real encode, and is then audited:

1. HRD arrival cost omits filler bytes.
2. CPB refill rate is doubled.
3. Exported pictures report the previous access unit's `hrd_timing`.

A mutant only counts as detected if it compiles, starts, finishes the encode
and the running auditor prints an `HRD_MISMATCH` line with exit status 1.  A
compile failure, a process that never starts, or a single static failure flag is
not accepted.  The copies never overlap and the pristine source tree and normal
library are left untouched.
