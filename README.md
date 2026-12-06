This is a self-contained Nintendo DSP codec working slice of vgmstream.

The upstream C decoder, DSP metadata reader, and their local header closure are preserved byte for byte. The complete player, optional codec libraries and plugin builds are outside this slice. `src/meta/ngc_dsp_std.c` supplies the production DSP container layout reference; the baseline compiles and calls `decode_ngc_dsp` directly through its genuine `STREAMFILE` callback interface.

Run `bash task_support/run.sh baseline` with a C99 compiler and bash. The task runner will call the new encoder/trainer production modules, tests and example once they have been added. No optional vgmstream dependencies, device or network are required.

## Offline DSP encoder

`src/coding/dsp_encoder.h` (implemented by `src/coding/dsp_encoder.c` and
`src/coding/dsp_predictors.c`, C99 + libm only) turns mono signed 16-bit PCM
into a standard `.dsp` file: a 0x60-byte big-endian header (layout as in
`src/meta/ngc_dsp_std.c`) followed by 8-byte frames of 14 samples.

- `dsp_train_predictors(pcm, count, coefs)` estimates a second-order LPC
  model per non-silent analysis window, clusters the local models into at
  most 7 centers and quantizes them to Q11. Pair 0 is always `(0,0)`; every
  pair satisfies `-2048 < a2 < 2048`, `a1+a2 < 2048`, `a2-a1 < 2048`.
- `dsp_encode_mono(pcm, count, sample_rate, coefs, loop_start, loop_end, dst,
  capacity, written)` encodes `count` samples (1..65536) at `sample_rate`
  (5000..48000). `coefs == NULL` trains from the input first, otherwise the
  caller's 8 Q11 pairs are validated and used as-is. `loop_start/loop_end`
  are both `-1` for no loop, otherwise a zero-based half-open sample range
  `[loop_start, loop_end)` with `0 <= loop_start < loop_end <= count`.
  Both entry points return 1 on success and 0 on failure; on failure `dst`
  and `*written` are left untouched.

Each frame stores the predictor number and scale exponent in its header byte
and 14 signed 4-bit codes, high nibble first. Reconstruction is
`clamp16(floor((q*2^scale*2048 + a1*h1 + a2*h2 + 1024)/2048))` with `h1/h2`
the two previous reconstructed samples (initially 0). The encoder tries all
8 predictors and 16 scales per frame from the committed entry history and
keeps the candidate with the lowest true-sample SSE.

### Loop context and the original decoder

For looping files the header carries the decoder state at the loop point:
`loop_ps` (0x44, the predictor/scale byte of the frame containing
`loop_start`) and `loop_hist1/loop_hist2` (0x46/0x48, the two reconstructed
samples immediately before `loop_start`). To resume the production decoder
at the loop point, load the coefs from 0x1c, set
`ch->adpcm_history1_16/adpcm_history2_16` from `loop_hist1/loop_hist2`, then
call `decode_ngc_dsp(ch, out, 1, loop_start, todo)` with `ch->offset = 0x60`;
the output matches the first pass sample for sample, on every repeat.

`tests/dsp_encoder.c` registers the training/quantization/loops test groups,
`examples/dsp_encode.c` writes `.task-build/demo.dsp` (32000 Hz, loop
`[17,2000)`) from the bundled corpus. Run everything with
`bash task_support/run.sh target`.
