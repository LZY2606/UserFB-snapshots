# Soft LSP decoding for Codec 2 1300 bit/s

## Why

The 1300 mode quantises its ten line spectral pairs (LSPs) with scalar
codebooks.  A conventional decoder only keeps the hard sign of each
received bit, so two packets whose bits have identical signs but very
different confidence decode to the same spectral envelope.
`codec2_decode_soft_1300()` consumes the demodulator's per-bit log
likelihood ratios (LLRs) and turns the LSPs into a real soft decision:
the marginal posterior expected frequency of each LSP over the legal
joint codebook combinations.

All other modes, and the existing `codec2_decode()` /
`codec2_decode_ber()` interfaces and their audio, are unchanged.

## API

```c
int codec2_decode_soft_1300(struct CODEC2 *c2, short *speech,
                            const float *llr, int nbits, float *lsp_hz);
```

* Only a 1300 instance is accepted; `nbits` must be exactly 52.
* Every LLR must be finite.  Each value is clipped internally to
  `[-30, 30]` before use.  The caller's buffer is copied, so its address
  is never retained past the call.
* LLR sign convention, MSB first, one value per frame bit:
  * `LLR > 0`: bit value **0** is more likely;
  * `LLR < 0`: bit value **1** is more likely;
  * `LLR == 0`: treated as the hard bit 0.
* On success returns 0, writes 320 16-bit PCM samples, and — when
  `lsp_hz` is non-NULL — the ten LSP endpoints actually fed to synthesis
  in Hz.
* Returns `-1` on a null instance/speech/LLR, wrong length, another
  mode or a non-finite LLR.  In that case decoder output, diagnostics and
  history are untouched and no synthesis state is advanced.

## 1300 frame field layout (52 bits, MSB first)

The bit positions match the existing packed 1300 format exactly:

| Bits      | Field                          |
|-----------|--------------------------------|
| 0..3      | four 10 ms voicing bits        |
| 4..10     | pitch `Wo` index (7 bits)      |
| 11..15    | energy index (5 bits)          |
| 16..51    | ten scalar LSP index fields    |

The LSP field widths are `lsp_bits(i)`: 4 bits for LSPs 0..6, 3 bits for
LSPs 7..8 and 2 bits for LSP 9.  Candidate bit patterns are generated on
line in the instance's current natural/Gray rule
(`codec2_set_natural_or_gray`; Gray is the default).

The four voicing bits, `Wo` and energy keep their ordinary hard sign
decisions; only the ten LSP fields are decoded softly.

## Posterior model

For LSP `i` and scalar codebook candidate `k` with frequency
`f_i(k)` (Hz, from the shipped codebooks):

```
log w_i(k) = sum_b (1 - 2 b) * LLR_b / 2
             - (f_i(k) - p_i)^2 / (2 * sigma^2)
```

* the sum runs over that field's bits using the candidate's natural or
  Gray bit pattern;
* `p_i` is the previous endpoint **this instance actually committed**,
  expressed in **Hz**.  On the first call it is the history initialised
  by `codec2_create()`; hard and soft entries interleave on the same
  history;
* `sigma = 200 Hz`.

The ten indices form a chain.  A joint combination is legal only when
adjacent frequencies satisfy

```
f_i - f_(i-1) >= 50 Hz   for i = 1..3
f_i - f_(i-1) >= 100 Hz  for i = 4..9
```

The chain is evaluated with a bounded forward/backward algorithm in
double-precision log space (log-sum-exp with per-stage normalisation),
never by enumerating all ten-dimensional combinations.  Each output is
the **marginal posterior expectation** of its stage — not an independent
maximum, not a single best path, and not a hard decision followed by
sorting.  If a (future) codebook admitted no legal path the call returns
`-1` without advancing the decoder.

The expected endpoints already satisfy the spacing constraints, so —
unlike the hard path — no order repair or bandwidth expansion is applied
to them.  They are then passed through the ordinary 1300 three
intermediate 10 ms sub-frame interpolation, LPC recovery and speech
synthesis exactly once per frame, and stored as the history for the next
frame.  Phase, overlap, the internal random state and energy history are
therefore advanced exactly once.

## Command line

`c2dec` uses this path automatically for 1300 soft-decision input; the
remaining modes keep their previous behaviour:

```sh
# soft-decision floats from the demodulator (52 native floats per frame)
c2enc 1300 in.raw - --softdec > llr.f32
c2dec 1300 llr.f32 out.raw --softdec            # Gray (default)
c2dec 1300 llr.f32 out.raw --softdec --natural  # natural bit ordering
```

`--natural` only changes how the candidate bit patterns are generated;
the LLR ordering stays MSB first.

## C example

`demo/soft1300_demo.c` generates bounded finite LLRs with a small
deterministic generator and writes raw 16-bit, 8 kHz PCM:

```sh
cc -std=c99 -I src -I build demo/soft1300_demo.c \
   build/src/libcodec2.a -lm -o soft1300_demo
./soft1300_demo out.raw 25 8 --natural
# wrote 25 frames (8000 samples) of raw 16-bit 8 kHz PCM to out.raw
```

Play the result with e.g. `sox -t .s16 -r 8000 out.raw out.wav`.
