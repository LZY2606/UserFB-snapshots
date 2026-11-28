minih264
==========

[![Build Status](https://travis-ci.org/lieff/minih264.svg)](https://travis-ci.org/lieff/minih264)

Small, but yet reasonably fast H264/SVC encoder single-header library with SSE/NEON optimizations.
Decoder can be popped up in future.

Disclaimer: code highly experimental.

## Comparison with [x264](https://www.videolan.org/developers/x264.html)

Rough comparison with x264 on an i7-6700K:

`x264 -I 30 --profile baseline --preset veryfast --tune zerolatency -b 0 -r 1 --qp 33 --ipratio 1.0 --qcomp 1.0 -o x264.264 --fps 30 vectors/foreman.cif --input-res 352x288 --slices 1 --threads 1`

vs

`./h264enc_x64 vectors/foreman.cif`

| x264         | minih264 |
| ------------ | -------- |
| source: ~4.6mb | 409kb |
| binary: 1.2mb | 100kb |
| time: 0,282s | 0,503s |
| out size: 320kb | 391kb  |

PSNR:
```
x264:     PSNR y:32.774824 u:38.874450 v:39.926132 average:34.084281 min:31.842667 max:36.630286
minih264: PSNR y:33.321686 u:38.858879 v:39.955914 average:34.574459 min:32.389171 max:37.174073
```

First intra frame screenshot (left-to-right: original 152064, minih264 5067, x264 5297 bytes):

![Intra screenshot](images/intra.png?raw=true)

You can compare results in motion using ffplay/mpv players on vectors/out_ref.264 and vectors/x264.264 .

## Usage

TBD

## SVC

Minih264 supports both spatial and temporal layers. Spatial layers are almost same as encode 2 independent AVC streams except for Intra frames prediction.
Following diagram shows minih264 SVC scheme for two spatial layers:

![SVC diargam](images/svc.png?raw=true)

That's because P frames spatial prediction are almost useless in practice. But for Intra frames there is a ~20% benefit in full resolution frame size.
Note that decoder must have both base layer I frame _and_ full resolution SVC I frame to decode whole sequence of next P frames in full resolution.

## Two-pass bit-target control

`minih264e_2pass.{c,h}` adds an offline two-pass mode that targets a **total
byte count** for a whole clip instead of a per-frame `desired_frame_bytes`.

* **Pass 1** encodes normally (the existing fine-grain rate control and soft
  slicing are kept) while recording, for each frame, the QP and VCL syntax bits
  of every macroblock. From that it derives
  `C = sum(bits_mb * s(qp_mb))` with `s(q) = 2^((q-26)/6)` and
  `H = 8 * annexB_bytes - sum(bits_mb)`, plus the frame index, IDR/P class,
  width/height and an FNV-1a-64 hash of the valid I420 pixels.
* **Pass 2** is a fresh process that reads the side file, verifies each frame's
  identity and class against the record, and picks one constant QP per frame:
  the smallest integer `q` in `[qp_min, qp_max]` such that the predicted total
  bits of all not-yet-processed frames fits the remaining byte target, where a
  frame's predicted cost is `H + a_type * C / s(q)`. The feedback coefficients
  `a_i`/`a_p` are updated from the actual cost of every emitted access unit.
  If nothing fits even at `qp_max`, the maximum QP is used and `saturated` is
  reported (the target is not silently claimed). The chosen QP drives mode
  decision, quantization, reconstruction and deblocking; the legacy per-MB QP
  smoothing is bypassed.

This mode assumes: one spatial layer, one thread, no long-term reference, no
denoise, no VBV stuffing or frame dropping, fixed size/framerate/GOP, and input
frames that are not reordered. The original CLI and library API are unchanged.

### CLI

```sh
# pass 1: encode and write per-frame statistics
h264e_test -gop20 -qp30 -pass1clip.stats  input.yuv output_p1.264

# pass 2 (separate run): target ~1 MiB for the whole clip
h264e_test -gop20 -qp30 -pass2clip.stats -targetbytes1048576 \
           input.yuv output_p2.264
```

`-targetbytes<N>` is required with `-pass2`. Per-frame diagnostics are printed
with the record index, chosen QP, predicted cost, actual cost, remaining target,
feedback coefficients and the saturation flag. `actual_bits` always comes from
`H264E_encode`'s returned size, never from the plan.

### Library

```c
H264E_twopass_stats_t st;                 /* caller-owned measurement buffer */
H264E_mb_stats_t mb[NUM_MB];
minih264e_2pass_stats_t clip;             /* accumulated records */

/* pass 1 */
minih264e_2pass_measure_begin(enc, &st, mb, NUM_MB);
H264E_encode(enc, scratch, &run, &yuv, &out, &n);
minih264e_2pass_measure_finish(enc, &rec, &st, index, out, n, &yuv, w, h);
minih264e_2pass_stats_append(&clip, &rec);
/* ... */
minih264e_2pass_stats_write("clip.stats", &clip);

/* pass 2 */
minih264e_2pass_stats_read("clip.stats", &clip);
minih264e_2pass_planner_init(&planner, &clip, target_bytes, 10, 51);
minih264e_2pass_planner_next(&planner, index, is_idr, &yuv, w, h, &plan, &diag);
H264E_twopass_set_fixed_qp(enc, plan.qp);
H264E_encode(enc, scratch, &run, &yuv, &out, &n);
minih264e_2pass_planner_commit(&planner, &plan, n, &diag);   /* actual bytes */
```

### Statistics file format

Versioned, line-based text. Doubles use `%.17g` so they round-trip exactly.

```
minih264-2pass 1
clip width=176 height=144 gop=20 frames=3
frame index=0 class=IDR width=176 height=144 mb=99 c=394.26383642378624 h=222 bytes=8731 hash=4ac5f0731ff67d25
mb qp=29 bits=8 type=6
mb qp=29 bits=141 type=0
...
end
```

One `mb` line per macroblock (raster order). `bits` excludes NAL/slice headers,
the rbsp stop bit, byte alignment and emulation-prevention bytes; a delayed
`mb_skip_run` is charged to the last skipped macroblock of its run, using that
macroblock's QP (the same rule applies to the skip run that ends a slice).

## Limitations

The following major features are not supported compared to x264 (baseline):

 * Trellis quantization.
 * Select prediction mode using Sum of Absolute Transform Differences (SATD).
 * 4x4 motion compensation.

## Interesting links

 * https://www.videolan.org/developers/x264.html
 * https://www.openh264.org/
 * https://github.com/cisco/openh264
 * http://iphome.hhi.de/suehring/tml/
 * https://github.com/oneam/h264bsd
 * https://github.com/fhunleth/hollowcore-h264
 * https://github.com/digetx/h264_decoder
 * https://github.com/lspbeyond/p264decoder
 * https://github.com/jcasal-homer/HomerHEVC
 * https://github.com/ultravideo/kvazaar
 * https://github.com/neocoretechs/h264j
 * https://github.com/jcodec/jcodec
