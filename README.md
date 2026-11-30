This is a self-contained Nintendo DSP codec working slice of vgmstream.

The upstream C decoder, DSP metadata reader, and their local header closure are preserved byte for byte. The complete player, optional codec libraries and plugin builds are outside this slice. `src/meta/ngc_dsp_std.c` supplies the production DSP container layout reference; the baseline compiles and calls `decode_ngc_dsp` directly through its genuine `STREAMFILE` callback interface.

Run `bash task_support/run.sh baseline` with a C99 compiler and bash. The task runner will call the new encoder/trainer production modules, tests and example once they have been added. No optional vgmstream dependencies, device or network are required.

## Offline mono encoder

`src/coding/dsp_predictors.c` and `src/coding/dsp_encoder.c` (declared in
`src/coding/dsp_encoder.h`) add an offline single-channel encoder that emits a
standard big-endian `.dsp`: a 0x60 byte header followed by 8-byte frames of
14 samples.

- `dsp_train_predictors(pcm, count, coefs)` learns eight Q11 predictor pairs.
  Pair 0 is always `(0,0)`; the others are order-2 autocorrelation models of
  non-silent windows, clustered to at most seven centres and quantised to Q11.
  Silence and material shorter than an analysis window fall back to a small
  set of stable pairs, so the table is never entirely zero; a silent input
  still decodes to all zeros.
- `dsp_encode_mono(pcm, count, sample_rate, coefs, loop_start, loop_end, dst,
  capacity, written)` writes the framed nibbles and full header. Passing
  `coefs == NULL` trains from the input; otherwise the caller's eight pairs
  are used verbatim and never modified. Both functions return 1 on success and
  0 on failure; on failure `dst` and `written` are left untouched.

Accepted input ranges:

- `count`: 1 to 65536 signed 16-bit (mono) samples.
- `sample_rate`: 5000 to 48000 Hz.
- loops: `loop_start == loop_end == -1` means non-looping; otherwise
  `0 <= loop_start < loop_end <= count`, a zero-based half-open sample range.
  Loop endpoints may fall inside a frame (any nibble), including one-sample
  loops and a loop start at sample 0.
- coefficient pairs must satisfy `-2048 < a2 < 2048`,
  `a1 + a2 < 2048` and `a2 - a1 < 2048`.
- `capacity` must hold `0x60 + 8 * ceil(count / 14)` bytes.

Each frame selects its predictor (0-7) and scale exponent (0-15) by trying
every combination from the same frame-entry reconstruction history,
enumerating all 16 signed codes per sample against the clamped reconstruction
`clamp16(floor((q*2^scale*2048 + a1*h1 + a2*h2 + 1024)/2048))`, and keeping
the smallest real-sample SSE (ties: smaller nibble, then smaller predictor,
then smaller scale). Only the winning candidate advances state; short final
frames are padded with zero nibbles that never participate in selection.

### Handing loop context back to the decoder

A loop re-enters mid-stream, so a plain sequential decode cannot supply the
histories the hardware would hold at that point. The header stores them:

- `0x44` `loop_ps`: predictor/scale byte of the frame containing
  `loop_start` (the frame header the decoder reads when it jumps back).
- `0x46` `loop_hist1`, `0x48` `loop_hist2`: the two reconstructed samples
  immediately before `loop_start` (both zero when `loop_start == 0`).
- `0x10`/`0x14`: nibble addresses of `loop_start` and `loop_end - 1`.

To replay the loop, load the channel's `adpcm_coef` from `0x1c`, set
`adpcm_history1_16`/`adpcm_history2_16` from `0x46`/`0x48`, and call
`decode_ngc_dsp` starting at sample `loop_start` for `loop_end - loop_start`
samples. The result matches the same sample range of the first straight
decode, and every repeated jump reproduces it. A non-looping file sets
`loop_flag = 0`, start offset 2, end offset at the last real sample's nibble,
and zeroes the loop context.

The example in `examples/dsp_encode.c` encodes the bundled corpus at 32 kHz
with loop `[17, 2000)` into `.task-build/demo.dsp`; tests live in
`tests/dsp_encoder.c` and are driven by `task_support/driver.c` (no separate
main). Run everything with `bash task_support/run.sh target`.
