# Soft line spectrum decoding for Codec2 1300 bit/s

The 1300 bit/s mode packs each 40 ms frame (320 samples at 8 kHz) into
52 bits.  Until now the soft-decision input accepted by `c2dec
--softdec` was reduced to hard sign decisions before the ten line
spectrum pair (LSP) indexes were unpacked, so two packets with the same
bit signs but very different confidence mapped to the same spectral
endpoint.  `codec2_decode_soft_1300()` decodes those ten LSP fields
from the actual LLR magnitudes.

## Frame fields and bit positions

Bits are ordered MSB-first exactly like the packed hard bit stream
(`bits[0]` bit 7 is frame bit 0).

| Frame bits | Width | Field | Decoding |
|-----------|-------|-------|----------|
| 0..3 | 4 | voicing of the four 10 ms subframes | hard sign |
| 4..10 | 7 (`WO_BITS`) | pitch Wo index | hard sign |
| 11..15 | 5 (`E_BITS`) | energy index | hard sign |
| 16..19 | 4 | LSP index 0 (scalar codebook 0, 16 entries) | soft |
| 20..23 | 4 | LSP index 1 | soft |
| 24..27 | 4 | LSP index 2 | soft |
| 28..31 | 4 | LSP index 3 | soft |
| 32..35 | 4 | LSP index 4 | soft |
| 36..39 | 4 | LSP index 5 | soft |
| 40..43 | 4 | LSP index 6 | soft |
| 44..46 | 3 | LSP index 7 (8 entries) | soft |
| 47..49 | 3 | LSP index 8 (8 entries) | soft |
| 50..51 | 2 | LSP index 9 (4 entries) | soft |

The field positions and widths are identical to the current 1300
format; only the four voicing bits, Wo and energy keep their sign
decisions.

## LLR convention

`llr` has one finite `float` per frame bit (52 total):

* positive LLR: bit `0` is more likely;
* negative LLR: bit `1` is more likely;
* zero: treated as the hard bit `0` (no evidence either way).

This matches the `c2enc --softdec` convention, which writes
`1 - 2*bit`.  Every LLR is clipped to `[-30, 30]` before use on a
private copy; the caller's array is never retained past the call.
`NaN`/`Inf`, a length other than 52, a non-1300 instance, or a NULL
instance/speech/llr makes the function return `-1` without changing
any output, diagnostic or decoder history.

## Candidate weights and the temporal prior

For field `i`, candidate index `k` has frequency `f_i(k)` from the
existing scalar codebook `lsp_cb[i]` (units of Hz).  Its on-wire bit
pattern is generated with the instance's current natural/Gray rule
(the same rule the hard packer uses).  The unnormalised log weight is

```
log w_i(k) = sum_b (1 - 2 b) * LLR_b / 2
             - (f_i(k) - p_i)^2 / (2 * 200^2)
```

where the sum runs over that field's bits and `p_i` is the endpoint
this instance actually committed on the previous frame, **in Hz**.
The temporal prior therefore has a standard deviation of 200 Hz and is
centred on the last decoded endpoint, not on a hard-decoded candidate.
On the first call the initial `codec2_create` history
(`prev_lsps_dec[i] = i*PI/(LPC_ORD+1)`, converted to Hz) is used.  Hard
and soft entry points may be interleaved; each call always sees the
true previous endpoint.

## Separation chain and posterior expectation

The ten indexes form a chain.  Only combinations satisfying

* `f_i - f_{i-1} >= 50 Hz` for `i = 1..3`,
* `f_i - f_{i-1} >= 100 Hz` for `i = 4..9`

are legal.  Combination weight is the product of the ten local
weights, normalised over the legal combinations.  The reported
endpoint of every dimension is the **marginal expectation** under this
joint distribution.  It is not an independent per-field maximum, not a
single best path, and no hard decision is sorted or bandwidth-expanded
afterwards.

A bounded forward/backward pass over the per-field codebooks (16
candidates at most) computes the marginals in log space with per-stage
normalisation, so it handles all-zero LLRs, the clipped extreme values
and distributions concentrated on a single legal path without
overflow, and it never enumerates the ten-dimensional joint space.
The posterior expectation itself satisfies the spacing constraints, so
the soft path applies neither `check_lsp_order` nor bandwidth
expansion.  If a future replacement codebook admitted no legal path,
the function returns `-1` and does not advance the decoder.

The resulting endpoints feed the unchanged 1300 synthesis: the three
intermediate 10 ms subframe interpolations, LPC recovery and real
speech synthesis run once, sharing the same code path as the hard
decoder, so phase, overlap, random and energy state advance exactly
once per frame.  The hard entry keeps its existing `check_lsp_order`,
bandwidth expansion and high-BER soft-mute handling, and its PCM output
is unchanged.

## API

```c
int codec2_decode_soft_1300(struct CODEC2 *c2, short *speech,
                            const float *llr, int nbits, float *lsp_hz);
```

Returns `0` and writes 320 `short` samples to `speech`.  When
`lsp_hz` is non-NULL it receives the ten endpoints actually fed to the
synthesiser, in Hz.  Returns `-1` on invalid input without side
effects.

## Running

`c2dec` uses this path automatically for the 1300 mode with soft input,
including the existing `--natural` switch; other modes keep their old
CLI behaviour:

```sh
# produce soft decisions (LLR floats), then decode them softly
./src/c2enc 1300 input.raw - --softdec > frames.llr
./src/c2dec 1300 frames.llr out.raw --softdec          # Gray (default)
./src/c2dec 1300 frames.llr out_nat.raw --softdec --natural
```

A self-contained C example that synthesises finite LLRs without a
demodulator and writes raw 16-bit PCM is in
`demo/softdec_1300_demo.c` (target `softdec_1300_demo`):

```sh
./demo/softdec_1300_demo out.raw 25 1.0
# out.raw is raw signed 16-bit, 8 kHz, mono PCM:
#   ffplay -f s16le -ar 8000 -ac 1 out.raw
```

The contract tests in `tests/soft_lsp_contract.c` check the posterior
math against an independent double-precision chain and exhaustive
small-chain enumeration, multi-frame speech/interpolation/prior
behaviour, and hard-path/error/interleave compatibility.  Run them with

```sh
bash task_support/run.sh target
```
