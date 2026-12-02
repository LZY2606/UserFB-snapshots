# Volume envelopes on `ma_sound`

## What it does

`ma_sound_set_volume_envelope()` binds a gain curve to the **source material** of a sound, rather
than to engine output time. Each key frame references a source position relative to the start of the
data source's range — the same clock returned by `ma_sound_get_cursor_in_pcm_frames()` /
`ma_data_source_get_cursor_in_pcm_frames()`.

```c
typedef struct
{
    ma_uint64 frameIndex;   /* Source frame, relative to the start of the range. */
    float volume;           /* Linear gain applied to every channel of that frame. */
} ma_volume_envelope_point;

ma_result ma_sound_set_volume_envelope(ma_sound* pSound,
                                       const ma_volume_envelope_point* pPoints,
                                       ma_uint32 pointCount);
```

Semantics:

- The point list is **copied** through the engine's allocation callbacks; the caller may free or
  reuse its array immediately. It is never read again.
- Frame indices must be **strictly increasing**; every volume must be finite and non-negative.
  Otherwise the call returns `MA_INVALID_ARGS` and any previously set envelope is left untouched.
- Gains are interpolated **linearly between key frames**. Before the first point and after the last
  point the nearest end value is held.
- One gain is applied to all channels of a frame; there is no additional clipping.
- A `pointCount` of 0 (with `pPoints` allowed to be `NULL`) clears the envelope and restores the
  original behavior. The envelope can be replaced repeatedly before playback.
- Configure it after sound initialization and before the first playback. It is not intended to be
  changed while the sound is being read, and calls are not synchronized with the mixing thread.

## Where it sits in the pipeline

The gain is applied to source frames immediately after they are read (and after the `s16 -> f32`
conversion when applicable), **before** resampling, channel conversion, panning, fades and the
existing `ma_sound_set_volume()` gain. Because of this:

- Changing the playback speed moves through the same curve faster or slower; the curve stays glued
  to the material.
- A natural loop wrap re-enters the curve at the loop's source position instead of restarting it at
  frame 0, and the resampler's filter history stays continuous.
- Prefetched frames sitting in the sound's internal cache are scaled exactly once, when first read,
  so they are never scaled again before being consumed.
- An explicit `ma_sound_seek_to_pcm_frame()` on an enveloped sound discards prefetched frames and
  clears the resampler history, so the next output is identical to a freshly initialized sound
  positioned at the same point.
- Rendering a sound with an envelope is numerically equivalent (within floating point) to
  pre-multiplying the source PCM by the same curve and playing that buffer with the same range, loop
  points and pitch.

## Offline render example

`envelope_render.c` renders an enveloped, looping stereo source to a raw interleaved f32 file using
a device-less engine (`noDevice = MA_TRUE`, `periodSizeInFrames = 0`). No audio hardware, decoder,
resource manager or extra dependency is involved.

Build and run from the repository root:

```sh
cc -std=c99 -O2 \
   -DMA_NO_DEVICE_IO -DMA_NO_RESOURCE_MANAGER -DMA_NO_DECODING -DMA_NO_ENCODING \
   -I. examples/envelope_render.c miniaudio.c -lm -lpthread -o envelope_render

./envelope_render envelope_render.f32
```

The output is raw little-endian interleaved stereo f32 at 48 kHz. Inspect or play it with e.g.:

```sh
ffplay -f f32le -ar 48000 -ac 2 envelope_render.f32
```

The example uses a non-zero source range and internal loop points and pulls data in uneven chunks,
demonstrating that the curve follows source frames across range offsets and natural loop wraps.

## Contract tests

The behavioral contract lives in `tests/envelope/contract.c` and is registered through
`task_cases` / `task_case_count` in three groups — `curve`, `source_clock` and `render_paths`.
Run them with:

```sh
bash task_support/run.sh target
```
