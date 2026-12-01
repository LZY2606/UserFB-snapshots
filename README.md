emu76489
========

A SN76489 emulator written in C.

Two independent rendering paths are provided.

Legacy streaming engine (emu76489.h)
------------------------------------
`SNG` is the original sample-by-sample engine.  Each channel's `ch_out`
is a one-pole (half) smoothed digital level; `SNG_set_quality` selects
the direct path (0) or the fixed-point rate-converter path (1).  Use
`SNG_calc` / `SNG_calc_stereo` for real-time mono/stereo playback.

Cycle-timed integral engine (sng_timed.h)
-----------------------------------------
`SNG_Timed` is an offline renderer for register writes stamped with
absolute master-clock cycles (`SNG_TimedEvent`).  Output frame n is the
exact average of the chip's digital level over the rational master-cycle
interval `[n*clock/rate, (n+1)*clock/rate)`, using integer arithmetic
and rounding half away from zero.  There is no smoothing, low-pass or DC
removal.

Long steady tones are summed over reload-counter blocks and the noise
LFSR is advanced through precomputed orbit/prefix tables, so render cost
grows with the number of frames and register events, not with how many
native (clock/16) ticks a frame spans.  All per-instance memory
(<= 1 MiB) is allocated in `SNG_timed_new`; `SNG_timed_render` never
allocates.  Register decoding lives in the shared header-only
`sng_regs.h`, which both engines use.

See `examples/timed_wav_demo.c` for a short register track rendered to a
16-bit stereo WAV; it also prints how the timed model differs from the
legacy quality path.  Build it with CMake (target `timed_wav_demo`) or:

    cc -std=c99 -O2 -I . examples/timed_wav_demo.c sng_timed.c emu76489.c -o demo

Contract tests live in `tests/timed_integral_contract.c` and run via:

    bash task_support/run.sh target      # timed engine + legacy harness
    bash task_support/run.sh baseline    # legacy engine only
