---
layout: default
---

# Half-band Decimation Converter

## Overview

`SRC_HALFBAND_DECIMATE` (converter number 5) is a streaming power-of-two
decimator. It only accepts a conversion ratio of

```c
src_ratio = 1.0 / P ;   /* P in {2, 4, 8, 16, 32, 64, 128, 256} */
```

A decimation by `P = 2^L` is built from `L` cascaded, identical two-times
half-band decimation stages. Each stage uses the same symmetric 63 tap FIR:

- the centre tap `h[0]` is `0.5`;
- every non zero even tap is exactly zero;
- the odd taps are `sin(pi*d/2)/(pi*d)` multiplied by the window
  `0.42 + 0.5*cos(pi*d/31) + 0.08*cos(2*pi*d/31)` for
  `d = +/-1, +/-3, ..., +/-31`, then uniformly scaled so that the sum of all
  odd positions is `0.5`.

The converter never reuses the sinc, linear or zero-order-hold converters and
performs no external library calls beyond the C math library.

## Lookahead and streaming

A single stage produces output frame `j` from

```text
y[j] = sum_{d=-31}^{31} h[d] * x[2*j + d]
```

so the rightmost input it needs is `x[2*j + 31]`. Until 32 source frames have
been presented (without an end of input marker) the first output frame cannot
be computed, because its right filter window is incomplete. Presenting frames
in tiny pieces is fully supported: the converter keeps at most 64 frames of
history per channel and waits for more data whenever the right window is
short. It never needs the whole recording, nor a whole packet, up front.

End of input propagates stage by stage. When the final input buffer is flagged
with `end_of_input`, samples beyond the end of the stream are treated as zero,
which lets the remaining valid edge frames be flushed. A stage that currently
has no new frame still has tail frames to emit, so the whole chain is only
considered finished once the last stage has drained.

## Number of valid output frames

For an input of `N` frames, the converter delivers exactly

```text
ceil(N / P)
```

output frames. Output starts at source time zero and **no** group delay
silence is inserted. The zero samples used to complete filter windows at the
beginning and end of the stream are part of the convolution only; they are not
counted as additional valid frames. Any finite intermediate buffer is the
complete input of the next stage, so the `ceil(n/2)` frame count holds at every
stage of the cascade.

## Factor selection and locking

The factor `P` is fixed by the first successful processing call that carries
non empty input and has a non zero output capacity. Calls with zero output
capacity consume nothing, fix no factor and latch no end of input, even if
`end_of_input` is set.

After `P` has been fixed:

- every later `src_process()` call must use `src_ratio == 1.0/P`, otherwise it
  returns `SRC_ERR_BAD_SRC_RATIO` before consuming or producing anything;
- `src_set_ratio()` cannot be used to change the factor either and returns the
  same error;
- `src_reset()` clears all audio state and the locked factor, after which a new
  `P` may be selected.

## End of input rules

`end_of_input` travels with the last input buffer. If that buffer cannot be
fully accepted in one call (for example because the output array is small), the
unconsumed suffix must be presented again. The source is only sealed once the
entire final buffer has been accepted. After sealing:

- further zero input calls simply drain whatever remains, and repeated draining
  produces no new output;
- any call presenting non empty input returns an error.

## Position query

```c
int src_decimate_get_position (SRC_STATE *state, unsigned *factor,
                               uint64_t *accepted, uint64_t *generated) ;
```

- `factor` is the selected `P`, or zero while the factor is still undecided;
- `accepted` is the cumulative number of real source frames received;
- `generated` is the cumulative number of target frames delivered.

While the factor is undecided all three values are zero. The function returns
an error (and leaves its output parameters untouched) if `state` or any output
parameter is NULL, or if the state belongs to a different converter type.

`accepted` always counts genuine source frames: the zero padding used for
filter edges is never added to it. For a finished stream of `N` source frames
it therefore reads `N`, while `generated` reads `ceil(N/P)`.

## Memory and threading of state

All scratch storage is allocated when the state (or a clone) is created and at
the moment the factor is selected; steady state processing performs no
per-frame allocation. The converter retains at most 2048 float samples per
channel in its intermediate buffers, independently of the recording length or
the size of an individual input buffer. Each channel keeps its own audio
history, while the decimation phases and source coordinates are shared across
the channels of one state.

`src_clone()` independently copies every stage's even/odd phase, the input
already accepted, the output not yet delivered and the end of input state.
Destroying or resetting one of the two states never affects the other. For
callback states the user callback object itself is not copied; the callback
buffer lifetime follows the existing `src_callback_new()` conventions.
