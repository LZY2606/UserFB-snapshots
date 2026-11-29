# PandaResampler

## Description

PandaResampler is a fast C++ (SSEified) factor 2 resampler for audio signals.
It is easy to integrate into projects since it supports header only mode.

PandaResampler is currently *experimental* which means that right now there
still can be API changes that break backward compatibility. API documentation
is available here:  https://space.twc.de/~stefan/pandaresampler/api-0.2.1

## Using the Shared Library

To use PandaResampler as shared library, build it using

    meson setup build                      # configure the build
    meson compile -C build                 # compile PandaResampler
    sudo meson install -C build            # install PandaResampler
    # you may need to run 'sudo ldconfig' before you can use the library

Then, you can use `pkg-config` to get the necessary compiler flags to use
the shared library:

 * `pkg-config --cflags pandaresampler` to get the flags for compiling
 * `pkg-config --libs pandaresampler` for linking

## Header only C++ Library

If you do not want to link against any library, you can use

 * `pkg-config --cflags pandaresampler` and the define `-DPANDA_RESAMPLER_HEADER_ONLY`

while compiling your code, this will not require any library to be present to
compile or run your compiled program.

If you prefer, you can simply copy everything from the `include/` directory of
the pandaresampler to your project to make it fully self-contained and avoid
using `pkg-config`.

## License

PandaResampler is released under
[MPL-2.0](https://github.com/swesterfeld/pandaresampler/blob/master/MPL-2.0.txt),
however it also contains code from hiir which is licensed under
[WTFPL2](https://github.com/swesterfeld/pandaresampler/blob/master/include/pandaresampler/hiir/license.txt).

## Seamless Looping with PeriodicPlan

A normal IIR resampler has memory. When `Resampler2::reset()` is called that
memory is cleared to zero, so feeding a repeating waveform produces a
start-up transient: the filter has to "wind up" from silence before it
reaches the steady response of the loop. `PandaResampler::PeriodicPlan`
removes that transient for the scalar (FPU) IIR path without any warm-up,
crossfade or copied output ring.

Given a planar PCM source loop of `N` frames (1..65536) and 1..8 channels,
the constructor solves the periodic boundary equations of every allpass
stage using the real production coefficients and the actual hiir state
topology. The solved state is the fixed point of the exact recursion that
rendering runs: after one full output period every stage memory is back at
its starting value. Consequently the very first output sample already equals
the response of the loop repeating since the infinite past. This is a finite
boundary computation whose cost grows with `N`, the ratio and the filter
order — it never depends on a number of convergence rounds.

Supported configurations are ratios 2/4/8 and precision levels
`PREC_48DB`, `PREC_96DB` and `PREC_144DB`.

### The output period

The number of output frames in one fully closed period is returned by
`period()`:

 * **Upsampling by R:** every source frame produces R outputs, so
   `P = N * R`.
 * **Downsampling by R:** `P = N / gcd(N, R)`. The decimation grid and the
   filter history only close together after `R / gcd(N, R)` repetitions of
   the source loop. In particular an odd source length (`gcd = 1`) needs all
   R source loops before the pattern repeats; the source pointer returning to
   frame 0 is not by itself a reset point.

Each intermediate halfband stage is solved over its own closed orbit, the
even/odd branch timing is handled per stage, and every channel keeps
independent history (channels share coefficients and boundary factors but
never state).

### Causal delay

The filter's own causal delay is kept exactly as in
`Resampler2::process_block()`, and the output phase matches a block
processor that is fed starting at source frame 0. No extra group-delay
compensation is applied: a periodic, delay-free start does not mean a
zero-delay filter. The allpass simply begins with the history it would have
held after infinitely many repetitions, so the response is periodic from the
first sample while retaining the intrinsic phase/delay of the filter.

### PeriodicPlan::reset() versus Resampler2::reset()

 * `Resampler2::reset()` clears all history to zero — a genuine cold start
   that reproduces the start-up transient on the next block.
 * `PeriodicPlan::reset()` restores the *solved start-of-period state* of the
   seamless loop, i.e. global output frame 0 of the periodic stream.
 * `seek(frame)` positions the next output at global frame `frame` by
   reducing the position modulo `period()` with integer arithmetic (so
   positions above 2^53 are never routed through `double`), then advancing at
   most one period. Its cost does not grow with the absolute position.
 * `render()` performs the live IIR recursion; it never looks up a stored
   output table, allocates or frees heap memory, and its working set is
   independent of the requested block length. Splitting a render into blocks
   of any size (including a short final remainder) cannot change the output or
   the cross-stage phase, and a zero-length render advances nothing.

A small, device-free program lives in
[`examples/periodic_plan_example.cpp`](examples/periodic_plan_example.cpp).

