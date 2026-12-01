# Multi-stream encoder

`lc3_multi.h` adds a multi-stream encoder for the common case where the same
mono microphone signal must be sent to several receivers with different frame
byte budgets (different bitrates). Instead of calling `lc3_encode()` once per
receiver, which repeats the same temporal analysis and MDCT, a single shared
analysis is performed per frame and reused by every stream.

The feature is exposed by `include/lc3_multi.h` and implemented by
`src/lc3_multi.c`, which is part of the native build (`src/makefile.mk`,
`src/meson.build`). It is C, and requires no dynamic allocation.

## Supported configurations

* Frame duration: 7.5ms and 10ms only (`dt_us` = 7500 or 10000).
* Coded sample rate: 8000, 16000, 24000, 32000, 48000 Hz.
* PCM input rate `sr_pcm_hz`: `0` (same as `sr_hz`) or any of the five rates
  greater than or equal to `sr_hz`, i.e. legal upsampling combinations such as
  16kHz coded with 48kHz PCM.
* Number of streams: 1 to 8.

High-Resolution mode is deliberately not extended: 2.5ms/5ms, 48kHz-HR and
96kHz are rejected. `lc3_multi_encoder_size()` returns 0 and
`lc3_multi_setup_encoder()` returns NULL for any invalid configuration.

## API

```c
unsigned lc3_multi_encoder_size(int dt_us, int sr_hz, int sr_pcm_hz,
    unsigned nstreams);

lc3_multi_encoder_t lc3_multi_setup_encoder(int dt_us, int sr_hz,
    int sr_pcm_hz, unsigned nstreams, void *mem);

int lc3_multi_encode(lc3_multi_encoder_t ctx, enum lc3_pcm_format fmt,
    const void *pcm, int stride, const struct lc3_multi_output *outputs);

void lc3_multi_encoder_disable_ltpf(lc3_multi_encoder_t ctx);
```

`struct lc3_multi_output` describes one stream output:

```c
struct lc3_multi_output {
    void *data;       /* caller buffer, at least `capacity` bytes */
    int nbytes;       /* frame size to produce, in bytes */
    size_t capacity;  /* size of `data`, in bytes */
};
```

`outputs` holds exactly `nstreams` items, one per stream, in the same order as
the streams. Buffers must be non-overlapping and large enough.

The caller allocates the context memory with the size returned by
`lc3_multi_encoder_size()`, aligned as required by the rest of the library
(a pointer alignment, as for `lc3_setup_encoder()`). `lc3_multi_encode()`
performs no dynamic allocation.

## Bit-exactness

Every stream is **byte-for-byte identical** to a plain `lc3_encode()` encoder
that is run from initialization on the same PCM, with the same per-frame
`nbytes` for that stream, and with LTPF disabled at the same point in time.
This is a strict requirement, not a similarity guarantee: no per-frame encoder
is recreated and no prefix is replayed.

## Shared history vs. per-stream history

The boundary between what is shared and what stays per stream is the core of
the design.

### Shared, once per frame and per context

* **PCM conversion.** The input is loaded once into the context working
  buffer, for all streams.
* **MDCT.** The forward transform is computed once per frame; its output is
  the common spectrum used by every stream.
* **LTPF analysis.** While LTPF is enabled, `lc3_ltpf_analyse()` runs once per
  frame on the shared signal, and its result (`pitch_present` and LTPF data)
  is reused by all streams. Once
  `lc3_multi_encoder_disable_ltpf()` has been called, the analysis is not
  called again and its state is frozen, exactly like a plain encoder whose
  `lc3_encoder_disable_ltpf()` was called.
* **Attack raw block energy.** The raw block energies only depend on the PCM
  samples and on the frame configuration. They are computed **once per frame**
  when at least one stream enables attack detection for its own budget; if no
  stream enables it, they are not computed at all. This is a pure function of
  the shared input.

### Per stream

* **Attack detector history.** The attack detector is a recursive state
  (`en1`, `an1`, `p_att`). Only the *raw energy* is shared. Each stream applies
  the detection recurrence to its own history, and only when attack detection
  is enabled for that stream's own `nbytes`. A stream whose budget is outside
  its attack range does **not** update its history, while the other streams
  keep updating theirs. Sharing the raw energy must never be mistaken for
  sharing the detection state.
* **Spectral quantization budget feedback.** `lc3_spec_analyze()` carries a
  cross-frame bit budget state (`nbits_off`, `nbits_spare`). It is kept per
  stream, so the budget feedback of one stream never contaminates another
  stream or a later frame.
* **SNS/TNS.** These stages modify the spectrum in place. Each stream therefore
  works on a fresh private copy of the shared MDCT spectrum, so the in-place
  processing cannot pollute the shared spectrum used by the other streams, nor
  the next frame.

The shared spectrum itself is recomputed from scratch every frame by the MDCT;
no mutable spectral state survives across frames outside the per-stream
history described above.

Memory grows only with the configuration (frame duration, PCM rate) and the
number of streams; there is no hidden full encoder per stream and no repeated
full `analyze()`.

## Disabling LTPF

`lc3_multi_encoder_disable_ltpf()` applies to the whole context, like calling
`lc3_encoder_disable_ltpf()` on every stream at the same time. It is
idempotent and may be called repeatedly; a NULL handle is a no-op. After it is
called, LTPF analysis is never run again, matching the plain encoder semantics
where `ltpf_bypass` freezes the analysis state.

## Failure and retry convention

`lc3_multi_encode()` validates the whole request **before** touching anything:

* a NULL context, NULL PCM, NULL outputs, or a NULL output buffer;
* an invalid PCM format;
* a non-positive `stride`;
* any stream whose `nbytes` is outside `[20, 400]` for its configuration;
* any stream whose `capacity` is smaller than its `nbytes`.

If any check fails, the call returns `-1` and is fully atomic: **no PCM sample
is read, no encoder state is advanced, and no output byte is written** (not
even for streams whose parameters were valid). The exact same call can be
retried after fixing the offending parameters, and the result is identical to
an uninterrupted run: both the shared analysis timeline and each stream's
signal timeline are preserved.

On success, the call returns 0 and writes exactly `nbytes` bytes to each
stream's output buffer.

## Compatibility

The existing entry points (`lc3_encode()`, `lc3_setup_encoder()`, …), the
public structure layouts and the default bitstreams are unchanged. The
multi-stream encoder reuses the same analysis and coding routines and
produces the same frames as the plain encoder by construction.

The `lc3_attdet_run()` behavior is unchanged: it is now expressed in terms of
the new `lc3_attdet_enabled()`, `lc3_attdet_energy()` and `lc3_attdet_detect()`
helpers, which separate the shareable raw energy from the per-stream history.
