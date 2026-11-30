---
layout: default
---

# Half-band Decimator (SRC_HALFBAND_DECIMATE)

The **SRC_HALFBAND_DECIMATE** converter performs sample rate reduction by a
power-of-two factor P (2, 4, 8, 16, 32, 64, 128 or 256) using a cascade of
log2 (P) identical decimate-by-two stages. It is available through all of the
usual entry points: **src_simple**, **src_process**, **src_callback_new** /
**src_callback_read**, **src_clone** and **src_reset**.

## The filter

Every stage runs the same 63 tap symmetric half-band FIR over its input
sequence x and emits

```
y[j] = sum_d h[d] * x[2*j + d],     0 <= j < ceil (M / 2)
```

where M is the number of input frames of that stage and x outside the valid
range reads as zero. The centre tap h[0] is 0.5, taps at non-zero even
offsets are exactly zero, and the odd taps are a Blackman-windowed
sin (pi d / 2) / (pi d) kernel scaled so that all odd taps together sum to
0.5, giving the stage unity DC gain. The complete (finite) output of one
stage is the entire input of the next; zero-padding tails beyond the valid
frames are not themselves valid frames. For N source frames the converter
therefore produces exactly **ceil (N / P)** frames, starting at source time
0 — no group-delay silence is inserted at the start.

## Lookahead, valid frames and true frame counts

Each stage needs to see 31 frames to the right of an output position before
that output is final: y[j] depends on source frames up to 2*j + 31. While
the input is still streaming (no **end_of_input**), a stage therefore holds
back its last ~16 output positions and waits for more input. Only when
**end_of_input** has been received (and fully accepted) does the converter
treat the missing right-hand window as zeros and flush the valid tail
frames, stage by stage, down the whole cascade.

Because of this lookahead, the number of frames delivered so far always
lags the number of frames consumed. The function

```c
int src_decimate_get_position (SRC_STATE *state, unsigned *factor,
        uint64_t *accepted, uint64_t *generated) ;
```

reports the true counts: **accepted** is the total number of source frames
the converter has taken from the caller, **generated** the total number of
target frames handed back, and **factor** the locked decimation factor P.
All three are zero while no factor has been locked. The difference between
**accepted** and **generated** is exactly the audio still sitting in the
per-stage lookahead windows (at most about 31 * (P - 1) source frames); it
is delivered once **end_of_input** seals the input. The function returns
non-zero, leaving its output parameters untouched, when **state** is NULL
or not a half-band decimate converter, or when any output pointer is NULL.

## Factor locking

The conversion ratio must be exactly 1/P for P in {2, 4, ..., 256}. The
factor is locked in by the first successful **src_process** call that has
both non-empty input and non-zero output capacity; from then on any other
ratio is rejected before anything is consumed or produced, and
**src_set_ratio** cannot bypass the lock. A call with zero output capacity
consumes nothing and locks neither the factor nor the end-of-input state.
**src_reset** clears all audio state and unlocks the factor so a new P can
be chosen.

## End of input

**end_of_input** travels with the final input segment. If the converter
cannot accept the whole segment (because the caller's output buffer is
full), it consumes a prefix and the caller must resubmit the unconsumed
suffix together with **end_of_input**; the source is sealed only once the
final segment has been accepted in full. After sealing, only empty
(zero-input) drain calls are allowed: they flush the remaining valid
frames, repeated drains produce no new output, and non-empty input is
rejected with an error.

## Resource usage

The converter never buffers more than 64 frames per channel per stage
(512 floats per channel even at P = 256), independent of the total
recording length and of how large each input or output block is. It makes
progress even when fed one input frame or one output slot at a time, and
it performs no per-frame memory allocation: memory is allocated only when
the factor is locked and when a state is cloned. **src_clone** copies all
stage phases, buffered input, pending output and end-of-input state, so
either copy can be reset or destroyed without affecting the other.
